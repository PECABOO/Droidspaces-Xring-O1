#!/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# ftun-guard-verify.sh — deterministic offline test suite for:
#   1. host/ksu-module/u2604_mali_host/persist/u2604-ftun-guard.sh
#   2. container/desktop-config/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard
#
# Runs completely offline on PC using synthetic mock filesystems. Never touches
# adb, live /proc, or kernel modules.

# shellcheck shell=sh

HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
REPO=$(CDPATH='' cd -- "$HERE/.." && pwd)
GUARD="$REPO/host/ksu-module/u2604_mali_host/persist/u2604-ftun-guard.sh"
GEN="$REPO/container/desktop-config/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard"

PASS=0
FAIL=0
FAILED=""
TMP=""

ok()   { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad()  { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }
check() { if [ "$2" -eq 1 ]; then ok "$1"; else bad "$1"; fi; }

cleanup() {
    [ -n "$TMP" ] && rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

TMP=$(mktemp -d "${TMPDIR:-/tmp}/ftun-guard-test.XXXXXX") || exit 1

make_mock_root() {
    _mr=$1
    rm -rf "$_mr"
    mkdir -p "$_mr/proc/1/ns" "$_mr/proc/2/ns" "$_mr/proc/net" \
             "$_mr/sys/module/ftun/holders" \
             "$_mr/sys/kernel/slab/net_namespace" \
             "$_mr/data/local/Droidspaces/Pids" \
             "$_mr/data/local/Droidspaces/Containers" \
             "$_mr/mnt/Droidspaces" \
             "$_mr/data/adb/u2604-mali-host" \
             "$_mr/bin"
    ln -s "net:[4026531833]" "$_mr/proc/1/ns/net"
    ln -s "net:[4026531833]" "$_mr/proc/2/ns/net"
    cat > "$_mr/proc/modules" <<'EOF'
xr_zram 147456 1 - Live 0x0000000000000000 (OE)
ftun 86016 0 - Live 0x0000000000000000 (OE)
EOF
    cat > "$_mr/proc/slabinfo" <<'EOF'
slabinfo - version: 2.1
net_namespace          0      0   4480    7    8 : tunables    0    0    0 : slabdata      0      0      0
EOF
    printf '0\n' > "$_mr/sys/kernel/slab/net_namespace/aliases"
    printf '0\n' > "$_mr/sys/kernel/slab/net_namespace/objects"
    printf '0\n' > "$_mr/sys/kernel/slab/net_namespace/total_objects"
    cat > "$_mr/proc/net/ftun_stat" <<'EOF'
FtunCurrTxSw                    	0
FtunCurrRxSw                    	0
FtunTxSw                        	0
FtunRxSw                        	0
FtunDecryptError                	0
FtunDecryptRetry                	0
FtunRxNoPadViolation            	0
EOF
    cat > "$_mr/bin/mock-rmmod" <<EOF
#!/bin/sh
echo "\$*" >> "$_mr/rmmod.calls"
grep -v '^ftun ' "$_mr/proc/modules" > "$_mr/proc/modules.new"
mv "$_mr/proc/modules.new" "$_mr/proc/modules"
exit 0
EOF
    chmod 755 "$_mr/bin/mock-rmmod"
}

run_guard() {
    _rg_root=$1
    _rg_mode=$2
    U2604_FTUN_RMMOD="$_rg_root/bin/mock-rmmod" \
        sh "$GUARD" "$_rg_mode" --root "$_rg_root"
}

rmmod_count() {
    if [ -f "$1/rmmod.calls" ]; then
        wc -l < "$1/rmmod.calls" | awk '{ print $1 }'
    else
        printf '0\n'
    fi
}

printf '== ftun-guard-verify.sh ==\n'

# 1. Clean early boot: --check exits 0, does not call rmmod
R="$TMP/clean_check"
make_mock_root "$R"
out=$(run_guard "$R" --check 2>&1)
rc=$?
check "clean --check exit 0" "$([ "$rc" -eq 0 ] && echo 1 || echo 0)"
check "clean --check SAFE_TO_UNLOAD" "$(printf '%s' "$out" | grep -q '^SAFE_TO_UNLOAD:' && echo 1 || echo 0)"
check "clean --check no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 2. Clean early boot: --unload calls mock rmmod ftun ONCE and logs UNLOADED
R="$TMP/clean_unload"
make_mock_root "$R"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "clean --unload exit 0" "$([ "$rc" -eq 0 ] && echo 1 || echo 0)"
check "clean --unload UNLOADED" "$(printf '%s' "$out" | grep -q '^UNLOADED:' && echo 1 || echo 0)"
check "clean --unload rmmod called once" "$([ "$(rmmod_count "$R")" -eq 1 ] && echo 1 || echo 0)"
check "clean --unload rmmod arg ftun" "$([ "$(cat "$R/rmmod.calls" 2>/dev/null)" = "ftun" ] && echo 1 || echo 0)"
check "clean --unload log written" "$(grep -q 'UNLOADED:' "$R/data/adb/u2604-mali-host/ftun-guard.log" 2>/dev/null && echo 1 || echo 0)"

# 3. Already unloaded: exit 0, no rmmod
R="$TMP/absent"
make_mock_root "$R"
grep -v '^ftun ' "$R/proc/modules" > "$R/proc/modules.tmp" && mv "$R/proc/modules.tmp" "$R/proc/modules"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "already absent exit 0" "$([ "$rc" -eq 0 ] && echo 1 || echo 0)"
check "already absent verdict" "$(printf '%s' "$out" | grep -q '^ALREADY_ABSENT:' && echo 1 || echo 0)"
check "already absent no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 4. Multi-netns (5 unique targets) -> REFUSE, no rmmod
R="$TMP/multi_netns"
make_mock_root "$R"
for i in 3 4 5 6; do
    mkdir -p "$R/proc/$i/ns"
    ln -s "net:[402653587$i]" "$R/proc/$i/ns/net"
done
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "multi-netns exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "multi-netns REFUSED unique_netns=5" "$(printf '%s' "$out" | grep -q 'unique_netns=5' && echo 1 || echo 0)"
check "multi-netns no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 5. Prior transient netns (unique=1, slab active=0 num=7) -> REFUSE, no rmmod
R="$TMP/transient_slab"
make_mock_root "$R"
cat > "$R/proc/slabinfo" <<'EOF'
slabinfo - version: 2.1
net_namespace          0      7   4480    7    8 : tunables    0    0    0 : slabdata      1      1      0
EOF
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "transient slab exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "transient slab REFUSED slab_num=7" "$(printf '%s' "$out" | grep -q 'slab_num=7' && echo 1 || echo 0)"
check "transient slab no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 6. Absent net_namespace line in valid slabinfo with no sysfs dir -> ALLOW
R="$TMP/slab_unpopulated"
make_mock_root "$R"
rm -rf "$R/sys/kernel/slab/net_namespace"
cat > "$R/proc/slabinfo" <<'EOF'
slabinfo - version: 2.1
kmalloc-64            10     64     64   64    1 : tunables    0    0    0 : slabdata      1      1      0
EOF
out=$(run_guard "$R" --check 2>&1)
rc=$?
check "unpopulated slab line --check exit 0" "$([ "$rc" -eq 0 ] && echo 1 || echo 0)"
check "unpopulated slab line SAFE_TO_UNLOAD" "$(printf '%s' "$out" | grep -q '^SAFE_TO_UNLOAD:' && echo 1 || echo 0)"

# 7. Merged net_namespace slab (aliases=1) -> REFUSE
R="$TMP/slab_merged"
make_mock_root "$R"
printf '1\n' > "$R/sys/kernel/slab/net_namespace/aliases"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "merged slab REFUSED" "$([ "$rc" -ne 0 ] && printf '%s' "$out" | grep -q 'net_namespace_slab_aliases=1' && echo 1 || echo 0)"
check "merged slab no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 8. Corrupted ftun_stat (4294967296) -> REFUSE, no rmmod
R="$TMP/corrupt_stat"
make_mock_root "$R"
sed -i 's/0$/4294967296/' "$R/proc/net/ftun_stat"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "corrupt ftun_stat exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "corrupt ftun_stat REFUSED 4294967296" "$(printf '%s' "$out" | grep -q '4294967296' && echo 1 || echo 0)"
check "corrupt ftun_stat no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 9. Non-zero refcnt -> REFUSE, no rmmod
R="$TMP/nonzero_refcnt"
make_mock_root "$R"
sed -i 's/^ftun 86016 0 /ftun 86016 2 /' "$R/proc/modules"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "nonzero refcnt exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "nonzero refcnt REFUSED" "$(printf '%s' "$out" | grep -q 'refcnt=2' && echo 1 || echo 0)"
check "nonzero refcnt no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 10. Non-empty holders/ -> REFUSE, no rmmod
R="$TMP/holders_nonempty"
make_mock_root "$R"
: > "$R/sys/module/ftun/holders/dummy_mod"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "holders nonempty exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "holders nonempty REFUSED" "$(printf '%s' "$out" | grep -q 'holder_present=dummy_mod' && echo 1 || echo 0)"
check "holders nonempty no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 11. Active [permanent] module state -> REFUSE, no rmmod
R="$TMP/permanent_mod"
make_mock_root "$R"
cat > "$R/proc/modules" <<'EOF'
ftun 86016 0 - [permanent], Live 0x0000000000000000 (OE)
EOF
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "permanent flag exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "permanent flag REFUSED" "$(printf '%s' "$out" | grep -q 'permanent_flag' && echo 1 || echo 0)"
check "permanent flag no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 12. Active Droidspaces container (Pids/*.pid) -> REFUSE, no rmmod
R="$TMP/ct_pid"
make_mock_root "$R"
mkdir -p "$R/proc/4242"
printf '4242\n' > "$R/data/local/Droidspaces/Pids/ubuntu2604.pid"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "container pid active exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "container pid active REFUSED" "$(printf '%s' "$out" | grep -q 'container_pid_active=ubuntu2604.pid(4242)' && echo 1 || echo 0)"
check "container pid active no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 13. Active Droidspaces container (Containers/*/pid) -> REFUSE, no rmmod
R="$TMP/ct_cdir_pid"
make_mock_root "$R"
mkdir -p "$R/proc/5151" "$R/data/local/Droidspaces/Containers/ubuntu2604"
printf '5151\n' > "$R/data/local/Droidspaces/Containers/ubuntu2604/pid"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "container dir pid exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "container dir pid REFUSED" "$(printf '%s' "$out" | grep -q 'container_pid_active=pid(5151)' && echo 1 || echo 0)"
check "container dir pid no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 14. Active Droidspaces mount -> REFUSE, no rmmod
R="$TMP/ct_mount"
make_mock_root "$R"
mkdir -p "$R/mnt/Droidspaces/ubuntu2604/proc/1"
out=$(run_guard "$R" --unload 2>&1)
rc=$?
check "container mount active exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "container mount active REFUSED" "$(printf '%s' "$out" | grep -q 'container_mount_active=ubuntu2604' && echo 1 || echo 0)"
check "container mount active no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 15. Stale random-suffix *.pid.abc123 must NOT trigger false refusal
R="$TMP/stale_suffix_pid"
make_mock_root "$R"
mkdir -p "$R/proc/9999"
printf '9999\n' > "$R/data/local/Droidspaces/Pids/ubuntu2604.pid.abc123"
out=$(run_guard "$R" --check 2>&1)
rc=$?
check "stale suffix pid ignored" "$([ "$rc" -eq 0 ] && printf '%s' "$out" | grep -q '^SAFE_TO_UNLOAD:' && echo 1 || echo 0)"

# 16. Container systemd generator — /proc/net/ftun_stat ABSENT -> 0 drop-ins
UDIR="$TMP/gen_units"
MDIR="$TMP/gen_mask"
GOUT_ABS="$TMP/gen_out_absent"
GOUT_PRE="$TMP/gen_out_present"
mkdir -p "$UDIR" "$MDIR" "$GOUT_ABS" "$GOUT_PRE"
cat > "$UDIR/polkit.service" <<'EOF'
[Service]
PrivateNetwork=yes
EOF
cat > "$UDIR/accounts-daemon.service" <<'EOF'
[Service]
PrivateNetwork=true
EOF
cat > "$UDIR/polkit-agent-helper@.service" <<'EOF'
[Service]
PrivateNetwork=yes
EOF
cat > "$UDIR/e2scrub_reap.service" <<'EOF'
[Service]
PrivateNetwork=true
EOF
cat > "$UDIR/geoclue.service" <<'EOF'
[Service]
PrivateNetwork=false
EOF
cat > "$UDIR/normal.service" <<'EOF'
[Service]
Type=simple
EOF
ln -s polkit.service "$UDIR/alias-polkit.service"
ln -s /dev/null "$MDIR/e2scrub_reap.service"

U2604_FTUN_STAT="$TMP/no_such_ftun_stat" \
U2604_FTUN_UNIT_DIRS="$UDIR" \
U2604_FTUN_MASK_DIR="$MDIR" \
    sh "$GEN" "$GOUT_ABS"
gen_abs_cnt=$(find "$GOUT_ABS" -mindepth 1 | wc -l | awk '{ print $1 }')
check "generator absent -> 0 drop-ins" "$([ "$gen_abs_cnt" -eq 0 ] && echo 1 || echo 0)"

# 17. Container systemd generator — /proc/net/ftun_stat PRESENT -> exact drop-ins
: > "$TMP/mock_ftun_stat"
U2604_FTUN_STAT="$TMP/mock_ftun_stat" \
U2604_FTUN_UNIT_DIRS="$UDIR" \
U2604_FTUN_MASK_DIR="$MDIR" \
    sh "$GEN" "$GOUT_PRE"
check "generator present -> polkit drop-in" "$(grep -qx 'PrivateNetwork=no' "$GOUT_PRE/polkit.service.d/99-u2604-ftun-guard.conf" 2>/dev/null && echo 1 || echo 0)"
check "generator present -> accounts-daemon drop-in" "$(grep -qx 'PrivateNetwork=no' "$GOUT_PRE/accounts-daemon.service.d/99-u2604-ftun-guard.conf" 2>/dev/null && echo 1 || echo 0)"
check "generator present -> template unit drop-in" "$(grep -qx 'PrivateNetwork=no' "$GOUT_PRE/polkit-agent-helper@.service.d/99-u2604-ftun-guard.conf" 2>/dev/null && echo 1 || echo 0)"
check "generator present -> skips PrivateNetwork=false" "$([ ! -e "$GOUT_PRE/geoclue.service.d" ] && echo 1 || echo 0)"
check "generator present -> skips normal service" "$([ ! -e "$GOUT_PRE/normal.service.d" ] && echo 1 || echo 0)"
check "generator present -> skips symlink alias" "$([ ! -e "$GOUT_PRE/alias-polkit.service.d" ] && echo 1 || echo 0)"
check "generator present -> skips masked unit" "$([ ! -e "$GOUT_PRE/e2scrub_reap.service.d" ] && echo 1 || echo 0)"
gen_pre_cnt=$(find "$GOUT_PRE" -name '99-u2604-ftun-guard.conf' | wc -l | awk '{ print $1 }')
check "generator present -> exact count 3" "$([ "$gen_pre_cnt" -eq 3 ] && echo 1 || echo 0)"

# 18. Regression: BusyBox single-arg readlink (ASH_STANDALONE=1) must not break Gate 3
SERVICE_SH="$REPO/host/ksu-module/u2604_mali_host/service.sh"
make_single_arg_readlink() {
    _sar_dir=$1
    cat > "$_sar_dir/readlink" <<'EOF'
#!/bin/sh
if [ $# -gt 1 ]; then
    printf 'readlink: too many arguments\n' >&2
    exit 1
fi
exec /usr/bin/readlink "$@"
EOF
    chmod 755 "$_sar_dir/readlink"
}

R="$TMP/busybox_readlink_clean"
make_mock_root "$R"
make_single_arg_readlink "$R/bin"
out=$(PATH="$R/bin:$PATH" U2604_FTUN_RMMOD="$R/bin/mock-rmmod" \
    sh "$GUARD" --check --root "$R" 2>&1)
rc=$?
check "busybox single-arg readlink --check exit 0" "$([ "$rc" -eq 0 ] && echo 1 || echo 0)"
check "busybox single-arg readlink SAFE_TO_UNLOAD" "$(printf '%s' "$out" | grep -q '^SAFE_TO_UNLOAD:' && echo 1 || echo 0)"

out=$(PATH="$R/bin:$PATH" U2604_FTUN_RMMOD="$R/bin/mock-rmmod" \
    sh "$GUARD" --unload --root "$R" 2>&1)
rc=$?
check "busybox single-arg readlink --unload exit 0" "$([ "$rc" -eq 0 ] && echo 1 || echo 0)"
check "busybox single-arg readlink rmmod called once" "$([ "$(rmmod_count "$R")" -eq 1 ] && echo 1 || echo 0)"

R="$TMP/busybox_readlink_multi"
make_mock_root "$R"
make_single_arg_readlink "$R/bin"
for i in 3 4 5 6; do
    mkdir -p "$R/proc/$i/ns"
    ln -s "net:[402653587$i]" "$R/proc/$i/ns/net"
done
out=$(PATH="$R/bin:$PATH" U2604_FTUN_RMMOD="$R/bin/mock-rmmod" \
    sh "$GUARD" --unload --root "$R" 2>&1)
rc=$?
check "busybox single-arg readlink multi-netns exit nonzero" "$([ "$rc" -ne 0 ] && echo 1 || echo 0)"
check "busybox single-arg readlink multi-netns unique_netns=5" "$(printf '%s' "$out" | grep -q 'unique_netns=5' && echo 1 || echo 0)"
check "busybox single-arg readlink multi-netns no rmmod" "$([ "$(rmmod_count "$R")" -eq 0 ] && echo 1 || echo 0)"

# 19. service.sh calls u2604-ftun-guard.sh --unload synchronously before gate/start-all
_guard_line=$(awk '/^[[:space:]]*[^#].*u2604-ftun-guard\.sh.*--unload/ { print NR; exit }' "$SERVICE_SH" 2>/dev/null)
_gate_bg_line=$(awk '/^[[:space:]]*[^#].*setsid.*u2604-host-gate\.sh/ { print NR; exit }' "$SERVICE_SH" 2>/dev/null)
_start_all_line=$(awk '/^[[:space:]]*[^#].*u2604-host-gate\.sh.*--start-all/ { print NR; exit }' "$SERVICE_SH" 2>/dev/null)
_guard_is_bg=0
if [ -n "$_guard_line" ]; then
    sed -n "${_guard_line}p" "$SERVICE_SH" | grep -Eq '(^|[[:space:]])&([[:space:]]*$)' && _guard_is_bg=1
fi
check "service.sh invokes ftun guard --unload" "$([ -n "$_guard_line" ] && echo 1 || echo 0)"
check "service.sh ftun guard --unload is synchronous" "$([ -n "$_guard_line" ] && [ "$_guard_is_bg" -eq 0 ] && echo 1 || echo 0)"
check "service.sh ftun guard precedes backgrounded host gate" "$([ -n "$_guard_line" ] && [ -n "$_gate_bg_line" ] && [ "$_guard_line" -lt "$_gate_bg_line" ] && echo 1 || echo 0)"
check "service.sh ftun guard precedes always-on --start-all" "$([ -n "$_guard_line" ] && [ -n "$_start_all_line" ] && [ "$_guard_line" -lt "$_start_all_line" ] && echo 1 || echo 0)"

printf '\n== RESULT: %s passed, %s failed ==\n' "$PASS" "$FAIL"
if [ "$FAIL" -ne 0 ]; then
    printf 'FAILED:%s\n' "$FAILED"
    exit 1
fi
exit 0
