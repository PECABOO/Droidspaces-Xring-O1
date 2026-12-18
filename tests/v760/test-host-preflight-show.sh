#!/bin/bash
# test-host-preflight-show.sh — verify the fixed `droidspaces show` running-state
# detection in host/u2604-v760-host-preflight.sh against BOTH the v7.4.0 and
# v7.6.0 show formats (human table, JSON, stopped, similar-name negatives).
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
SCRIPT="$REPO/host/u2604-v760-host-preflight.sh"
FIX="$HERE/fixtures"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

pass=0
fail=0
ok()  { printf 'PASS %s\n' "$*"; pass=$((pass + 1)); }
bad() { printf 'FAIL %s\n' "$*" >&2; fail=$((fail + 1)); }

cat > "$TMP/fake-ds" <<'FAKEDS'
#!/bin/sh
case "${1:-}" in
    version) echo "$FAKE_VER" ;;
    --json)  echo '{"root":1,"pid_ns":1,"mnt_ns":1,"uts_ns":1,"ipc_ns":1,"seccomp":1,"devtmpfs":0,"cgroup2":1,"net_ns":1,"bridge":1,"veth":1,"ipv6_nat":1,"user_ns":1,"mount_api":1,"idmapped_binds":0}' ;;
    show)    cat "$FAKE_SHOW" ;;
    *)       exit 0 ;;
esac
FAKEDS
cat > "$TMP/fake-bb" <<'FAKEBB'
#!/bin/sh
exit 0
FAKEBB
chmod +x "$TMP/fake-ds" "$TMP/fake-bb"

cat > "$TMP/container.config" <<'FAKECFG'
name=ubuntu2604
unprivileged=0
net_mode=nat
bind_mounts=/dev/dma_heap:/dev/dma_heap
FAKECFG
mkdir -p "$TMP/sock"

run_case() {
    local desc=$1 ver=$2 fixture=$3 expect=$4
    FAKE_VER=$ver FAKE_SHOW="$FIX/$fixture" \
    U2604_DS="$TMP/fake-ds" U2604_BB="$TMP/fake-bb" \
    U2604_IMG="$TMP/no-such.img" U2604_CFG="$TMP/container.config" \
    U2604_DSMOD="$TMP/no-mod" U2604_LMKMOD="$TMP/no-lkm" \
    U2604_SOCK_DIR="$TMP/sock" \
        sh "$SCRIPT" >"$TMP/out" 2>&1
    local rc=$?
    if [ "$rc" -ne 0 ]; then
        bad "$desc: preflight exited $rc"
        return
    fi
    case "$expect" in
        running)
            if grep -Fq 'droidspaces reports ubuntu2604 as running' "$TMP/out"; then
                ok "$desc"
            else
                bad "$desc: expected running"
            fi
            ;;
        not-running)
            if grep -Fq 'droidspaces reports ubuntu2604 as not running' "$TMP/out"; then
                ok "$desc"
            else
                bad "$desc: expected not running"
            fi
            ;;
    esac
}

run_case "v7.4.0 table row is RUNNING" v7.4.0 show-v740-running.txt running
run_case "v7.4.0 empty table is not running" v7.4.0 show-v740-stopped.txt not-running
run_case "v7.6.0 table row is RUNNING" v7.6.0 show-v760-running.txt running
run_case "v7.6.0 --json running object is RUNNING" v7.6.0 show-v760-json-running.txt running
run_case "v7.6.0 --json empty running array is not running" v7.6.0 show-v760-json-stopped.txt not-running
run_case "similar container name does not match ubuntu2604" v7.6.0 show-other-container.txt not-running

# info-style output with explicit (RUNNING)
printf 'Container: ubuntu2604 (RUNNING)\n' > "$FIX/info-running.txt"
run_case "info-style (RUNNING) line is RUNNING" v7.6.0 info-running.txt running
rm -f "$FIX/info-running.txt"

if bash -n "$SCRIPT" && shellcheck -S warning "$SCRIPT"; then
    ok "host preflight bash -n + shellcheck"
else
    bad "host preflight syntax/shellcheck"
fi

printf 'show-format tests: pass=%d fail=%d\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
