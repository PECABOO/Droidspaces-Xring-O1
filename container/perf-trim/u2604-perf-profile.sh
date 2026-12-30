#!/usr/bin/env bash
# u2604-perf-profile.sh — Read-only performance, memory, CPU wakeup, GPU, and
# systemd unit profiler for the Droidspaces ubuntu2604 GNOME 50 container.
#
# Usage:
#   sudo bash u2604-perf-profile.sh [--label before|after] [--out DIR] [--sample-sec 10]
#
# Safe & read-only:
#   * Never modifies system config, never kills processes, never plays audio.
#   * Exact-PID / read-only tooling only: never broad process-name kills,
#     never runuser -u ubuntu -- sudo.
set -euo pipefail

LABEL="snapshot"
OUT_DIR="/var/log/u2604-perf-profile"
SAMPLE_SEC=10
SESSION_USER="ubuntu"
SESSION_UID="1000"

usage() {
    cat <<'EOF'
Usage: u2604-perf-profile.sh [OPTIONS]
  --label NAME       Report label prefix (default: snapshot)
  --out DIR          Output directory (default: /var/log/u2604-perf-profile)
  --sample-sec N     Idle CPU/GPU sampling window in seconds (default: 10)
  --user NAME        Desktop user (default: ubuntu)
  --uid UID          Desktop UID (default: 1000)
  -h, --help         Show this help
EOF
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --label)      LABEL=${2:?missing label}; shift 2 ;;
        --out)        OUT_DIR=${2:?missing out dir}; shift 2 ;;
        --sample-sec) SAMPLE_SEC=${2:?missing seconds}; shift 2 ;;
        --user)       SESSION_USER=${2:?missing user}; shift 2 ;;
        --uid)        SESSION_UID=${2:?missing uid}; shift 2 ;;
        -h|--help)    usage ;;
        *) printf 'Unknown argument: %s\n' "$1" >&2; exit 2 ;;
    esac
done

case "$SAMPLE_SEC" in
    ''|*[!0-9]*) printf 'Invalid --sample-sec: %s\n' "$SAMPLE_SEC" >&2; exit 2 ;;
esac
[ "$SAMPLE_SEC" -ge 1 ] || SAMPLE_SEC=1

mkdir -p "$OUT_DIR"
TS=$(date '+%Y%m%d-%H%M%S')
TXT_OUT="${OUT_DIR}/${LABEL}-${TS}.txt"
JSON_OUT="${OUT_DIR}/${LABEL}-${TS}.json"

run_user_cmd() {
    local cmd=$1
    if [ "$(id -u)" -eq 0 ]; then
        runuser -u "$SESSION_USER" -- env \
            HOME="/home/${SESSION_USER}" \
            USER="$SESSION_USER" \
            LOGNAME="$SESSION_USER" \
            XDG_RUNTIME_DIR="/run/user/${SESSION_UID}" \
            DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${SESSION_UID}/bus" \
            WAYLAND_DISPLAY="wayland-anland" \
            bash -c "$cmd" 2>/dev/null || true
    elif [ "$(id -un)" = "$SESSION_USER" ]; then
        env \
            HOME="/home/${SESSION_USER}" \
            USER="$SESSION_USER" \
            LOGNAME="$SESSION_USER" \
            XDG_RUNTIME_DIR="/run/user/${SESSION_UID}" \
            DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${SESSION_UID}/bus" \
            WAYLAND_DISPLAY="wayland-anland" \
            bash -c "$cmd" 2>/dev/null || true
    fi
}

{
    echo "=================================================================="
    echo "u2604 Performance Profile Report"
    echo "=================================================================="
    echo "Label      : $LABEL"
    echo "Timestamp  : $(date -Is)"
    echo "Hostname   : $(hostname 2>/dev/null || echo unknown)"
    echo "Kernel     : $(uname -r)"
    echo "Uptime     : $(uptime -p 2>/dev/null || cat /proc/uptime)"
    echo ""

    echo "=== 1. Desktop & GPU Config ==="
    if [ -r /etc/ubuntu2604-desktop.conf ]; then
        cat /etc/ubuntu2604-desktop.conf
    else
        echo "(missing /etc/ubuntu2604-desktop.conf)"
    fi
    echo "Journal /run/log/journal size: $(du -sh /run/log/journal 2>/dev/null | awk '{print $1}' || echo n/a)"
    echo "Journal /var/log/journal size: $(du -sh /var/log/journal 2>/dev/null | awk '{print $1}' || echo n/a)"
    echo ""

    echo "=== 2. System /proc/meminfo & Cgroup ==="
    grep -E '^(MemTotal|MemFree|MemAvailable|Buffers|Cached|SwapTotal|SwapFree|Shmem|Slab|SReclaimable|SUnreclaim):' /proc/meminfo || true
    for cg in /sys/fs/cgroup/memory.current /sys/fs/cgroup/memory.peak /sys/fs/cgroup/memory.high /sys/fs/cgroup/memory.max; do
        if [ -r "$cg" ]; then
            echo "$cg = $(cat "$cg" 2>/dev/null)"
        fi
    done
    echo ""
} > "$TXT_OUT"

echo "[u2604-perf-profile] Sampling PSS/RSS + ${SAMPLE_SEC}s idle CPU/GPU..."

python3 - "$SAMPLE_SEC" "$TXT_OUT" "$JSON_OUT" "$LABEL" <<'PYPROF'
import json
import os
import statistics
import sys
import time

sample_sec = int(sys.argv[1])
txt_out = sys.argv[2]
json_out = sys.argv[3]
label = sys.argv[4]

clk_tck = os.sysconf(os.sysconf_names["SC_CLK_TCK"])

def read_text(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""

def list_pids():
    pids = []
    for name in os.listdir("/proc"):
        if name.isdigit():
            pids.append(int(name))
    return pids

def parse_stat_ticks(pid):
    data = read_text(f"/proc/{pid}/stat")
    if not data:
        return None
    rparen = data.rfind(")")
    if rparen < 0:
        return None
    rest = data[rparen + 2:].split()
    if len(rest) < 20:
        return None
    # rest[11]=utime, rest[12]=stime (14th and 15th fields of /proc/pid/stat)
    try:
        return int(rest[11]) + int(rest[12])
    except ValueError:
        return None

def parse_host_cpu():
    data = read_text("/proc/stat")
    for line in data.splitlines():
        if line.startswith("cpu "):
            parts = line.split()[1:]
            vals = [int(x) for x in parts[:8]]
            total = sum(vals)
            idle = vals[3] + (vals[4] if len(vals) > 4 else 0)
            return total, idle
    return 0, 0

def parse_status_fields(pid):
    data = read_text(f"/proc/{pid}/status")
    uid = -1
    threads = 1
    v_ctxt = 0
    nv_ctxt = 0
    rss_kb = 0
    swap_kb = 0
    for line in data.splitlines():
        if line.startswith("Uid:"):
            parts = line.split()
            if len(parts) >= 2:
                uid = int(parts[1])
        elif line.startswith("Threads:"):
            threads = int(line.split()[1])
        elif line.startswith("voluntary_ctxt_switches:"):
            v_ctxt = int(line.split()[1])
        elif line.startswith("nonvoluntary_ctxt_switches:"):
            nv_ctxt = int(line.split()[1])
        elif line.startswith("VmRSS:"):
            rss_kb = int(line.split()[1])
        elif line.startswith("VmSwap:"):
            swap_kb = int(line.split()[1])
    return uid, threads, v_ctxt + nv_ctxt, rss_kb, swap_kb

def parse_smaps_pss_kb(pid):
    data = read_text(f"/proc/{pid}/smaps_rollup")
    for line in data.splitlines():
        if line.startswith("Pss:"):
            return int(line.split()[1])
    return None

def get_comm_cmd(pid):
    comm = read_text(f"/proc/{pid}/comm").strip()
    raw_cmd = read_text(f"/proc/{pid}/cmdline")
    cmd = raw_cmd.replace("\x00", " ").strip() if raw_cmd else f"[{comm}]"
    return comm, cmd[:110]

# Snapshot t=0
proc_root = os.environ.get("U2604_PERF_PROFILE_PROC", "/proc")
sys_root = os.environ.get("U2604_PERF_PROFILE_SYS", "/sys")
shm_path = os.environ.get("U2604_PERF_PROFILE_SHM", "/dev/shm")
profile_home = os.environ.get("U2604_PERF_PROFILE_HOME", "/home/ubuntu")

def parse_psi(path):
    data = read_text(path)
    out = {}
    for line in data.splitlines():
        parts = line.split()
        if not parts or parts[0] not in ("some", "full"):
            continue
        row = {}
        for tok in parts[1:]:
            if "=" not in tok:
                continue
            k, v = tok.split("=", 1)
            try:
                row[k] = int(v) if k == "total" else float(v)
            except ValueError:
                pass
        if row:
            out[parts[0]] = row
    return out

def read_dev_shm(path):
    try:
        st = os.statvfs(path)
    except OSError:
        return None
    total = st.f_blocks * st.f_frsize
    free = st.f_bfree * st.f_frsize
    avail = st.f_bavail * st.f_frsize
    used = max(0, total - free)
    return {
        "path": path,
        "total_mib": round(total / (1024 * 1024), 2),
        "used_mib": round(used / (1024 * 1024), 2),
        "free_mib": round(free / (1024 * 1024), 2),
        "avail_mib": round(avail / (1024 * 1024), 2),
    }

def read_zram(sroot, proot):
    mm_stat = read_text(os.path.join(sroot, "block", "zram0", "mm_stat")).strip()
    comp_algo = read_text(os.path.join(sroot, "block", "zram0", "comp_algorithm")).strip()
    swap_total_kb = 0
    swap_free_kb = 0
    for line in read_text(os.path.join(proot, "meminfo")).splitlines():
        if line.startswith("SwapTotal:"):
            parts = line.split()
            if len(parts) >= 2 and parts[1].isdigit():
                swap_total_kb = int(parts[1])
        elif line.startswith("SwapFree:"):
            parts = line.split()
            if len(parts) >= 2 and parts[1].isdigit():
                swap_free_kb = int(parts[1])
    info = {
        "swap_total_mib": round(swap_total_kb / 1024.0, 2),
        "swap_used_mib": round(max(0, swap_total_kb - swap_free_kb) / 1024.0, 2),
        "comp_algorithm": comp_algo or None,
    }
    if mm_stat:
        cols = mm_stat.split()
        if len(cols) >= 3 and cols[0].isdigit() and cols[1].isdigit() and cols[2].isdigit():
            orig_b = int(cols[0])
            compr_b = int(cols[1])
            mem_used_b = int(cols[2])
            info["orig_data_mib"] = round(orig_b / (1024 * 1024), 2)
            info["compr_data_mib"] = round(compr_b / (1024 * 1024), 2)
            info["mem_used_total_mib"] = round(mem_used_b / (1024 * 1024), 2)
            info["ratio"] = round(orig_b / compr_b, 2) if compr_b > 0 else None
    return info

def read_mesa_shader_cache(home_dir):
    cache_root = os.path.join(home_dir, ".cache")
    total_bytes = 0
    total_files = 0
    dirs_found = []
    for name in ("mesa_shader_cache", "mesa_shader_cache_db"):
        dpath = os.path.join(cache_root, name)
        if os.path.islink(dpath) or not os.path.isdir(dpath):
            continue
        dirs_found.append(dpath)
        for root, dirs, files in os.walk(dpath, followlinks=False):
            dirs[:] = [d for d in dirs if not os.path.islink(os.path.join(root, d))]
            for fn in files:
                fpath = os.path.join(root, fn)
                if os.path.islink(fpath):
                    continue
                try:
                    st = os.lstat(fpath)
                    total_bytes += st.st_size
                    total_files += 1
                except OSError:
                    pass
    return {
        "dirs": dirs_found,
        "total_mib": round(total_bytes / (1024 * 1024), 2),
        "file_count": total_files,
    }

psi_info = {
    "cpu": parse_psi(os.path.join(proc_root, "pressure", "cpu")),
    "memory": parse_psi(os.path.join(proc_root, "pressure", "memory")),
    "io": parse_psi(os.path.join(proc_root, "pressure", "io")),
}
shm_info = read_dev_shm(shm_path)
zram_info = read_zram(sys_root, proc_root)
shader_cache_info = read_mesa_shader_cache(profile_home)

t0 = time.monotonic()
host0_total, host0_idle = parse_host_cpu()
snap0 = {}
for pid in list_pids():
    ticks = parse_stat_ticks(pid)
    if ticks is None:
        continue
    uid, threads, ctxt, rss_kb, swap_kb = parse_status_fields(pid)
    comm, cmd = get_comm_cmd(pid)
    snap0[pid] = (ticks, ctxt, uid, threads, rss_kb, swap_kb, comm, cmd)

# Sample GPU during the window (once per second)
gpu_freqs = []
gpu_utils = []
gpu_max_freq = read_text("/sys/class/devfreq/gpufreq/max_freq").strip()
gpu_min_freq = read_text("/sys/class/devfreq/gpufreq/min_freq").strip()
gpu_avail = read_text("/sys/class/devfreq/gpufreq/available_frequencies").strip()
bal_mode = read_text("/sys/class/thermal/thermal_message/balance_mode").strip()

for i in range(sample_sec):
    cf = read_text("/sys/class/devfreq/gpufreq/cur_freq").strip()
    ut = read_text("/sys/class/devfreq/gpufreq/dynamic/util").strip()
    if cf.isdigit():
        gpu_freqs.append(int(cf))
    if ut.isdigit():
        gpu_utils.append(int(ut))
    if i < sample_sec - 1:
        time.sleep(1.0)
    else:
        rem = (t0 + sample_sec) - time.monotonic()
        if rem > 0:
            time.sleep(rem)

# Snapshot t=1
t1 = time.monotonic()
wall = max(0.001, t1 - t0)
host1_total, host1_idle = parse_host_cpu()

procs = []
total_pss_kb = 0
total_rss_kb = 0
total_proc_cpu_pct = 0.0
total_ctxt_per_s = 0.0

for pid in list_pids():
    ticks1 = parse_stat_ticks(pid)
    if ticks1 is None:
        continue
    uid, threads, ctxt1, rss_kb, swap_kb = parse_status_fields(pid)
    comm, cmd = get_comm_cmd(pid)
    pss_kb = parse_smaps_pss_kb(pid)
    if pss_kb is None:
        pss_kb = rss_kb

    cpu_pct = 0.0
    ctxt_rate = 0.0
    if pid in snap0 and snap0[pid][6] == comm:
        ticks0, ctxt0 = snap0[pid][0], snap0[pid][1]
        dticks = max(0, ticks1 - ticks0)
        cpu_pct = (dticks / clk_tck) / wall * 100.0
        dctxt = max(0, ctxt1 - ctxt0)
        ctxt_rate = dctxt / wall

    total_pss_kb += pss_kb
    total_rss_kb += rss_kb
    total_proc_cpu_pct += cpu_pct
    total_ctxt_per_s += ctxt_rate
    procs.append({
        "pid": pid,
        "uid": uid,
        "pss_kb": pss_kb,
        "rss_kb": rss_kb,
        "swap_kb": swap_kb,
        "threads": threads,
        "cpu_pct": cpu_pct,
        "ctxt_s": ctxt_rate,
        "comm": comm,
        "cmd": cmd,
    })

host_dt = max(1, host1_total - host0_total)
host_di = max(0, host1_idle - host0_idle)
host_cpu_pct = (host_dt - host_di) / host_dt * 100.0

# Group classification for summary
groups = {
    "gnome_shell_mutter": 0,
    "xwayland_x11": 0,
    "gsd_daemons": 0,
    "audio_pipewire": 0,
    "bloat_candidates": 0,
    "bridges_powersave": 0,
    "system_core": 0,
    "other": 0,
}
bloat_names = (
    "gnome-software", "localsearch", "tinysparql", "evolution-",
    "goa-", "packagekitd", "update-notifier", "networkd-dispat",
    "unattended-upgr", "rsyslogd", "colord", "geoclue", "whoopsie",
    "apport", "gsd-print", "gsd-rfkill", "gsd-smartcard", "gsd-wwan",
    "gsd-wacom", "gsd-sharing", "gsd-usb-protect", "gsd-color",
    "gsd-housekeep", "gsd-disk-util", "gsd-datetime", "gvfs-afc",
    "gvfs-goa", "filter-chain",
)

for p in procs:
    c = p["comm"]
    cmd = p["cmd"]
    pss = p["pss_kb"]
    if c == "gnome-shell":
        groups["gnome_shell_mutter"] += pss
    elif c in ("Xwayland", "Xwayland.real", "mutter-x11-fram", "ibus-x11"):
        groups["xwayland_x11"] += pss
    elif "filter-chain" in cmd or c in ("pipewire", "pipewire-pulse", "wireplumber"):
        if "filter-chain" in cmd:
            groups["bloat_candidates"] += pss
        else:
            groups["audio_pipewire"] += pss
    elif any(c.startswith(b) or b in cmd for b in bloat_names):
        groups["bloat_candidates"] += pss
    elif c.startswith("gsd-"):
        groups["gsd_daemons"] += pss
    elif "u2604-" in c or "u2604-" in cmd:
        groups["bridges_powersave"] += pss
    elif c in ("systemd", "systemd-journal", "systemd-udevd", "systemd-resolve",
               "systemd-network", "systemd-logind", "dbus-daemon", "polkitd",
               "accounts-daemon", "udisksd", "upowerd", "seatd"):
        groups["system_core"] += pss
    else:
        groups["other"] += pss

by_pss = sorted(procs, key=lambda x: x["pss_kb"], reverse=True)
by_cpu = sorted(procs, key=lambda x: (x["cpu_pct"], x["ctxt_s"]), reverse=True)

with open(txt_out, "a", encoding="utf-8") as f:
    f.write("=== 3. Memory Summary (PSS / RSS across container processes) ===\n")
    f.write(f"Process count       : {len(procs)}\n")
    f.write(f"Total Container PSS : {total_pss_kb / 1024:.1f} MiB ({total_pss_kb} KiB)\n")
    f.write(f"Total Container RSS : {total_rss_kb / 1024:.1f} MiB ({total_rss_kb} KiB)\n\n")
    f.write("Group PSS Breakdown:\n")
    for k, v in groups.items():
        f.write(f"  {k:<20s}: {v / 1024:7.1f} MiB\n")
    f.write("\nTop 40 Processes by PSS:\n")
    f.write(f"{'PID':>7s} {'UID':>5s} {'PSS_MB':>8s} {'RSS_MB':>8s} {'THR':>4s} {'COMM':<18s} CMD\n")
    for p in by_pss[:40]:
        f.write(
            f"{p['pid']:>7d} {p['uid']:>5d} {p['pss_kb']/1024:>8.2f} "
            f"{p['rss_kb']/1024:>8.2f} {p['threads']:>4d} {p['comm']:<18s} {p['cmd']}\n"
        )

    f.write(f"\n=== 4. Idle CPU & Wakeups ({wall:.2f}s window) ===\n")
    f.write(f"System-wide CPU busy : {host_cpu_pct:.2f}%\n")
    f.write(f"Container sum CPU%   : {total_proc_cpu_pct:.2f}% (100% = 1 full core)\n")
    f.write(f"Container ctxt/sec   : {total_ctxt_per_s:.1f}/s\n\n")
    f.write("Top 30 Processes by CPU% / Context Switches:\n")
    f.write(f"{'PID':>7s} {'CPU%':>7s} {'CTXT/s':>9s} {'PSS_MB':>8s} {'COMM':<18s} CMD\n")
    for p in by_cpu[:30]:
        f.write(
            f"{p['pid']:>7d} {p['cpu_pct']:>7.2f} {p['ctxt_s']:>9.1f} "
            f"{p['pss_kb']/1024:>8.2f} {p['comm']:<18s} {p['cmd']}\n"
        )

    f.write("\n=== 5. GPU Devfreq & Thermal State ===\n")
    f.write(f"available_frequencies : {gpu_avail or 'n/a'}\n")
    f.write(f"min_freq / max_freq   : {gpu_min_freq or 'n/a'} / {gpu_max_freq or 'n/a'}\n")
    f.write(f"balance_mode          : {bal_mode or 'n/a'}\n")
    if gpu_freqs:
        f.write(
            f"cur_freq ({len(gpu_freqs)} samples) : min={min(gpu_freqs)/1e6:.2f} MHz, "
            f"median={statistics.median(gpu_freqs)/1e6:.2f} MHz, "
            f"max={max(gpu_freqs)/1e6:.2f} MHz\n"
        )
    else:
        f.write("cur_freq              : n/a\n")
    if gpu_utils:
        f.write(
            f"dynamic/util          : min={min(gpu_utils)}%, "
            f"median={statistics.median(gpu_utils):.1f}%, max={max(gpu_utils)}%\n"
        )
    else:
        f.write("dynamic/util          : n/a\n")

    f.write("\n=== 5b. PSI, /dev/shm, zRAM & Mesa Shader Cache (T91) ===\n")
    for kind in ("cpu", "memory", "io"):
        entry = psi_info.get(kind) or {}
        some = entry.get("some")
        full = entry.get("full")
        if some or full:
            s_str = f"some avg10={some.get('avg10', 0):.2f} avg60={some.get('avg60', 0):.2f}" if some else "some n/a"
            f_str = f"full avg10={full.get('avg10', 0):.2f} avg60={full.get('avg60', 0):.2f}" if full else "full n/a"
            f.write(f"PSI {kind:<6s}          : {s_str} | {f_str}\n")
        else:
            f.write(f"PSI {kind:<6s}          : n/a\n")
    if shm_info:
        f.write(
            f"/dev/shm              : total={shm_info['total_mib']:.1f} MiB, "
            f"used={shm_info['used_mib']:.1f} MiB, free={shm_info['free_mib']:.1f} MiB\n"
        )
    else:
        f.write("/dev/shm              : n/a\n")
    f.write(
        f"Swap / zRAM           : swap_used={zram_info['swap_used_mib']:.1f}/{zram_info['swap_total_mib']:.1f} MiB, "
        f"ratio={zram_info.get('ratio', 'n/a')}, algo={zram_info.get('comp_algorithm') or 'n/a'}\n"
    )
    f.write(
        f"Mesa shader cache     : {shader_cache_info['total_mib']:.2f} MiB "
        f"({shader_cache_info['file_count']} files)\n"
    )

summary = {
    "label": label,
    "sample_wall_s": round(wall, 3),
    "process_count": len(procs),
    "total_pss_mib": round(total_pss_kb / 1024.0, 2),
    "total_rss_mib": round(total_rss_kb / 1024.0, 2),
    "container_cpu_pct": round(total_proc_cpu_pct, 2),
    "host_cpu_pct": round(host_cpu_pct, 2),
    "container_ctxt_per_s": round(total_ctxt_per_s, 1),
    "groups_pss_mib": {k: round(v / 1024.0, 2) for k, v in groups.items()},
    "gpu_max_freq": gpu_max_freq,
    "gpu_min_freq": gpu_min_freq,
    "gpu_cur_freq_mhz_median": round(statistics.median(gpu_freqs) / 1e6, 2) if gpu_freqs else None,
    "gpu_util_median": round(statistics.median(gpu_utils), 1) if gpu_utils else None,
    "balance_mode": bal_mode,
    "psi": psi_info,
    "dev_shm": shm_info,
    "zram": zram_info,
    "mesa_shader_cache": shader_cache_info,
    "top_pss": [
        {"comm": p["comm"], "pss_mib": round(p["pss_kb"] / 1024.0, 2), "pid": p["pid"]}
        for p in by_pss[:15]
    ],
    "top_cpu": [
        {"comm": p["comm"], "cpu_pct": round(p["cpu_pct"], 2), "ctxt_s": round(p["ctxt_s"], 1), "pid": p["pid"]}
        for p in by_cpu[:15]
    ],
}
with open(json_out, "w", encoding="utf-8") as jf:
    json.dump(summary, jf, indent=2)
PYPROF

{
    echo ""
    echo "=== 6. Host/Container Powersave & Boost Telemetry ==="
    for sf in /opt/mb-sock/powersave.state /run/u2604-powersave/agent.state /opt/mb-sock/gpufreq-boost.status; do
        echo "--- $sf ---"
        if [ -r "$sf" ]; then
            cat "$sf"
        else
            echo "(not present)"
        fi
    done

    echo ""
    echo "=== 7. Systemd Unit Counts & Running Services ==="
    if command -v systemctl >/dev/null 2>&1; then
        SYS_RUN=$(systemctl list-units --type=service --state=running --no-legend 2>/dev/null | wc -l || echo 0)
        SYS_TIMERS=$(systemctl list-units --type=timer --state=active --no-legend 2>/dev/null | wc -l || echo 0)
        USR_RUN=$(run_user_cmd 'systemctl --user list-units --type=service --state=running --no-legend | wc -l')
        USR_TIMERS=$(run_user_cmd 'systemctl --user list-units --type=timer --state=active --no-legend | wc -l')
        echo "System running services : $SYS_RUN"
        echo "System active timers    : $SYS_TIMERS"
        echo "User running services   : ${USR_RUN:-n/a}"
        echo "User active timers      : ${USR_TIMERS:-n/a}"
        echo ""
        echo "--- System Running Services ---"
        systemctl list-units --type=service --state=running --no-legend --no-pager 2>/dev/null || true
        echo ""
        echo "--- User Running Services ($SESSION_USER) ---"
        run_user_cmd 'systemctl --user list-units --type=service --state=running --no-legend --no-pager'
        echo ""
        echo "--- System Active Timers ---"
        systemctl list-units --type=timer --state=active --no-legend --no-pager 2>/dev/null || true
    fi

    echo ""
    echo "=== 8. Desktop & Subsystem Health Gate ==="
    echo "desktop-session.service      : $(systemctl is-active desktop-session.service 2>/dev/null || true)"
    echo "u2604-touchpad-bridge.service: $(systemctl is-active u2604-touchpad-bridge.service 2>/dev/null || true)"
    echo "u2604-powersave-agent.service: $(systemctl is-active u2604-powersave-agent.service 2>/dev/null || true)"
    echo "accounts-daemon.service      : $(systemctl is-active accounts-daemon.service 2>/dev/null || true)"
    echo "udisks2.service              : $(systemctl is-active udisks2.service 2>/dev/null || true)"
    echo "systemd-resolved.service     : $(systemctl is-active systemd-resolved.service 2>/dev/null || true)"
    echo "polkit.service               : $(systemctl is-active polkit.service 2>/dev/null || true)"
    echo "u2604-kbd-bridge.service     : $(run_user_cmd 'systemctl --user is-active u2604-kbd-bridge.service')"
    echo "u2604-volume-sync.service    : $(run_user_cmd 'systemctl --user is-active u2604-volume-sync.service')"
    echo "pipewire.service             : $(run_user_cmd 'systemctl --user is-active pipewire.service')"
    echo "wireplumber.service          : $(run_user_cmd 'systemctl --user is-active wireplumber.service')"
    echo "Enabled GNOME extensions:"
    run_user_cmd 'gnome-extensions list --enabled | sort'
    echo "Audio server info (read-only, no playback):"
    run_user_cmd 'LC_ALL=C pactl info | grep -E "^(Server Name|Default Sample Spec|Default Sink|Default Source):"'
    echo "Xwayland running? $( (pgrep -x Xwayland >/dev/null 2>&1 || pgrep -x Xwayland.real >/dev/null 2>&1) && echo YES || echo NO)"
    GS_PID=$(pgrep -x gnome-shell | head -n 1 || true)
    if [ -n "$GS_PID" ]; then
        echo "gnome-shell PID=$GS_PID panvk_maps=$(grep -c '/opt/u2604-panvk/lib/' "/proc/$GS_PID/maps" 2>/dev/null || echo 0) llvmpipe=$(grep -cE 'llvmpipe|swrast' "/proc/$GS_PID/maps" 2>/dev/null || echo 0)"
    else
        echo "gnome-shell PID=none"
    fi
    echo "Boot crash scan count: $(journalctl -b --no-pager 2>/dev/null | grep -ciE 'segfault|crashed with signal|SIGSEGV|Fatal server error' || true)"
} >> "$TXT_OUT"

ln -sfn "$TXT_OUT" "${OUT_DIR}/${LABEL}-latest.txt"
ln -sfn "$JSON_OUT" "${OUT_DIR}/${LABEL}-latest.json"

echo "[u2604-perf-profile] Report written:"
echo "  TXT : $TXT_OUT"
echo "  JSON: $JSON_OUT"
cat "$JSON_OUT"
