#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# test-t87-schedd.sh -- PC-side verification suite for u2604-schedd (T87).
# Zero adb commands, zero host /proc or cgroup mutations.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
DAEMON_DIR="$REPO_ROOT/host/sched-daemon"
SRC="$DAEMON_DIR/u2604-schedd.c"

PASS=0
FAIL=0

ok() {
    PASS=$((PASS + 1))
    printf 'PASS: %s\n' "$1"
}

fail() {
    FAIL=$((FAIL + 1))
    printf 'FAIL: %s\n' "$1" >&2
}

assert_eq() {
    local actual="$1" expected="$2" msg="$3"
    if [[ "$actual" == "$expected" ]]; then
        ok "$msg"
    else
        fail "$msg (expected='$expected', actual='$actual')"
    fi
}

assert_contains() {
    local file="$1" pattern="$2" msg="$3"
    if grep -qE -- "$pattern" "$file" 2>/dev/null; then
        ok "$msg"
    else
        fail "$msg (pattern '$pattern' not found in $file)"
    fi
}

assert_not_contains() {
    local file="$1" pattern="$2" msg="$3"
    if grep -qE -- "$pattern" "$file" 2>/dev/null; then
        fail "$msg (unexpected pattern '$pattern' found in $file)"
    else
        ok "$msg"
    fi
}

status_get() {
    local file="$1" key="$2"
    awk -F= -v k="$key" '$1 == k { print substr($0, index($0, "=") + 1); exit }' "$file" 2>/dev/null || true
}

TMP="$(mktemp -d "${TMPDIR:-/tmp}/t87-schedd-test.XXXXXX")"
cleanup() {
    rm -rf "$TMP"
}
trap cleanup EXIT

# ---------------------------------------------------------------------------
# 1. Static checks: SPDX, path leaks, zero-fork
# ---------------------------------------------------------------------------
for f in "$SRC" "$DAEMON_DIR/Makefile" "$DAEMON_DIR/README.md" "${BASH_SOURCE[0]}"; do
    if grep -q 'SPDX-License-Identifier: LicenseRef-MITNC-1.0' "$f"; then
        ok "SPDX header present in $(basename "$f")"
    else
        fail "SPDX header missing in $(basename "$f")"
    fi
done

# Check no hardcoded user home path literals in repo files (build pattern dynamically)
LEAK_PAT="/home/""hu"
if grep -rn -- "$LEAK_PAT" "$DAEMON_DIR/u2604-schedd.c" "$DAEMON_DIR/Makefile" "$DAEMON_DIR/README.md" "${BASH_SOURCE[0]}" >/dev/null 2>&1; then
    fail "Hardcoded user home path leak found in T87 source files"
else
    ok "Zero user home path leaks in T87 source files"
fi

if grep -vE '^\s*(/\*|\*|//)' "$SRC" | grep -qE '\b(fork|vfork|posix_spawn|popen|system|execl|execlp|execle|execv|execvp|execve)\s*\('; then
    fail "Forbidden fork/exec call found in u2604-schedd.c"
else
    ok "Pure zero-fork verified in u2604-schedd.c"
fi

if grep -q 'O_NOFOLLOW' "$SRC"; then
    ok "O_NOFOLLOW used for safe file I/O"
else
    fail "O_NOFOLLOW missing in u2604-schedd.c"
fi

# ---------------------------------------------------------------------------
# 2. Build host + ASan/UBSan binaries into $TMP
# ---------------------------------------------------------------------------
HOST_BIN="$TMP/u2604-schedd"
ASAN_BIN="$TMP/u2604-schedd-asan"
PREFIX_MAP="-ffile-prefix-map=$DAEMON_DIR=. -fmacro-prefix-map=$DAEMON_DIR=."

if nice -n 19 gcc -std=c11 -O2 -Wall -Wextra -Werror -D_FORTIFY_SOURCE=2 $PREFIX_MAP -o "$HOST_BIN" "$SRC"; then
    ok "Host -O2 -Wall -Wextra -Werror build succeeded"
else
    fail "Host build failed"
    exit 1
fi

if nice -n 19 gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer $PREFIX_MAP -o "$ASAN_BIN" "$SRC"; then
    ok "ASan/UBSan build succeeded"
else
    fail "ASan/UBSan build failed"
    exit 1
fi

if strings "$HOST_BIN" "$ASAN_BIN" | grep -q -- "$LEAK_PAT"; then
    fail "User home path leaked into compiled host/ASan binaries"
else
    ok "Zero user home path leaks in host/ASan binaries"
fi

STAGED_AARCH64="/home/$(id -un)/build/jinghu-ds/t87-schedd-stage/u2604-schedd-aarch64"
if [[ -f "$STAGED_AARCH64" ]]; then
    if strings "$STAGED_AARCH64" | grep -q -- "$LEAK_PAT"; then
        fail "User home path leaked into staged aarch64 binary"
    else
        ok "Zero user home path leaks in staged aarch64 binary"
    fi
fi

# ---------------------------------------------------------------------------
# Helpers to create mock XRING O1 environment
# ---------------------------------------------------------------------------
make_cpu() {
    local sys_root="$1" cpu="$2" cap="$3" freq="$4" rel="$5"
    local d="$sys_root/devices/system/cpu/cpu$cpu"
    mkdir -p "$d/cpufreq"
    [[ -n "$cap" ]] && printf '%s\n' "$cap" > "$d/cpu_capacity"
    [[ -n "$freq" ]] && printf '%s\n' "$freq" > "$d/cpufreq/cpuinfo_max_freq"
    [[ -n "$rel" ]] && printf '%s\n' "$rel" > "$d/cpufreq/related_cpus"
}

make_xring_env() {
    local root="$1"
    mkdir -p \
        "$root/proc" \
        "$root/sys/class/backlight/panel0-backlight" \
        "$root/cpuset/top-app" "$root/cpuset/foreground" "$root/cpuset/background" \
        "$root/cpuctl/top-app" "$root/cpuctl/foreground" "$root/cpuctl/background" \
        "$root/mali" \
        "$root/ctr_root" \
        "$root/host_root"

    : > "$root/cpuset/cgroup.procs"
    : > "$root/cpuset/top-app/cgroup.procs"
    : > "$root/cpuset/foreground/cgroup.procs"
    : > "$root/cpuset/background/cgroup.procs"
    : > "$root/cpuctl/cgroup.procs"
    : > "$root/cpuctl/top-app/cgroup.procs"
    : > "$root/cpuctl/foreground/cgroup.procs"
    : > "$root/cpuctl/background/cgroup.procs"
    : > "$root/mali/add_prioritized_process"
    : > "$root/mali/remove_prioritized_process"
    printf '120\n' > "$root/sys/class/backlight/panel0-backlight/brightness"
    printf '1000\n' > "$root/ctr.pid"

    # XRING O1 10-core topology (verified read-only)
    make_cpu "$root/sys" 0 322  1795200 "0-1"
    make_cpu "$root/sys" 1 322  1795200 "0-1"
    make_cpu "$root/sys" 2 499  1891200 "2-3"
    make_cpu "$root/sys" 3 499  1891200 "2-3"
    make_cpu "$root/sys" 4 803  3043200 "4-7"
    make_cpu "$root/sys" 5 803  3043200 "4-7"
    make_cpu "$root/sys" 6 803  3043200 "4-7"
    make_cpu "$root/sys" 7 803  3043200 "4-7"
    make_cpu "$root/sys" 8 1024 3696000 "8-9"
    make_cpu "$root/sys" 9 1024 3696000 "8-9"
}

add_mock_proc() {
    local root="$1" pid="$2" comm="$3" cmdline="$4" in_ctr="$5" nice="${6:-0}" cpuset_cg="${7:-}" cpuctl_cg="${8:-}" oom="${9:-}"
    local d="$root/proc/$pid"
    mkdir -p "$d"
    printf '%s\n' "$comm" > "$d/comm"
    printf '%s\0' "$cmdline" > "$d/cmdline"
    # Field 1: pid, 2: (comm), 3: S, ..., 19: nice, ..., 22: starttime
    printf '%s (%s) S 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 %s 1 0 12345 0 0\n' "$pid" "$comm" "$nice" > "$d/stat"
    printf '4:cpuset:/%s\n2:cpu,cpuacct:/%s\n' "$cpuset_cg" "$cpuctl_cg" > "$d/cgroup"
    if [[ "$in_ctr" == "1" ]]; then
        ln -sfn "$root/ctr_root" "$d/root"
    else
        ln -sfn "$root/host_root" "$d/root"
    fi
    if [[ -n "$oom" ]]; then
        printf '%s\n' "$oom" > "$d/oom_score_adj"
    fi
}

export ASAN_OPTIONS="detect_leaks=1:halt_on_error=1:exitcode=42"
export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1:exitcode=43"

# ---------------------------------------------------------------------------
# 3. Full 10-core XRING O1 topology + all 4 tiers + --mali-prio-path
# ---------------------------------------------------------------------------
E1="$TMP/env1"
make_xring_env "$E1"

# Container init + unrelated host process
add_mock_proc "$E1" 1000 "systemd" "/sbin/init" 1 0 "" ""
add_mock_proc "$E1" 1050 "surfaceflinger" "/system/bin/surfaceflinger" 0 -8 "top-app" "top-app"

# Anland consumer (host, foreground oom_score_adj=0)
add_mock_proc "$E1" 1100 "anland.consumer" "com.anland.consumer" 0 0 "foreground" "foreground" 0

# Tier 0 (RT_DESKTOP)
add_mock_proc "$E1" 2001 "gnome-shell" "/usr/bin/gnome-shell" 1 0 "background" "background"
add_mock_proc "$E1" 2002 "Xwayland" "/usr/bin/Xwayland" 1 0 "" ""
add_mock_proc "$E1" 2003 "u2604-kbd-bridg" "/usr/local/bin/u2604-kbd-bridge" 1 0 "" ""
add_mock_proc "$E1" 2004 "u2604-touchpad-" "/usr/local/bin/u2604-touchpad-bridge" 1 0 "" ""
add_mock_proc "$E1" 2005 "u2604-vdecd" "/data/adb/u2604-mali-host/u2604-vdecd" 0 0 "" ""
add_mock_proc "$E1" 2006 "pipewire" "/usr/bin/pipewire" 1 0 "" ""
add_mock_proc "$E1" 2007 "wireplumber" "/usr/bin/wireplumber" 1 0 "" ""
add_mock_proc "$E1" 2008 "pipewire-pulse" "/usr/bin/pipewire-pulse" 1 0 "" ""

# Tier 1 (INTERACTIVE)
add_mock_proc "$E1" 3001 "chromium" "/usr/bin/chromium" 1 0 "" ""
add_mock_proc "$E1" 3002 "firefox" "/usr/bin/firefox" 1 0 "" ""
add_mock_proc "$E1" 3003 "wine64" "/usr/bin/wine64" 1 0 "" ""
add_mock_proc "$E1" 3004 "mpv" "/usr/bin/mpv" 1 0 "" ""

# Tier 2 (BUILD_ISOLATE)
add_mock_proc "$E1" 4001 "ninja" "/usr/bin/ninja" 1 0 "" ""
add_mock_proc "$E1" 4002 "cc1plus" "/usr/libexec/cc1plus" 1 0 "" ""
add_mock_proc "$E1" 4003 "clang++" "/usr/bin/clang++" 1 0 "" ""
add_mock_proc "$E1" 4004 "rustc" "/usr/bin/rustc" 1 0 "" ""
add_mock_proc "$E1" 4005 "lld" "/usr/bin/lld" 1 0 "" ""
add_mock_proc "$E1" 4006 "zstd" "/usr/bin/zstd" 1 0 "" ""
add_mock_proc "$E1" 4007 "localsearch-3" "/usr/libexec/localsearch-3" 1 0 "" ""
add_mock_proc "$E1" 4008 "tracker-miner-f" "/usr/libexec/tracker-miner-fs-3" 1 0 "" ""

"$ASAN_BIN" --once --no-kernel-sched \
    --proc-root "$E1/proc" \
    --sys-root "$E1/sys" \
    --cpuset-root "$E1/cpuset" \
    --cpuctl-root "$E1/cpuctl" \
    --mali-prio-path "$E1/mali" \
    --backlight "$E1/sys/class/backlight/panel0-backlight/brightness" \
    --container-pidfile "$E1/ctr.pid" \
    --container-root "$E1/ctr_root" \
    --no-sentinel "$E1/no-sentinel" \
    --status-file "$E1/status" \
    --action-log "$E1/actions.log"

assert_eq "$(status_get "$E1/status" state)" "active" "E1 state is active"
assert_eq "$(status_get "$E1/status" reason)" "foreground" "E1 reason is foreground"
assert_eq "$(status_get "$E1/status" ncpu)" "10" "E1 discovered 10 CPUs"
assert_eq "$(status_get "$E1/status" num_clusters)" "4" "E1 discovered 4 clusters via related_cpus"
assert_eq "$(status_get "$E1/status" eff_cpus)" "0-1" "E1 efficiency cores are 0-1"
assert_eq "$(status_get "$E1/status" prime_cpus)" "8-9" "E1 prime cores are 8-9"
assert_eq "$(status_get "$E1/status" rt_cpus)" "2-9" "E1 rt_cpus mask is 2-9"
assert_eq "$(status_get "$E1/status" build_cpus)" "0-7" "E1 build_cpus mask is 0-7"
assert_eq "$(status_get "$E1/status" build_active)" "1" "E1 build_active=1"
assert_eq "$(status_get "$E1/status" tier0_count)" "9" "E1 tier0_count=9 (8 ctr + anland)"
assert_eq "$(status_get "$E1/status" tier1_count)" "4" "E1 tier1_count=4"
assert_eq "$(status_get "$E1/status" tier2_count)" "8" "E1 tier2_count=8"
assert_eq "$(status_get "$E1/status" mali_gs_pid)" "2001" "E1 mali_gs_pid=2001"

# Unrelated host process untouched
assert_not_contains "$E1/actions.log" "pid=1050 " "Unrelated host process surfaceflinger untouched"

# Tier 0 verification
assert_contains "$E1/cpuset/top-app/cgroup.procs" "^2001$" "gnome-shell in top-app cpuset"
assert_contains "$E1/cpuctl/top-app/cgroup.procs" "^2001$" "gnome-shell in top-app cpuctl"
assert_contains "$E1/mali/add_prioritized_process" "^2001$" "gnome-shell added to Mali CSF priority"
assert_contains "$E1/actions.log" "nice pid=2001 target=-5 " "gnome-shell nice -5"
assert_contains "$E1/actions.log" "affinity pid=2001 cpus=2-9 " "gnome-shell affinity 2-9"
assert_contains "$E1/actions.log" "nice pid=2003 target=-10 " "kbd bridge nice -10"
assert_contains "$E1/actions.log" "nice pid=2004 target=-10 " "touchpad bridge nice -10"
assert_contains "$E1/actions.log" "nice pid=2005 target=-5 " "u2604-vdecd nice -5"
assert_contains "$E1/actions.log" "nice pid=2006 target=-5 " "pipewire nice -5"
assert_contains "$E1/actions.log" "nice pid=1100 target=-5 " "com.anland.consumer nice -5"
assert_contains "$E1/cpuset/top-app/cgroup.procs" "^1100$" "com.anland.consumer in top-app cpuset"

# Tier 1 while build active -> foreground, nice 0
assert_contains "$E1/cpuset/foreground/cgroup.procs" "^3001$" "chromium in foreground while build active"
assert_contains "$E1/actions.log" "nice pid=3001 target=0 " "chromium nice 0"

# Tier 2 explicitly OUT of top-app, nice +10, build_cpus 0-7
for bpid in 4001 4002 4003 4004 4005 4006 4007 4008; do
    assert_not_contains "$E1/cpuset/top-app/cgroup.procs" "^${bpid}$" "build pid $bpid excluded from top-app cpuset"
    assert_not_contains "$E1/cpuctl/top-app/cgroup.procs" "^${bpid}$" "build pid $bpid excluded from top-app cpuctl"
done
assert_contains "$E1/cpuset/foreground/cgroup.procs" "^4001$" "ninja in foreground cpuset"
assert_contains "$E1/cpuctl/background/cgroup.procs" "^4001$" "ninja in background cpuctl"
assert_contains "$E1/actions.log" "nice pid=4001 target=10 " "ninja nice +10"
assert_contains "$E1/actions.log" "affinity pid=4001 cpus=0-7 " "ninja affinity 0-7 (non-prime)"
assert_contains "$E1/actions.log" "affinity pid=4008 cpus=0-7 " "tracker-miner affinity 0-7"

# ---------------------------------------------------------------------------
# 4. Tier 1 without active build -> top-app
# ---------------------------------------------------------------------------
E2="$TMP/env2"
make_xring_env "$E2"
add_mock_proc "$E2" 1000 "systemd" "/sbin/init" 1 0 "" ""
add_mock_proc "$E2" 1100 "anland.consumer" "com.anland.consumer" 0 0 "" "" 0
add_mock_proc "$E2" 2001 "gnome-shell" "/usr/bin/gnome-shell" 1 0 "" ""
add_mock_proc "$E2" 3001 "chromium" "/usr/bin/chromium" 1 0 "" ""

"$ASAN_BIN" --once --no-kernel-sched \
    --proc-root "$E2/proc" \
    --sys-root "$E2/sys" \
    --cpuset-root "$E2/cpuset" \
    --cpuctl-root "$E2/cpuctl" \
    --mali-prio-path "$E2/mali" \
    --backlight "$E2/sys/class/backlight/panel0-backlight/brightness" \
    --container-pidfile "$E2/ctr.pid" \
    --container-root "$E2/ctr_root" \
    --no-sentinel "$E2/no-sentinel" \
    --status-file "$E2/status"

assert_eq "$(status_get "$E2/status" build_active)" "0" "E2 build_active=0"
assert_contains "$E2/cpuset/top-app/cgroup.procs" "^3001$" "chromium in top-app when no build active"

# ---------------------------------------------------------------------------
# 5. Freeform semantics (3f02cc2): oom_score_adj=102 stays active
# ---------------------------------------------------------------------------
E3="$TMP/env3"
make_xring_env "$E3"
add_mock_proc "$E3" 1000 "systemd" "/sbin/init" 1 0 "" ""
add_mock_proc "$E3" 1100 "anland.consumer" "com.anland.consumer" 0 0 "" "" 102
add_mock_proc "$E3" 2001 "gnome-shell" "/usr/bin/gnome-shell" 1 0 "" ""

"$ASAN_BIN" --once --no-kernel-sched \
    --proc-root "$E3/proc" \
    --sys-root "$E3/sys" \
    --cpuset-root "$E3/cpuset" \
    --cpuctl-root "$E3/cpuctl" \
    --mali-prio-path "$E3/mali" \
    --backlight "$E3/sys/class/backlight/panel0-backlight/brightness" \
    --container-pidfile "$E3/ctr.pid" \
    --container-root "$E3/ctr_root" \
    --no-sentinel "$E3/no-sentinel" \
    --status-file "$E3/status"

assert_eq "$(status_get "$E3/status" state)" "active" "Freeform oom=102 keeps state=active"
assert_eq "$(status_get "$E3/status" reason)" "visible_overlay" "Freeform oom=102 reason=visible_overlay"
assert_eq "$(status_get "$E3/status" anland_visible)" "1" "Freeform oom=102 anland_visible=1"
assert_eq "$(status_get "$E3/status" anland_fg)" "0" "Freeform oom=102 anland_fg=0"

# ---------------------------------------------------------------------------
# 6. Daemon lifecycle: grace -> background revert -> screen-off -> SIGTERM
# ---------------------------------------------------------------------------
E4="$TMP/env4"
make_xring_env "$E4"
add_mock_proc "$E4" 1000 "systemd" "/sbin/init" 1 0 "" ""
add_mock_proc "$E4" 1100 "anland.consumer" "com.anland.consumer" 0 0 "foreground" "foreground" 0
add_mock_proc "$E4" 2001 "gnome-shell" "/usr/bin/gnome-shell" 1 2 "background" "background"

"$ASAN_BIN" --no-kernel-sched --interval-ms 60 --grace-ms 250 \
    --proc-root "$E4/proc" \
    --sys-root "$E4/sys" \
    --cpuset-root "$E4/cpuset" \
    --cpuctl-root "$E4/cpuctl" \
    --mali-prio-path "$E4/mali" \
    --backlight "$E4/sys/class/backlight/panel0-backlight/brightness" \
    --container-pidfile "$E4/ctr.pid" \
    --container-root "$E4/ctr_root" \
    --no-sentinel "$E4/no-sentinel" \
    --status-file "$E4/status" \
    --action-log "$E4/actions.log" &
DPID=$!

sleep 0.18
assert_eq "$(status_get "$E4/status" state)" "active" "Daemon entered active state"

# Push Anland to true background (oom=700) -> should stay in grace first
printf '700\n' > "$E4/proc/1100/oom_score_adj"
sleep 0.08
assert_eq "$(status_get "$E4/status" reason)" "grace" "True background enters grace period"
assert_eq "$(status_get "$E4/status" state)" "active" "Still active during grace period"

# Wait past grace period -> full revert
sleep 0.40
assert_eq "$(status_get "$E4/status" state)" "inactive" "Reverted to inactive after grace"
assert_eq "$(status_get "$E4/status" reason)" "background" "Reason is background after grace"
assert_contains "$E4/mali/remove_prioritized_process" "^2001$" "Mali priority removed on background revert"
assert_contains "$E4/actions.log" "cpuset pid=2001 -> background \(background\)" "gnome-shell orig cpuset restored"
assert_contains "$E4/actions.log" "cpuctl pid=2001 -> background \(background\)" "gnome-shell orig cpuctl restored"
assert_contains "$E4/actions.log" "nice pid=2001 target=2 \(.*background\)" "gnome-shell orig nice=2 restored"
assert_contains "$E4/actions.log" "cpuset pid=1100 -> foreground \(background\)" "com.anland.consumer orig cpuset restored on background"
assert_contains "$E4/actions.log" "cpuctl pid=1100 -> foreground \(background\)" "com.anland.consumer orig cpuctl restored on background"
assert_contains "$E4/actions.log" "nice pid=1100 target=0 \(.*background\)" "com.anland.consumer orig nice=0 restored on background"

# Restore foreground, verify active again, then screen-off revert
: > "$E4/mali/remove_prioritized_process"
printf '0\n' > "$E4/proc/1100/oom_score_adj"
sleep 0.18
assert_eq "$(status_get "$E4/status" state)" "active" "Re-entered active on foreground return"

printf '0\n' > "$E4/sys/class/backlight/panel0-backlight/brightness"
sleep 0.18
assert_eq "$(status_get "$E4/status" state)" "inactive" "Reverted immediately on screen_off"
assert_eq "$(status_get "$E4/status" reason)" "screen_off" "Reason is screen_off"
assert_contains "$E4/mali/remove_prioritized_process" "^2001$" "Mali priority removed on screen_off"
assert_contains "$E4/actions.log" "nice pid=1100 target=0 \(.*screen_off\)" "com.anland.consumer orig nice=0 restored on screen_off"

# Restore screen-on, verify active again, then SIGTERM clean exit & revert
: > "$E4/mali/remove_prioritized_process"
printf '120\n' > "$E4/sys/class/backlight/panel0-backlight/brightness"
sleep 0.18
assert_eq "$(status_get "$E4/status" state)" "active" "Re-entered active on screen on"

kill -TERM "$DPID"
wait "$DPID"
RC=$?
assert_eq "$RC" "0" "Daemon exited 0 cleanly on SIGTERM (0 ASan/UBSan/LSan errors)"
assert_contains "$E4/mali/remove_prioritized_process" "^2001$" "Mali priority removed on SIGTERM"
assert_contains "$E4/actions.log" "nice pid=2001 target=2 \(.*signal\)" "gnome-shell orig nice restored on SIGTERM"
assert_contains "$E4/actions.log" "nice pid=1100 target=0 \(.*signal\)" "com.anland.consumer orig nice=0 restored on SIGTERM"
assert_contains "$E4/actions.log" "cpuset pid=1100 -> foreground \(signal\)" "com.anland.consumer orig cpuset restored on SIGTERM"

# ---------------------------------------------------------------------------
# 7. Opt-out sentinel & --dry-run
# ---------------------------------------------------------------------------
E5="$TMP/env5"
make_xring_env "$E5"
add_mock_proc "$E5" 1000 "systemd" "/sbin/init" 1 0 "" ""
add_mock_proc "$E5" 1100 "anland.consumer" "com.anland.consumer" 0 0 "" "" 0
add_mock_proc "$E5" 2001 "gnome-shell" "/usr/bin/gnome-shell" 1 0 "" ""
touch "$E5/no-sentinel"

"$ASAN_BIN" --once --no-kernel-sched \
    --proc-root "$E5/proc" \
    --sys-root "$E5/sys" \
    --cpuset-root "$E5/cpuset" \
    --cpuctl-root "$E5/cpuctl" \
    --mali-prio-path "$E5/mali" \
    --backlight "$E5/sys/class/backlight/panel0-backlight/brightness" \
    --container-pidfile "$E5/ctr.pid" \
    --container-root "$E5/ctr_root" \
    --no-sentinel "$E5/no-sentinel" \
    --status-file "$E5/status"

assert_eq "$(status_get "$E5/status" state)" "inactive" "Sentinel keeps state inactive"
assert_eq "$(status_get "$E5/status" reason)" "sentinel_disabled" "Sentinel reason is sentinel_disabled"
if [[ -s "$E5/cpuset/top-app/cgroup.procs" ]]; then
    fail "Sentinel wrote to top-app cpuset"
else
    ok "Sentinel performed zero top-app writes"
fi

rm -f "$E5/no-sentinel"
"$ASAN_BIN" --once --dry-run \
    --proc-root "$E5/proc" \
    --sys-root "$E5/sys" \
    --cpuset-root "$E5/cpuset" \
    --cpuctl-root "$E5/cpuctl" \
    --mali-prio-path "$E5/mali" \
    --backlight "$E5/sys/class/backlight/panel0-backlight/brightness" \
    --container-pidfile "$E5/ctr.pid" \
    --container-root "$E5/ctr_root" \
    --no-sentinel "$E5/no-sentinel" \
    --status-file "$E5/status-dry"

if [[ -s "$E5/cpuset/top-app/cgroup.procs" || -s "$E5/mali/add_prioritized_process" ]]; then
    fail "--dry-run mutated cgroup/mali files"
else
    ok "--dry-run performed zero cgroup/mali mutations"
fi

# ---------------------------------------------------------------------------
# 8. Fallback topology test (missing cpu_capacity, sibling related_cpus)
# ---------------------------------------------------------------------------
E6="$TMP/env6"
make_xring_env "$E6"
rm -f "$E6/sys/devices/system/cpu/cpu"*/cpu_capacity
rm -f "$E6/sys/devices/system/cpu/cpu1/cpufreq/cpuinfo_max_freq"
add_mock_proc "$E6" 1000 "systemd" "/sbin/init" 1 0 "" ""
add_mock_proc "$E6" 1100 "anland.consumer" "com.anland.consumer" 0 0 "" "" 0

"$HOST_BIN" --once --dry-run \
    --proc-root "$E6/proc" \
    --sys-root "$E6/sys" \
    --cpuset-root "$E6/cpuset" \
    --cpuctl-root "$E6/cpuctl" \
    --mali-prio-path "$E6/mali" \
    --backlight "$E6/sys/class/backlight/panel0-backlight/brightness" \
    --container-pidfile "$E6/ctr.pid" \
    --container-root "$E6/ctr_root" \
    --no-sentinel "$E6/no-sentinel" \
    --status-file "$E6/status"

assert_eq "$(status_get "$E6/status" eff_cpus)" "0-1" "Fallback max_freq+related_cpus finds eff 0-1"
assert_eq "$(status_get "$E6/status" prime_cpus)" "8-9" "Fallback max_freq+related_cpus finds prime 8-9"

printf '\n=== T87 Test Summary: %d passed, %d failed ===\n' "$PASS" "$FAIL"
[[ "$FAIL" -eq 0 ]]
