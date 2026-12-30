// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Copyright (c) 2026 u2604-frametime contributors
 *
 * Based on frame-analyzer-ebpf (Copyright (c) 2024 shadow3aaa@gitbub.com),
 * licensed under GPL-3.0-or-later. See LICENSE and NOTICES.
 *
 * u2604-frametime is a strict READ-ONLY Android 17 (T63 / u2604) frametime
 * observer built on the vendored frame-analyzer eBPF uprobe crate. It never
 * writes sysfs/procfs/cpufreq/devfreq/thermal knobs and never spawns shell
 * utilities such as resetprop or killall.
 */
mod proc_lookup;
mod stats;
mod telemetry;

use std::{
    io::Write as _,
    path::Path,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};

use anyhow::{Context as _, Result, bail};
use frame_analyzer::Analyzer;

use crate::stats::{IntervalClass, Stats, StatsConfig};
use crate::telemetry::{
    DEFAULT_BUDGET_US, DEFAULT_WINDOW_FRAMES, MAX_BUDGET_US, MIN_BUDGET_US, TelemetrySender,
    TelemetryWindow,
};

const DEFAULT_PACKAGE: &str = "com.anland.consumer";
const VERSION: &str = env!("CARGO_PKG_VERSION");
const POLL_TIMEOUT_MS: u64 = 100;

/// Parsed command-line options.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cli {
    pub pid: Option<i32>,
    pub package: String,
    pub seconds: u64,
    pub warmup_ms: u64,
    pub interval_ms: u64,
    pub max_samples: usize,
    pub stall_ms: u64,
    pub telemetry_sock: Option<String>,
    pub telemetry_window: usize,
    pub telemetry_budget_us: u32,
    pub daemon: bool,
    pub json: bool,
    pub help: bool,
    pub version: bool,
}

impl Default for Cli {
    fn default() -> Self {
        Self {
            pid: None,
            package: DEFAULT_PACKAGE.to_owned(),
            seconds: 30,
            warmup_ms: 2000,
            interval_ms: 2000,
            max_samples: 12_000,
            stall_ms: 200,
            telemetry_sock: None,
            telemetry_window: DEFAULT_WINDOW_FRAMES,
            telemetry_budget_us: DEFAULT_BUDGET_US,
            daemon: false,
            json: false,
            help: false,
            version: false,
        }
    }
}

fn value_for(
    args: &[String],
    index: &mut usize,
    inline: Option<String>,
    option: &str,
) -> std::result::Result<String, String> {
    if let Some(value) = inline {
        return Ok(value);
    }
    *index += 1;
    args.get(*index)
        .cloned()
        .ok_or_else(|| format!("missing value for `{option}`"))
}

fn parse_u64(value: &str, option: &str) -> std::result::Result<u64, String> {
    value
        .parse::<u64>()
        .map_err(|_| format!("invalid value `{value}` for `{option}`: expected a non-negative integer"))
}

/// Hand-rolled CLI parser (no clap/serde dependency) kept pure for unit tests.
pub fn parse_args<I>(args: I) -> std::result::Result<Cli, String>
where
    I: IntoIterator<Item = String>,
{
    let args: Vec<String> = args.into_iter().collect();
    let mut cli = Cli::default();
    let mut package_given = false;
    let mut budget_given = false;
    let mut fps_given = false;
    let mut i = 0;

    while i < args.len() {
        let arg = &args[i];
        if arg == "-h" || arg == "--help" {
            cli.help = true;
            return Ok(cli);
        }
        if arg == "-V" || arg == "--version" {
            cli.version = true;
            return Ok(cli);
        }

        let (name, inline) = match arg.split_once('=') {
            Some((name, value)) => (name, Some(value.to_owned())),
            None => (arg.as_str(), None),
        };

        match name {
            "--pid" => {
                if cli.pid.is_some() {
                    return Err("`--pid` specified more than once".to_owned());
                }
                let value = value_for(&args, &mut i, inline, "--pid")?;
                let pid = value
                    .parse::<i32>()
                    .map_err(|_| format!("invalid value `{value}` for `--pid`: expected a positive integer"))?;
                if pid <= 0 {
                    return Err(format!("invalid value `{value}` for `--pid`: expected a positive integer"));
                }
                cli.pid = Some(pid);
            }
            "--package" => {
                if package_given {
                    return Err("`--package` specified more than once".to_owned());
                }
                let value = value_for(&args, &mut i, inline, "--package")?;
                if value.is_empty() {
                    return Err("`--package` must not be empty".to_owned());
                }
                cli.package = value;
                package_given = true;
            }
            "--seconds" => {
                let value = value_for(&args, &mut i, inline, "--seconds")?;
                cli.seconds = parse_u64(&value, "--seconds")?;
            }
            "--warmup-ms" => {
                let value = value_for(&args, &mut i, inline, "--warmup-ms")?;
                cli.warmup_ms = parse_u64(&value, "--warmup-ms")?;
            }
            "--interval-ms" => {
                let value = value_for(&args, &mut i, inline, "--interval-ms")?;
                cli.interval_ms = parse_u64(&value, "--interval-ms")?;
            }
            "--max-samples" => {
                let value = value_for(&args, &mut i, inline, "--max-samples")?;
                let parsed = parse_u64(&value, "--max-samples")?;
                let parsed = usize::try_from(parsed)
                    .map_err(|_| format!("invalid value `{value}` for `--max-samples`: too large"))?;
                if parsed == 0 {
                    return Err("`--max-samples` must be at least 1".to_owned());
                }
                cli.max_samples = parsed;
            }
            "--stall-ms" => {
                let value = value_for(&args, &mut i, inline, "--stall-ms")?;
                let parsed = parse_u64(&value, "--stall-ms")?;
                if parsed == 0 {
                    return Err("`--stall-ms` must be at least 1".to_owned());
                }
                cli.stall_ms = parsed;
            }
            "--telemetry-sock" => {
                let value = value_for(&args, &mut i, inline, "--telemetry-sock")?;
                if value.is_empty() {
                    return Err("`--telemetry-sock` must not be empty".to_owned());
                }
                cli.telemetry_sock = Some(value);
            }
            "--telemetry-window" => {
                let value = value_for(&args, &mut i, inline, "--telemetry-window")?;
                let parsed = parse_u64(&value, "--telemetry-window")?;
                let parsed = usize::try_from(parsed)
                    .map_err(|_| format!("invalid value `{value}` for `--telemetry-window`: too large"))?;
                if parsed == 0 {
                    return Err("`--telemetry-window` must be at least 1".to_owned());
                }
                cli.telemetry_window = parsed;
            }
            "--telemetry-budget-us" => {
                let value = value_for(&args, &mut i, inline, "--telemetry-budget-us")?;
                let parsed = parse_u64(&value, "--telemetry-budget-us")?;
                if !(u64::from(MIN_BUDGET_US)..=u64::from(MAX_BUDGET_US)).contains(&parsed) {
                    return Err(format!(
                        "`--telemetry-budget-us` must be between {MIN_BUDGET_US} and {MAX_BUDGET_US}"
                    ));
                }
                cli.telemetry_budget_us = parsed as u32;
                budget_given = true;
            }
            "--target-fps" => {
                let value = value_for(&args, &mut i, inline, "--target-fps")?;
                let parsed = parse_u64(&value, "--target-fps")?;
                if !(5..=1000).contains(&parsed) {
                    return Err("`--target-fps` must be between 5 and 1000".to_owned());
                }
                cli.telemetry_budget_us = (1_000_000 / parsed) as u32;
                fps_given = true;
            }
            "--daemon" => {
                if inline.is_some() {
                    return Err("`--daemon` does not take a value".to_owned());
                }
                cli.daemon = true;
            }
            "--json" => {
                if inline.is_some() {
                    return Err("`--json` does not take a value".to_owned());
                }
                cli.json = true;
            }
            _ => {
                if arg.starts_with('-') {
                    return Err(format!("unknown option `{arg}`"));
                }
                return Err(format!("unexpected positional argument `{arg}`"));
            }
        }
        i += 1;
    }

    if cli.pid.is_some() && package_given {
        return Err("`--pid` and `--package` are mutually exclusive".to_owned());
    }
    if budget_given && fps_given {
        return Err("`--telemetry-budget-us` and `--target-fps` are mutually exclusive".to_owned());
    }
    if cli.daemon {
        cli.seconds = 0;
        cli.interval_ms = 0;
    }

    Ok(cli)
}

fn version_text() -> String {
    format!("u2604-frametime {VERSION}")
}

fn help_text() -> String {
    format!(
        "\
u2604-frametime {VERSION}
Read-only Android 17 eBPF frametime observer for T63 (u2604), using the
Surface queueBuffer uprobe (including Android 17 hook_queueBuffer).

USAGE:
    u2604-frametime [OPTIONS]

OPTIONS:
    --pid <PID>            Attach to an explicit PID (mutually exclusive with --package)
    --package <NAME>       Target package; resolved by exact argv[0] in /proc/*/cmdline
                           (default: {DEFAULT_PACKAGE})
    --seconds <N>          Observation duration in seconds; 0 = until SIGINT/SIGTERM
                           (default: 30)
    --warmup-ms <N>        Discard intervals during the first N ms after the first
                           sample to skip the collect_dmabufs() startup burst
                           (default: 2000)
    --interval-ms <N>      Print a periodic live line every N ms; 0 disables
                           (default: 2000)
    --max-samples <N>      Maximum active-frame intervals kept in the bounded ring
                           (default: 12000)
    --stall-ms <N>         Intervals > N ms are counted as idle/stall gaps instead of
                           active frames (default: 200)
    --telemetry-sock <P>   Send non-blocking SOCK_DGRAM telemetry packets to socket P
    --telemetry-window <N> Sliding frame window size for telemetry packets (default: 6)
    --telemetry-budget-us <US>
                           Target frame budget in microseconds (default: 8333)
    --target-fps <FPS>     Shorthand for --telemetry-budget-us (1000000 / FPS)
    --daemon               Run indefinitely until SIGINT/SIGTERM with no stdout output
    --json                 Emit only a single-line JSON final summary on stdout
    -h, --help             Print this help and exit
    -V, --version          Print version and exit

CLASSIFICATION:
    interval < 1 ms                 -> short_lt_1ms
    1 ms <= interval <= stall_ms    -> active frame (kept in ring; jank counted)
    interval > stall_ms             -> gaps_gt_stall

READ-ONLY: never writes sysfs/procfs tunables and never spawns shell commands.
"
    )
}

static STOP: AtomicBool = AtomicBool::new(false);

extern "C" fn handle_signal(_signal: libc::c_int) {
    STOP.store(true, Ordering::SeqCst);
}

fn install_signal_handlers() {
    let handler = handle_signal as extern "C" fn(libc::c_int) as libc::sighandler_t;
    unsafe {
        libc::signal(libc::SIGINT, handler);
        libc::signal(libc::SIGTERM, handler);
    }
}

fn wait_with_stop(total: Duration) -> bool {
    let deadline = Instant::now() + total;
    loop {
        if STOP.load(Ordering::Acquire) {
            return true;
        }
        let now = Instant::now();
        if now >= deadline {
            return false;
        }
        let step = (deadline - now).min(Duration::from_millis(POLL_TIMEOUT_MS));
        std::thread::sleep(step);
    }
}

fn pid_exists(pid: i32) -> bool {
    Path::new(proc_lookup::DEFAULT_PROC_ROOT)
        .join(pid.to_string())
        .is_dir()
}

fn run(cli: Cli) -> Result<()> {
    STOP.store(false, Ordering::Release);
    install_signal_handlers();

    let mut telemetry = match cli.telemetry_sock.as_deref() {
        Some(sock_path) => {
            let sender = TelemetrySender::new(sock_path).ok();
            let window = TelemetryWindow::new(cli.telemetry_window, cli.telemetry_budget_us);
            sender.map(|s| (s, window))
        }
        None => None,
    };

    if cli.daemon && cli.pid.is_none() {
        let start = Instant::now();
        while !STOP.load(Ordering::Acquire) {
            let Some(pid) = proc_lookup::resolve_pid(&cli.package) else {
                if wait_with_stop(Duration::from_secs(1)) {
                    break;
                }
                continue;
            };

            let mut analyzer = match Analyzer::new() {
                Ok(a) => a,
                Err(_) => {
                    if wait_with_stop(Duration::from_secs(1)) {
                        break;
                    }
                    continue;
                }
            };
            if analyzer.attach_app(pid).is_err() {
                drop(analyzer);
                if wait_with_stop(Duration::from_secs(1)) {
                    break;
                }
                continue;
            }

            let mut stats = Stats::new(StatsConfig {
                stall_ms: cli.stall_ms,
                warmup_ms: cli.warmup_ms,
                max_samples: cli.max_samples,
            });
            let mut last_frame_at: Option<Instant> = None;
            let mut last_pid_check = Instant::now();

            loop {
                if STOP.load(Ordering::Acquire) {
                    break;
                }
                if let Some((_pid, event)) =
                    analyzer.recv_raw_timeout(Duration::from_millis(POLL_TIMEOUT_MS))
                {
                    if let Some(interval) = event.interval {
                        let interval_ns = u64::try_from(interval.as_nanos()).unwrap_or(u64::MAX);
                        let obs = stats.observe(event.ktime_ns, interval_ns);
                        if let Some((sender, window)) = telemetry.as_mut() {
                            if let crate::stats::Observation::Counted(class) = obs {
                                match class {
                                    IntervalClass::Active => {
                                        last_frame_at = Some(Instant::now());
                                        if let Some(pkt) =
                                            window.push_active(event.ktime_ns, interval_ns)
                                        {
                                            sender.send_packet(&pkt);
                                        }
                                    }
                                    IntervalClass::GapGtStall => {
                                        if window.has_unreported_activity() {
                                            let idle = window.make_idle_packet(event.ktime_ns);
                                            sender.send_packet(&idle);
                                        }
                                        last_frame_at = None;
                                    }
                                    IntervalClass::ShortLt1Ms => {}
                                }
                            }
                        }
                    }
                } else {
                    if let (Some((sender, window)), Some(last_at)) =
                        (telemetry.as_mut(), last_frame_at)
                    {
                        if window.has_unreported_activity()
                            && last_at.elapsed() >= Duration::from_millis(500)
                        {
                            let idle = window.make_idle_packet(start.elapsed().as_nanos() as u64);
                            sender.send_packet(&idle);
                            last_frame_at = None;
                        }
                    }
                    if last_pid_check.elapsed() >= Duration::from_secs(1) {
                        last_pid_check = Instant::now();
                        if !pid_exists(pid) {
                            if let Some((sender, window)) = telemetry.as_mut() {
                                let idle =
                                    window.make_idle_packet(start.elapsed().as_nanos() as u64);
                                sender.send_packet(&idle);
                            }
                            break;
                        }
                    }
                }
            }
            drop(analyzer);
        }
        return Ok(());
    }

    let (pid, package) = if let Some(pid) = cli.pid {
        if !pid_exists(pid) {
            bail!("process {pid} not found in /proc");
        }
        let package = proc_lookup::package_for_pid(pid).unwrap_or_else(|| "unknown".to_owned());
        (pid, package)
    } else {
        let pid = proc_lookup::resolve_pid(&cli.package).ok_or_else(|| {
            anyhow::anyhow!(
                "package `{}` not found in /proc (no process with exact argv[0] match)",
                cli.package
            )
        })?;
        (pid, cli.package.clone())
    };

    let mut analyzer = Analyzer::new().context("failed to initialize frame analyzer")?;
    analyzer.attach_app(pid).with_context(|| {
        format!(
            "failed to attach eBPF uprobe to pid {pid} (requires root and /system/lib64/libgui.so)"
        )
    })?;

    let mut stats = Stats::new(StatsConfig {
        stall_ms: cli.stall_ms,
        warmup_ms: cli.warmup_ms,
        max_samples: cli.max_samples,
    });

    let start = Instant::now();
    let mut last_live = start;
    let mut last_frame_at: Option<Instant> = None;
    let run_duration = (cli.seconds > 0).then(|| Duration::from_secs(cli.seconds));
    let mut stdout = std::io::stdout().lock();

    loop {
        if STOP.load(Ordering::Acquire) {
            break;
        }
        let elapsed = start.elapsed();
        if let Some(limit) = run_duration {
            if elapsed >= limit {
                break;
            }
        }

        if let Some((_pid, event)) = analyzer.recv_raw_timeout(Duration::from_millis(POLL_TIMEOUT_MS)) {
            if let Some(interval) = event.interval {
                let interval_ns = u64::try_from(interval.as_nanos()).unwrap_or(u64::MAX);
                let obs = stats.observe(event.ktime_ns, interval_ns);
                if let Some((sender, window)) = telemetry.as_mut() {
                    if let crate::stats::Observation::Counted(class) = obs {
                        match class {
                            IntervalClass::Active => {
                                last_frame_at = Some(Instant::now());
                                if let Some(pkt) = window.push_active(event.ktime_ns, interval_ns) {
                                    sender.send_packet(&pkt);
                                }
                            }
                            IntervalClass::GapGtStall => {
                                if window.has_unreported_activity() {
                                    let idle = window.make_idle_packet(event.ktime_ns);
                                    sender.send_packet(&idle);
                                }
                                last_frame_at = None;
                            }
                            IntervalClass::ShortLt1Ms => {}
                        }
                    }
                }
            }
        } else if let (Some((sender, window)), Some(last_at)) = (telemetry.as_mut(), last_frame_at) {
            if window.has_unreported_activity() && last_at.elapsed() >= Duration::from_millis(500) {
                let idle = window.make_idle_packet(start.elapsed().as_nanos() as u64);
                sender.send_packet(&idle);
                last_frame_at = None;
            }
        }

        let elapsed = start.elapsed();
        if !cli.daemon
            && !cli.json
            && cli.interval_ms > 0
            && last_live.elapsed() >= Duration::from_millis(cli.interval_ms)
        {
            last_live = Instant::now();
            let summary = stats.summary(pid, &package, elapsed.as_millis() as u64);
            writeln!(stdout, "{}", summary.to_live_line())?;
            stdout.flush()?;
        }
    }

    let duration_ms = start.elapsed().as_millis() as u64;
    // Explicitly drop the Analyzer before printing the final result so all
    // uprobes and the ring buffer are detached cleanly; Drop also runs on error
    // paths and early returns above.
    drop(analyzer);

    if !cli.daemon {
        let summary = stats.summary(pid, &package, duration_ms);
        if cli.json {
            writeln!(stdout, "{}", summary.to_json_line())?;
        } else {
            writeln!(stdout, "{}", summary.to_human_line())?;
        }
        stdout.flush()?;
    }
    Ok(())
}

fn main() {
    let cli = match parse_args(std::env::args().skip(1)) {
        Ok(cli) => cli,
        Err(err) => {
            eprintln!("error: {err}");
            eprintln!("Try 'u2604-frametime --help' for usage.");
            std::process::exit(2);
        }
    };

    if cli.help {
        print!("{}", help_text());
        return;
    }
    if cli.version {
        println!("{}", version_text());
        return;
    }

    if let Err(err) = run(cli) {
        eprintln!("error: {err:#}");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(list: &[&str]) -> std::result::Result<Cli, String> {
        parse_args(list.iter().map(|s| (*s).to_owned()))
    }

    #[test]
    fn defaults_match_contract() {
        let cli = parse(&[]).unwrap();
        assert_eq!(cli.pid, None);
        assert_eq!(cli.package, "com.anland.consumer");
        assert_eq!(cli.seconds, 30);
        assert_eq!(cli.warmup_ms, 2000);
        assert_eq!(cli.interval_ms, 2000);
        assert_eq!(cli.max_samples, 12000);
        assert_eq!(cli.stall_ms, 200);
        assert_eq!(cli.telemetry_sock, None);
        assert_eq!(cli.telemetry_window, 6);
        assert_eq!(cli.telemetry_budget_us, 8333);
        assert!(!cli.daemon);
        assert!(!cli.json);
        assert!(!cli.help);
        assert!(!cli.version);
    }

    #[test]
    fn parses_telemetry_and_daemon_flags() {
        let cli = parse(&[
            "--telemetry-sock",
            "/data/adb/u2604-mali-host/frametime.sock",
            "--telemetry-window=8",
            "--target-fps",
            "60",
            "--daemon",
        ])
        .unwrap();
        assert_eq!(
            cli.telemetry_sock.as_deref(),
            Some("/data/adb/u2604-mali-host/frametime.sock")
        );
        assert_eq!(cli.telemetry_window, 8);
        assert_eq!(cli.telemetry_budget_us, 16_666);
        assert!(cli.daemon);
        assert_eq!(cli.seconds, 0);
        assert_eq!(cli.interval_ms, 0);

        let cli2 = parse(&["--telemetry-budget-us=8333"]).unwrap();
        assert_eq!(cli2.telemetry_budget_us, 8333);

        let err = parse(&["--telemetry-budget-us", "8333", "--target-fps", "120"]).unwrap_err();
        assert!(err.contains("mutually exclusive"), "{err}");
    }

    #[test]
    fn parses_all_options_space_and_equals_forms() {
        let cli = parse(&[
            "--pid",
            "4321",
            "--seconds=0",
            "--warmup-ms",
            "500",
            "--interval-ms=0",
            "--max-samples",
            "256",
            "--stall-ms=150",
            "--json",
        ])
        .unwrap();
        assert_eq!(cli.pid, Some(4321));
        assert_eq!(cli.package, "com.anland.consumer");
        assert_eq!(cli.seconds, 0);
        assert_eq!(cli.warmup_ms, 500);
        assert_eq!(cli.interval_ms, 0);
        assert_eq!(cli.max_samples, 256);
        assert_eq!(cli.stall_ms, 150);
        assert!(cli.json);
    }

    #[test]
    fn parses_package_only_and_rejects_pid_plus_package() {
        let cli = parse(&["--package", "com.example.game"]).unwrap();
        assert_eq!(cli.pid, None);
        assert_eq!(cli.package, "com.example.game");
        assert_eq!(cli.seconds, 30);

        let cli = parse(&["--package=com.example.game", "--json"]).unwrap();
        assert_eq!(cli.package, "com.example.game");
        assert!(cli.json);

        let err = parse(&["--pid", "123", "--package", "com.example.game"]).unwrap_err();
        assert!(err.contains("mutually exclusive"), "{err}");
        let err = parse(&["--package", "com.example.game", "--pid=123"]).unwrap_err();
        assert!(err.contains("mutually exclusive"), "{err}");
    }

    #[test]
    fn help_and_version_flags_parse_without_attaching() {
        for flag in ["-h", "--help"] {
            let cli = parse(&[flag]).unwrap();
            assert!(cli.help, "{flag}");
            assert!(!cli.version);
        }
        for flag in ["-V", "--version"] {
            let cli = parse(&[flag]).unwrap();
            assert!(cli.version, "{flag}");
            assert!(!cli.help);
        }

        let help = help_text();
        for flag in [
            "--pid",
            "--package",
            "--seconds",
            "--warmup-ms",
            "--interval-ms",
            "--max-samples",
            "--stall-ms",
            "--json",
            "-h, --help",
            "-V, --version",
            "com.anland.consumer",
            "READ-ONLY",
        ] {
            assert!(help.contains(flag), "help missing {flag}: {help}");
        }
        let version = version_text();
        assert!(version.starts_with("u2604-frametime "));
        assert!(version.contains(env!("CARGO_PKG_VERSION")));
    }

    #[test]
    fn rejects_invalid_values_and_arguments() {
        let cases: &[(&[&str], &str)] = &[
            (&["--pid"], "missing value"),
            (&["--pid", "abc"], "invalid value"),
            (&["--pid", "0"], "positive integer"),
            (&["--pid", "-5"], "positive integer"),
            (&["--seconds", "-1"], "invalid value"),
            (&["--seconds"], "missing value"),
            (&["--warmup-ms", "x"], "invalid value"),
            (&["--interval-ms", "-2"], "invalid value"),
            (&["--max-samples", "0"], "at least 1"),
            (&["--max-samples", "abc"], "invalid value"),
            (&["--stall-ms", "0"], "at least 1"),
            (&["--package", ""], "must not be empty"),
            (&["--json=1"], "does not take a value"),
            (&["--bogus"], "unknown option"),
            (&["positional"], "unexpected positional"),
            (&["--pid", "1", "--pid", "2"], "more than once"),
            (&["--package", "a", "--package", "b"], "more than once"),
        ];
        for (args, needle) in cases {
            let err = parse(args).unwrap_err();
            assert!(
                err.contains(needle),
                "args {args:?}: expected `{needle}` in `{err}`"
            );
        }
    }
}
