// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Copyright (c) 2026 u2604-frametime contributors
 *
 * Based on frame-analyzer-ebpf (Copyright (c) 2024 shadow3aaa@gitbub.com),
 * licensed under GPL-3.0-or-later. See LICENSE and NOTICES.
 */
//! Pure `/proc` lookup helpers: scan `/proc/<pid>/cmdline` for an exact
//! `argv[0]` package match without spawning `pidof`, `dumpsys` or any shell.
//! All functions take an explicit `proc_root` so tests can use a fake `/proc`.

use std::{fs, path::Path};

/// Default procfs mount point on Android/Linux.
pub const DEFAULT_PROC_ROOT: &str = "/proc";

/// Read the raw `argv[0]` bytes from `<proc_root>/<pid>/cmdline`.
fn read_argv0_bytes(proc_root: &Path, pid: i32) -> Option<Vec<u8>> {
    let path = proc_root.join(pid.to_string()).join("cmdline");
    let data = fs::read(path).ok()?;
    let end = data.iter().position(|b| *b == 0).unwrap_or(data.len());
    if end == 0 {
        return None;
    }
    Some(data[..end].to_vec())
}

/// Read `argv[0]` from `<proc_root>/<pid>/cmdline` as a lossy UTF-8 string.
#[must_use]
pub fn read_cmdline_argv0(proc_root: &Path, pid: i32) -> Option<String> {
    let bytes = read_argv0_bytes(proc_root, pid)?;
    Some(String::from_utf8_lossy(&bytes).into_owned())
}

/// Find the lowest numeric PID under `proc_root` whose `cmdline` `argv[0]`
/// equals `package` byte-for-byte.
///
/// Non-numeric entries, unreadable files, empty cmdlines and processes whose
/// `argv[0]` merely has `package` as a prefix (for example
/// `com.example.app:service`) are ignored.
#[must_use]
pub fn find_pid_by_package(proc_root: &Path, package: &str) -> Option<i32> {
    if package.is_empty() {
        return None;
    }
    let entries = fs::read_dir(proc_root).ok()?;
    let mut pids: Vec<i32> = Vec::new();
    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(name) = name.to_str() else {
            continue;
        };
        if name.is_empty() || !name.bytes().all(|b| b.is_ascii_digit()) {
            continue;
        }
        if let Ok(pid) = name.parse::<i32>() {
            if pid > 0 {
                pids.push(pid);
            }
        }
    }
    pids.sort_unstable();
    let wanted = package.as_bytes();
    for pid in pids {
        if let Some(argv0) = read_argv0_bytes(proc_root, pid) {
            if argv0 == wanted {
                return Some(pid);
            }
        }
    }
    None
}

/// Convenience wrapper scanning the real `/proc`.
#[must_use]
pub fn resolve_pid(package: &str) -> Option<i32> {
    find_pid_by_package(Path::new(DEFAULT_PROC_ROOT), package)
}

/// Convenience wrapper reading `argv[0]` of a real PID from `/proc`.
#[must_use]
pub fn package_for_pid(pid: i32) -> Option<String> {
    read_cmdline_argv0(Path::new(DEFAULT_PROC_ROOT), pid)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        path::PathBuf,
        sync::atomic::{AtomicU64, Ordering},
        time::{SystemTime, UNIX_EPOCH},
    };

    static COUNTER: AtomicU64 = AtomicU64::new(0);

    struct FakeProc {
        root: PathBuf,
    }

    impl FakeProc {
        fn new(tag: &str) -> Self {
            let nanos = SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos();
            let seq = COUNTER.fetch_add(1, Ordering::Relaxed);
            let root = std::env::temp_dir().join(format!(
                "u2604-fake-proc-{tag}-{}-{nanos}-{seq}",
                std::process::id()
            ));
            fs::create_dir_all(&root).unwrap();
            Self { root }
        }

        fn add_process(&self, pid: &str, cmdline: &[u8]) {
            let dir = self.root.join(pid);
            fs::create_dir_all(&dir).unwrap();
            fs::write(dir.join("cmdline"), cmdline).unwrap();
        }

        fn add_entry(&self, name: &str) {
            fs::write(self.root.join(name), b"x").unwrap();
        }
    }

    impl Drop for FakeProc {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.root);
        }
    }

    #[test]
    fn finds_exact_argv0_match_in_fake_proc() {
        let proc = FakeProc::new("exact");
        proc.add_entry("uptime");
        proc.add_entry("self");
        proc.add_process("100", b"com.example.other\0--flag\0");
        proc.add_process("250", b"com.anland.consumer:service\0");
        proc.add_process("300", b"com.anland.consumer\0--arg=1\0more\0");
        proc.add_process("400", b"");

        assert_eq!(
            find_pid_by_package(&proc.root, "com.anland.consumer"),
            Some(300)
        );
        assert_eq!(
            find_pid_by_package(&proc.root, "com.anland.consumer:service"),
            Some(250)
        );
        assert_eq!(
            find_pid_by_package(&proc.root, "com.example.other"),
            Some(100)
        );
        assert_eq!(find_pid_by_package(&proc.root, "com.anland"), None);
        assert_eq!(find_pid_by_package(&proc.root, ""), None);
    }

    #[test]
    fn prefix_and_partial_names_do_not_match() {
        let proc = FakeProc::new("prefix");
        proc.add_process("200", b"com.anland.consumer:service\0");
        proc.add_process("201", b"com.anland.consumer2\0");
        proc.add_process("202", b"/system/bin/com.anland.consumer\0");
        assert_eq!(find_pid_by_package(&proc.root, "com.anland.consumer"), None);
    }

    #[test]
    fn lowest_matching_pid_wins_deterministically() {
        let proc = FakeProc::new("lowest");
        proc.add_process("900", b"com.anland.consumer\0");
        proc.add_process("42", b"com.anland.consumer\0");
        proc.add_process("7", b"com.other\0");
        assert_eq!(
            find_pid_by_package(&proc.root, "com.anland.consumer"),
            Some(42)
        );
    }

    #[test]
    fn handles_non_numeric_and_missing_entries() {
        let proc = FakeProc::new("noise");
        proc.add_entry("123abc");
        proc.add_process("not-a-pid", b"com.anland.consumer\0");
        proc.add_process("0", b"com.anland.consumer\0");
        // Directory without cmdline file.
        fs::create_dir_all(proc.root.join("321")).unwrap();
        assert_eq!(find_pid_by_package(&proc.root, "com.anland.consumer"), None);
        assert_eq!(
            find_pid_by_package(&proc.root.join("does-not-exist"), "x"),
            None
        );
    }

    #[test]
    fn reads_cmdline_argv0_string() {
        let proc = FakeProc::new("read");
        proc.add_process("555", b"com.anland.consumer\0extra\0");
        assert_eq!(
            read_cmdline_argv0(&proc.root, 555).as_deref(),
            Some("com.anland.consumer")
        );
        assert_eq!(read_cmdline_argv0(&proc.root, 9999), None);
    }
}
