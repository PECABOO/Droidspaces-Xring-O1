#!/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# Offline unit tests for u2604-sched-tune.sh (PC only, fake sysfs/procfs).
#
# Covers: perf/balanced tiers, hispeed clamping, save-once/restore, thermal
# warm step-down hysteresis, hot cooldown hysteresis/recovery, sentinel and
# profile=off opt-outs, crash recovery (never clobber saved originals),
# idempotent zero sysfs writes, status output, and dynamic thermal zone lookup.

# shellcheck shell=sh
# shellcheck disable=SC2329  # cleanup runs from trap

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../../.." && pwd)
SCRIPT=${SCHED_TUNE:-$ROOT/host/ksu-module/u2604_mali_host/persist/u2604-sched-tune.sh}

PASS=0
FAIL=0
FAILED=""
BASE=""

ok()  { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }

cleanup() {
    [ -n "$BASE" ] && rm -rf "$BASE"
}
trap cleanup EXIT INT TERM

BASE=$(mktemp -d "${TMPDIR:-/tmp}/u2604-sched.XXXXXX") || exit 1
P=$BASE/persist
R=$BASE/run
SYS=$BASE/sys/devices/system/cpu
WALT=$BASE/walt
CPUCTL=$BASE/cpuctl/top-app/cpu.uclamp.min
THERM=$BASE/thermal
BOARD=$THERM/thermal_message/board_sensor_temp
BATT=$BASE/battery/temp
GPU=$BASE/sock/gpufreq-boost.status

unset U2604_SCHED_PERSIST U2604_SCHED_RUN_DIR U2604_SCHED_SYS_CPU_ROOT
unset U2604_SCHED_WALT_ROOT U2604_SCHED_CPUCTL_TOPAPP
unset U2604_SCHED_THERMAL_ROOT U2604_SCHED_BOARD_TEMP_PATH
unset U2604_SCHED_BATT_TEMP_PATH U2604_SCHED_GPU_STATUS_PATH
unset U2604_SCHED_WRITE_HOOK
export PERSIST="$P"
export RUN_DIR="$R"
export SYS_CPU_ROOT="$SYS"
export WALT_ROOT="$WALT"
export CPUCTL_TOPAPP="$CPUCTL"
export THERMAL_ROOT="$THERM"
export BOARD_TEMP_PATH="$BOARD"
export BATT_TEMP_PATH="$BATT"
export GPU_STATUS_PATH="$GPU"

CORE_CTL=$SYS/cpu8/core_ctl/enable
HIS2=$SYS/cpufreq/policy2/xres/hispeed_freq
HIS4=$SYS/cpufreq/policy4/xres/hispeed_freq
HIS8=$SYS/cpufreq/policy8/xres/hispeed_freq
MAX2=$SYS/cpufreq/policy2/scaling_max_freq
MAX4=$SYS/cpufreq/policy4/scaling_max_freq
MAX8=$SYS/cpufreq/policy8/scaling_max_freq
UP=$WALT/sched_upmigrate
DOWN=$WALT/sched_downmigrate
BOOST=$WALT/sched_boost
ROTATE=$WALT/sched_walt_rotate_big_tasks
MINB=$WALT/sched_min_task_util_for_boost
MINU=$WALT/sched_min_task_util_for_uclamp
ORIG=$R/sched-orig.state
TIER=$R/sched-tier.state
APPLIED=$R/sched-applied.state
PROFILE=$P/sched-profile
SENTINEL=$P/no-sched-tune
MT_REF=""

reset_case() {
    rm -rf "$BASE"
    mkdir -p "$P" "$R" "$SYS/cpu8/core_ctl" \
        "$SYS/cpufreq/policy2/xres" "$SYS/cpufreq/policy4/xres" \
        "$SYS/cpufreq/policy8/xres" "$WALT" "${CPUCTL%/*}" \
        "$THERM/thermal_zone0" "$THERM/thermal_zone7" \
        "$THERM/thermal_zone9" "${BOARD%/*}" "${BATT%/*}" "${GPU%/*}"
    printf '1\n' > "$CORE_CTL"
    printf '1363200\n' > "$HIS2"
    printf '1728000\n' > "$HIS4"
    printf '2198400\n' > "$HIS8"
    printf '2400000\n' > "$MAX2"
    printf '3000000\n' > "$MAX4"
    printf '3200000\n' > "$MAX8"
    printf '0.00\n' > "$CPUCTL"
    printf '95 95 95\n' > "$UP"
    printf '85 85 85\n' > "$DOWN"
    printf '0\n' > "$BOOST"
    printf '0\n' > "$ROTATE"
    printf '51\n' > "$MINB"
    printf '51\n' > "$MINU"
    # Decoy zone with an unrelated type and a scary-high temp: must be ignored.
    printf 'cpu-thermal\n' > "$THERM/thermal_zone0/type"
    printf '99999\n' > "$THERM/thermal_zone0/temp"
    printf 'shell-thermal\n' > "$THERM/thermal_zone7/type"
    printf '33000\n' > "$THERM/thermal_zone7/temp"
    printf 'soc-thermal\n' > "$THERM/thermal_zone9/type"
    printf '33000\n' > "$THERM/thermal_zone9/temp"
    printf '33000\n' > "$BOARD"
    printf '320\n' > "$BATT"
    printf 'thermal_guard=0\n' > "$GPU"
    MT_REF=""
}

run_sched() {
    sh "$SCRIPT" "$@"
}

# Test-only write hook simulator: enforces WALT upmigrate >= downmigrate on
# every write (rejecting invalid writes with exit 1 like the kernel -EINVAL)
# and logs every attempt for ordering assertions.
make_write_hook() {
    cat > "$BASE/write-hook.sh" <<'EOF'
#!/bin/sh
_wh_path=$1
_wh_val=$2
printf '%s=%s\n' "${_wh_path##*/}" "$_wh_val" >> "$WRITE_LOG"
case "$_wh_path" in
    "$WALT_ROOT/sched_upmigrate")
        _wh_cur_down=$(cat "$WALT_ROOT/sched_downmigrate" 2>/dev/null)
        _wh_new_first=${_wh_val%% *}
        _wh_down_first=${_wh_cur_down%% *}
        if [ -n "$_wh_new_first" ] && [ -n "$_wh_down_first" ] \
           && [ "$_wh_new_first" -lt "$_wh_down_first" ]; then
            printf 'REJECT up=%s down=%s\n' "$_wh_new_first" "$_wh_down_first" >> "$WRITE_LOG"
            exit 1
        fi
        ;;
    "$WALT_ROOT/sched_downmigrate")
        _wh_cur_up=$(cat "$WALT_ROOT/sched_upmigrate" 2>/dev/null)
        _wh_new_first=${_wh_val%% *}
        _wh_up_first=${_wh_cur_up%% *}
        if [ -n "$_wh_new_first" ] && [ -n "$_wh_up_first" ] \
           && [ "$_wh_new_first" -gt "$_wh_up_first" ]; then
            printf 'REJECT down=%s up=%s\n' "$_wh_new_first" "$_wh_up_first" >> "$WRITE_LOG"
            exit 1
        fi
        ;;
esac
printf '%s\n' "$_wh_val" > "$_wh_path"
EOF
    chmod 755 "$BASE/write-hook.sh"
    : > "$BASE/write.log"
}

run_sched_hook() {
    U2604_SCHED_WRITE_HOOK="$BASE/write-hook.sh" \
        WRITE_LOG="$BASE/write.log" sh "$SCRIPT" "$@"
}

val() {
    cat "$1" 2>/dev/null
}

check_val() { # <desc> <path> <expected>
    _cv_reset_dummy=""
    _cv=$(cat "$2" 2>/dev/null)
    if [ "$_cv" = "$3" ]; then
        ok "$1"
    else
        bad "$1 (got '$_cv', want '$3')"
    fi
}

check_eq() { # <desc> <actual> <expected>
    if [ "$2" = "$3" ]; then
        ok "$1"
    else
        bad "$1 (got '$2', want '$3')"
    fi
}

check() { # <desc> <0|1>
    if [ "$2" = "1" ]; then
        ok "$1"
    else
        bad "$1"
    fi
}

tier() {
    cat "$TIER" 2>/dev/null
}

state_has() { # <file> <literal line>
    [ -f "$1" ] && grep -Fxq -- "$2" "$1" 2>/dev/null
}

set_shell() { printf '%s\n' "$1" > "$THERM/thermal_zone7/temp"; }
set_soc() { printf '%s\n' "$1" > "$THERM/thermal_zone9/temp"; }
set_board() { printf '%s\n' "$1" > "$BOARD"; }
set_batt() { printf '%s\n' "$1" > "$BATT"; }
set_guard() { printf '%s\n' "$1" > "$GPU"; }

freeze_nodes() {
    for _fn in "$CORE_CTL" "$CPUCTL" "$HIS2" "$HIS4" "$HIS8" \
               "$UP" "$DOWN" "$BOOST" "$ROTATE" "$MINB" "$MINU"; do
        touch -t 200001010000 "$_fn" 2>/dev/null || true
    done
    touch -t 200001010000 "$R/.mt_ref" 2>/dev/null || true
    MT_REF=$(stat -c %Y "$R/.mt_ref" 2>/dev/null)
}

nodes_still_frozen() {
    for _nf in "$CORE_CTL" "$CPUCTL" "$HIS2" "$HIS4" "$HIS8" \
               "$UP" "$DOWN" "$BOOST" "$ROTATE" "$MINB" "$MINU"; do
        [ "$(stat -c %Y "$_nf" 2>/dev/null)" = "$MT_REF" ] || return 1
    done
    return 0
}

check_stock() { # <prefix>
    _cs=$1
    check_val "$_cs: core_ctl/enable restored to stock 1" "$CORE_CTL" 1
    check_val "$_cs: uclamp.min restored to stock 0.00" "$CPUCTL" 0.00
    check_val "$_cs: policy2 hispeed restored to stock" "$HIS2" 1363200
    check_val "$_cs: policy4 hispeed restored to stock" "$HIS4" 1728000
    check_val "$_cs: policy8 hispeed restored to stock" "$HIS8" 2198400
    check_val "$_cs: sched_upmigrate restored to normalized stock" "$UP" "95 95 95"
    check_val "$_cs: sched_downmigrate restored to stock" "$DOWN" "85 85 85"
    check_val "$_cs: sched_boost restored to stock 0" "$BOOST" 0
    check_val "$_cs: rotate_big_tasks restored to stock 0" "$ROTATE" 0
    check_val "$_cs: min_task_util_for_boost restored to 51" "$MINB" 51
    check_val "$_cs: min_task_util_for_uclamp restored to 51" "$MINU" 51
}

check_perf() { # <prefix>
    _cp_p=$1
    check_val "$_cp_p: core_ctl/enable unpaused (0)" "$CORE_CTL" 0
    check_val "$_cp_p: uclamp.min perf 50.00" "$CPUCTL" 50.00
    check_val "$_cp_p: policy2 hispeed perf 1536000" "$HIS2" 1536000
    check_val "$_cp_p: policy4 hispeed perf 2544000" "$HIS4" 2544000
    check_val "$_cp_p: policy8 hispeed perf 2793600" "$HIS8" 2793600
    check_val "$_cp_p: sched_upmigrate perf 75 75 75" "$UP" "75 75 75"
    check_val "$_cp_p: sched_downmigrate perf 65 65 65" "$DOWN" "65 65 65"
    check_val "$_cp_p: sched_boost perf 1" "$BOOST" 1
    check_val "$_cp_p: rotate_big_tasks perf 1" "$ROTATE" 1
    check_val "$_cp_p: min_task_util_for_boost perf 35" "$MINB" 35
    check_val "$_cp_p: min_task_util_for_uclamp perf 35" "$MINU" 35
}

check_balanced() { # <prefix> <expected-p4>
    _cb_p=$1
    _cb_p4=$2
    check_val "$_cb_p: core_ctl/enable unpaused (0)" "$CORE_CTL" 0
    check_val "$_cb_p: uclamp.min balanced 25.00" "$CPUCTL" 25.00
    check_val "$_cb_p: policy2 hispeed balanced 1536000" "$HIS2" 1536000
    check_val "$_cb_p: policy4 hispeed balanced $_cb_p4" "$HIS4" "$_cb_p4"
    check_val "$_cb_p: policy8 hispeed balanced 2400000" "$HIS8" 2400000
    check_val "$_cb_p: sched_upmigrate balanced 85 85 85" "$UP" "85 85 85"
    check_val "$_cb_p: sched_downmigrate balanced 75 75 75" "$DOWN" "75 75 75"
    check_val "$_cb_p: sched_boost balanced 0" "$BOOST" 0
    check_val "$_cb_p: rotate_big_tasks balanced 1" "$ROTATE" 1
    check_val "$_cb_p: min_task_util_for_boost balanced 35" "$MINB" 35
    check_val "$_cb_p: min_task_util_for_uclamp balanced 35" "$MINU" 35
}

printf '== u2604-sched-tune unit verification ==\n'

# 1. perf tier exact values, save-once file + permissions, idempotent eval.
reset_case
if run_sched --apply perf; then ok "perf: --apply perf exits 0"; else bad "perf: --apply perf failed"; fi
check_perf "perf"
check_eq "perf: tier state is perf" "$(tier)" "perf"
check "perf: orig state created" "$([ -f "$ORIG" ] && echo 1 || echo 0)"
check_eq "perf: orig state mode 0600" "$(stat -c %a "$ORIG" 2>/dev/null)" "600"
check "perf: orig saves stock core_ctl_enable=1" "$(state_has "$ORIG" "core_ctl_enable=1" && echo 1 || echo 0)"
check "perf: orig saves stock WALT upmigrate" "$(state_has "$ORIG" "sched_upmigrate=95 95 95" && echo 1 || echo 0)"
check "perf: orig saves stock uclamp_min=0.00" "$(state_has "$ORIG" "uclamp_min=0.00" && echo 1 || echo 0)"
check "perf: applied state records tuned values" "$(state_has "$APPLIED" "uclamp_min=50.00" && state_has "$APPLIED" "sched_upmigrate=75 75 75" && echo 1 || echo 0)"
freeze_nodes
run_sched --eval
check "perf: idempotent --eval performs zero sysfs writes" "$(nodes_still_frozen && echo 1 || echo 0)"
check_val "perf: idempotent --eval keeps uclamp 50.00" "$CPUCTL" 50.00
_orig_before=$(cat "$ORIG" 2>/dev/null)
run_sched --eval
check "perf: repeated --eval keeps orig state byte-identical" "$([ "$(cat "$ORIG" 2>/dev/null)" = "$_orig_before" ] && echo 1 || echo 0)"

# 1b. WALT whitespace normalization (tabs/multiple spaces) on save + restore.
reset_case
printf '95\t95  95\n' > "$UP"
run_sched --apply perf
check "normalize: orig normalizes tab/multi-space WALT upmigrate" \
      "$(state_has "$ORIG" "sched_upmigrate=95 95 95" && echo 1 || echo 0)"
run_sched --restore
check_val "normalize: restore writes normalized stock value" "$UP" "95 95 95"

# 2. hispeed clamp against a lower scaling_max_freq.
reset_case
printf '1500000\n' > "$MAX2"
printf '2400000\n' > "$MAX4"
printf '2700000\n' > "$MAX8"
run_sched --apply perf
check_val "clamp: policy2 clamps 1536000 -> 1500000" "$HIS2" 1500000
check_val "clamp: policy4 clamps 2544000 -> 2400000" "$HIS4" 2400000
check_val "clamp: policy8 clamps 2793600 -> 2700000" "$HIS8" 2700000
check "clamp: applied state records clamped policy4" "$(state_has "$APPLIED" "hispeed_p4=2400000" && echo 1 || echo 0)"
run_sched --restore
check_stock "clamp"

# 3. balanced tier exact values + keep-stock policy4 rule.
reset_case
run_sched --apply balanced
check_balanced "balanced" 1728000
check_eq "balanced: tier state is balanced" "$(tier)" "balanced"

reset_case
printf '1800000\n' > "$HIS4"
run_sched --apply balanced
check_val "balanced: keeps stock policy4 when stock >= 1728000" "$HIS4" 1800000

reset_case
printf '1600000\n' > "$HIS4"
run_sched --apply balanced
check_val "balanced: raises lower stock policy4 to 1728000" "$HIS4" 1728000
run_sched --restore
check_val "balanced: restores custom stock policy4 1600000" "$HIS4" 1600000

# 4. save-once across perf -> balanced -> perf, exact restore and cleanup.
reset_case
run_sched --apply perf
_orig_stock=$(cat "$ORIG" 2>/dev/null)
run_sched --apply balanced
check_balanced "save-once balanced" 1728000
check "save-once: perf -> balanced keeps orig unchanged" "$([ "$(cat "$ORIG" 2>/dev/null)" = "$_orig_stock" ] && echo 1 || echo 0)"
run_sched --apply perf
check_perf "save-once perf again"
check "save-once: balanced -> perf keeps orig unchanged" "$([ "$(cat "$ORIG" 2>/dev/null)" = "$_orig_stock" ] && echo 1 || echo 0)"
run_sched --restore
check_stock "restore"
check_eq "restore: tier set off" "$(tier)" "off"
check "restore: sched-orig.state removed" "$([ ! -e "$ORIG" ] && echo 1 || echo 0)"
check "restore: sched-applied.state removed" "$([ ! -e "$APPLIED" ] && echo 1 || echo 0)"
run_sched --restore
check_eq "restore: second --restore idempotent tier off" "$(tier)" "off"
check_stock "restore2"

# 5. warm step-down perf -> balanced at 45C, hysteresis at 43C, back at 41C.
reset_case
run_sched --eval
check_eq "thermal: default profile perf applied" "$(tier)" "perf"
set_shell 45000
run_sched --eval
check_eq "thermal: shell 45C steps perf -> balanced" "$(tier)" "balanced"
check_balanced "thermal stepdown" 1728000
set_shell 43000
run_sched --eval
check_eq "thermal: hysteresis holds balanced at 43C" "$(tier)" "balanced"
check_val "thermal: hysteresis keeps balanced uclamp 25.00" "$CPUCTL" 25.00
set_shell 41000
run_sched --eval
check_eq "thermal: shell 41C returns balanced -> perf" "$(tier)" "perf"
check_perf "thermal recover"
set_board 43000
run_sched --eval
check_eq "thermal: board 43C triggers warm step-down" "$(tier)" "balanced"
set_board 33000

# SoC warm threshold (86C) / recovery hysteresis (80C).
reset_case
run_sched --apply perf
set_soc 86000
run_sched --eval
check_eq "thermal: soc 86C boundary triggers warm balanced" "$(tier)" "balanced"
check_balanced "thermal soc 86C stepdown" 1728000
set_soc 80000
run_sched --eval
check_eq "thermal: soc 80C boundary holds balanced hysteresis" "$(tier)" "balanced"
set_soc 79999
run_sched --eval
check_eq "thermal: soc 79.999C recovers balanced -> perf" "$(tier)" "perf"
check_perf "thermal soc recover"

# Cool chassis with soc 85C must not prematurely step down/cooldown.
reset_case
run_sched --apply perf
set_shell 35000
set_board 38000
set_soc 85000
set_batt 349
run_sched --eval
check_eq "thermal: soc 85C with cool chassis stays perf" "$(tier)" "perf"
check_perf "thermal soc 85C cool chassis"

# 6. hot cooldown triggers, hysteresis and recovery.
hot_trigger_case() { # <desc> <shell> <soc> <batt> <guard>
    _ht_desc=$1
    reset_case
    run_sched --apply perf
    set_shell "$2"
    set_soc "$3"
    set_batt "$4"
    set_guard "$5"
    run_sched --eval
    check_eq "cooldown ($_ht_desc): tier cooldown" "$(tier)" "cooldown"
    check_stock "cooldown ($_ht_desc)"
    check "cooldown ($_ht_desc): applied state removed" "$([ ! -e "$APPLIED" ] && echo 1 || echo 0)"
    check "cooldown ($_ht_desc): orig state kept for recovery" "$([ -f "$ORIG" ] && echo 1 || echo 0)"
}

hot_trigger_case "shell 49C" 49000 33000 320 "thermal_guard=0"
hot_trigger_case "soc 92C" 33000 92000 320 "thermal_guard=0"
hot_trigger_case "battery 41.0C" 33000 33000 410 "thermal_guard=0"
hot_trigger_case "thermal_guard=1" 33000 33000 320 "thermal_guard=1"
hot_trigger_case "THERMAL_COOLDOWN" 33000 33000 320 "THERMAL_COOLDOWN"

# SoC below 92C hot boundary stays warm balanced (never cooldown).
reset_case
run_sched --apply perf
set_soc 91999
run_sched --eval
check_eq "thermal: soc 91.999C below hot threshold stays balanced not cooldown" "$(tier)" "balanced"
check_balanced "thermal soc below hot" 1728000

# Battery 41.0C trigger had board 33000? hot trigger overlays board only via
# default; board 47C case needs board temp set, so run that one explicitly.
reset_case
run_sched --apply perf
set_board 47000
run_sched --eval
check_eq "cooldown (board 47C): tier cooldown" "$(tier)" "cooldown"
check_stock "cooldown (board 47C)"
set_board 33000
run_sched --eval
check_eq "cooldown: cools back below recovery thresholds -> perf" "$(tier)" "perf"
check_perf "cooldown recovery"

# Hysteresis: hot at 49C, hold at 44C, recover only below 43/41/86/40C.
reset_case
run_sched --apply perf
set_shell 49000
run_sched --eval
check_eq "hysteresis: 49C enters cooldown" "$(tier)" "cooldown"
check_stock "hysteresis enter"
set_shell 44000
run_sched --eval
check_eq "hysteresis: 44C holds cooldown" "$(tier)" "cooldown"
check_stock "hysteresis hold"
set_shell 43000
run_sched --eval
check_eq "hysteresis: 43C (boundary) still holds cooldown" "$(tier)" "cooldown"
set_shell 42000
set_board 40000
set_soc 86000
set_batt 390
run_sched --eval
check_eq "hysteresis: soc 86C boundary still holds cooldown" "$(tier)" "cooldown"
check_stock "hysteresis soc 86C hold"
set_soc 85999
run_sched --eval
check_eq "hysteresis: below 43/41/86/40 recovers to perf" "$(tier)" "perf"
check_perf "hysteresis recover"

# SoC hot hysteresis: 92C enters cooldown, 90/86C hold, below 86C recovers.
reset_case
run_sched --apply perf
set_soc 92000
run_sched --eval
check_eq "soc hot hysteresis: 92C enters cooldown" "$(tier)" "cooldown"
check_stock "soc hot hysteresis enter"
set_soc 90000
run_sched --eval
check_eq "soc hot hysteresis: 90C holds cooldown" "$(tier)" "cooldown"
set_soc 86000
run_sched --eval
check_eq "soc hot hysteresis: 86C boundary holds cooldown" "$(tier)" "cooldown"
set_soc 85999
run_sched --eval
check_eq "soc hot hysteresis: below 86C recovers to perf" "$(tier)" "perf"
check_perf "soc hot hysteresis recover"

reset_case
run_sched --apply perf
set_shell 32000
set_batt 410
run_sched --eval
check_eq "hysteresis: battery 41.0C enters cooldown" "$(tier)" "cooldown"
set_batt 400
run_sched --eval
check_eq "hysteresis: battery 40.0C boundary holds cooldown" "$(tier)" "cooldown"
set_batt 390
run_sched --eval
check_eq "hysteresis: battery 39.0C recovers to perf" "$(tier)" "perf"

# 7. no-sched-tune sentinel and sched-profile=off refuse & restore immediately.
reset_case
: > "$SENTINEL"
run_sched --apply perf
check_stock "sentinel fresh"
check_eq "sentinel fresh: tier off" "$(tier)" "off"
check "sentinel fresh: no orig state" "$([ ! -e "$ORIG" ] && [ ! -e "$APPLIED" ] && echo 1 || echo 0)"
rm -f "$SENTINEL"
run_sched --apply perf
check_perf "sentinel removed apply"
: > "$SENTINEL"
run_sched --eval
check_stock "sentinel restore"
check_eq "sentinel restore: tier off" "$(tier)" "off"
check "sentinel restore: state files removed" "$([ ! -e "$ORIG" ] && [ ! -e "$APPLIED" ] && echo 1 || echo 0)"

reset_case
if _out=$(run_sched --profile off); then :; else bad "profile off: --profile off failed"; fi
check_eq "profile off: file persisted" "$(val "$PROFILE")" "off"
check "profile off: confirmation printed" "$(printf '%s' "$_out" | grep -q 'sched-profile=off' && echo 1 || echo 0)"
run_sched --apply perf
check_stock "profile off fresh"
check_eq "profile off fresh: tier off" "$(tier)" "off"
run_sched --profile perf >/dev/null
run_sched --apply perf
check_perf "profile perf apply"
run_sched --profile off >/dev/null
run_sched --eval
check_stock "profile off restore"
check_eq "profile off restore: tier off" "$(tier)" "off"
check "profile off restore: state files removed" "$([ ! -e "$ORIG" ] && [ ! -e "$APPLIED" ] && echo 1 || echo 0)"
if run_sched --profile bogus >/dev/null 2>&1; then
    bad "profile invalid: should fail"
else
    ok "profile invalid: rejected non-zero"
fi

# 8. crash recovery: pre-existing orig state is never overwritten by tuned values.
reset_case
run_sched --apply perf
cp "$ORIG" "$R/orig.snapshot"
rm -f "$TIER" "$APPLIED"
# Simulate a crash that left sysfs tuned but removed runtime tier markers.
set_shell 49000
set_shell 33000
run_sched --apply perf
check "crash recovery: orig state byte-identical after restart apply" \
      "$(cmp -s "$ORIG" "$R/orig.snapshot" && echo 1 || echo 0)"
check "crash recovery: orig still stock, not tuned" \
      "$(state_has "$ORIG" "core_ctl_enable=1" && state_has "$ORIG" "uclamp_min=0.00" && ! state_has "$ORIG" "core_ctl_enable=0" && echo 1 || echo 0)"
run_sched --restore
check_stock "crash recovery restore"

reset_case
printf 'core_ctl_enable=1\nuclamp_min=0.00\nhispeed_p2=1363200\nhispeed_p4=1728000\nhispeed_p8=2198400\nsched_upmigrate=95 95 95\nsched_downmigrate=85 85 85\nsched_boost=0\nsched_walt_rotate_big_tasks=0\nsched_min_task_util_for_boost=51\nsched_min_task_util_for_uclamp=51\n' > "$ORIG"
chmod 600 "$ORIG"
cp "$ORIG" "$R/orig.snapshot2"
printf '0\n' > "$CORE_CTL"
printf '50.00\n' > "$CPUCTL"
run_sched --apply perf
check "crash recovery: pre-seeded orig never overwritten" \
      "$(cmp -s "$ORIG" "$R/orig.snapshot2" && echo 1 || echo 0)"
run_sched --restore
check_stock "crash recovery seeded"

# 8b. WALT kernel invariant upmigrate >= downmigrate across every transition.
reset_case
make_write_hook
run_sched_hook --apply perf
check_val "walt-order stock 95/85 -> perf 75/65: downmigrate 65" "$DOWN" "65 65 65"
check_val "walt-order stock 95/85 -> perf 75/65: upmigrate 75" "$UP" "75 75 75"
check "walt-order stock->perf: no kernel rejection with down-first order" \
      "$(! grep -q '^REJECT' "$BASE/write.log" && echo 1 || echo 0)"
_walt_first=$(grep -E '^sched_(up|down)migrate=' "$BASE/write.log" | head -n 1)
check_eq "walt-order stock->perf: downmigrate written before upmigrate" \
         "$_walt_first" "sched_downmigrate=65 65 65"

: > "$BASE/write.log"
run_sched_hook --apply balanced
check_val "walt-invariant perf 75/65 -> balanced 85/75: upmigrate 85" "$UP" "85 85 85"
check_val "walt-invariant perf 75/65 -> balanced 85/75: downmigrate 75" "$DOWN" "75 75 75"
_walt_first=$(grep -E '^sched_(up|down)migrate=' "$BASE/write.log" | head -n 1)
check_eq "walt-order perf->balanced: downmigrate attempted first" \
         "$_walt_first" "sched_downmigrate=75 75 75"

reset_case
make_write_hook
run_sched_hook --apply perf
: > "$BASE/write.log"
run_sched_hook --restore
check_val "walt-invariant perf 75/65 -> restore 95/85: upmigrate 95" "$UP" "95 95 95"
check_val "walt-invariant perf 75/65 -> restore 95/85: downmigrate 85" "$DOWN" "85 85 85"
check_eq "walt-invariant restore: tier off" "$(tier)" "off"
check "walt-invariant restore: simulated kernel rejected raising down first" \
      "$(grep -Fxq 'REJECT down=85 up=75' "$BASE/write.log" && echo 1 || echo 0)"
_walt_last=$(grep -E '^sched_(up|down)migrate=' "$BASE/write.log" | tail -n 1)
check_eq "walt-invariant restore: retries downmigrate after upmigrate" \
         "$_walt_last" "sched_downmigrate=85 85 85"

# 9. dynamic thermal zone lookup, missing sensor graceful degradation, status.
reset_case
mv "$THERM/thermal_zone7" "$THERM/thermal_zone11"
run_sched --apply perf
run_sched --eval
check_eq "dynamic zones: resolves renamed shell zone, ignores decoy" "$(tier)" "perf"
printf '49000\n' > "$THERM/thermal_zone11/temp"
run_sched --eval
check_eq "dynamic zones: renamed shell zone triggers cooldown" "$(tier)" "cooldown"

reset_case
rm -f "$BOARD" "$BATT"
printf '49000\n' > "$THERM/thermal_zone7/temp"
run_sched --apply perf
check_eq "missing sensors: hot shell still cools even without board/batt" "$(tier)" "cooldown"
check_stock "missing sensors cooldown"
rm -f "$GPU" "$THERM/thermal_zone9/temp"
printf '33000\n' > "$THERM/thermal_zone7/temp"
run_sched --eval
check_eq "missing sensors: cool recovery still works with missing nodes" "$(tier)" "perf"

reset_case
run_sched --apply perf
_out=$(run_sched --status)
check "status: prints profile" "$(printf '%s\n' "$_out" | grep -qx 'profile=perf' && echo 1 || echo 0)"
check "status: prints tier" "$(printf '%s\n' "$_out" | grep -qx 'tier=perf' && echo 1 || echo 0)"
check "status: prints sentinel" "$(printf '%s\n' "$_out" | grep -qx 'sentinel=absent' && echo 1 || echo 0)"
check "status: prints thermal shell reading" "$(printf '%s\n' "$_out" | grep -qx 'shell=33000' && echo 1 || echo 0)"
check "status: prints thermal battery reading" "$(printf '%s\n' "$_out" | grep -qx 'battery=320' && echo 1 || echo 0)"
check "status: prints current uclamp_min" "$(printf '%s\n' "$_out" | grep -qx 'uclamp_min=50.00' && echo 1 || echo 0)"
check "status: prints current hispeed_p8" "$(printf '%s\n' "$_out" | grep -qx 'hispeed_p8=2793600' && echo 1 || echo 0)"

printf '\nsched-tune: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -ne 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0
