#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# End-to-end host integration tests for the T86 hardware video encode bridge.
# Binaries are read from BUILD_DIR (default: ./build) built by build.sh.
# Runs:
#   - --isolate 1 worker-process isolation suite (AVC fd path, HEVC inline
#     path, FORCE_IDR, raw protocol error/edge cases, max-sessions BUSY,
#     SO_PEERCRED reject, parent Threads=1 / exact fd baseline / worker fd=4,
#     active-worker SIGTERM cleanup)
#   - --isolate 0 in-process suite via U2604_VENC_SOCK environment override
#   - --sock alias smoke test
#   - source/binary host-home-path scan

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
if [[ ! -d "$BUILD_DIR" ]]; then
    echo "error: missing build directory (run build.sh first): $BUILD_DIR" >&2
    exit 1
fi
BUILD_DIR="$(cd -- "$BUILD_DIR" && pwd)"

DAEMON="$BUILD_DIR/u2604-vencd-host-mock"
CLIENT="$BUILD_DIR/u2604-venc-client-host"
PY_HELPER="$SCRIPT_DIR/test_venc_raw.py"

for path in "$DAEMON" "$CLIENT"; do
    if [[ ! -x "$path" ]]; then
        echo "error: missing executable (run build.sh first): $path" >&2
        exit 1
    fi
done
if [[ ! -f "$PY_HELPER" ]]; then
    echo "error: missing helper: $PY_HELPER" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is required" >&2
    exit 1
fi

TMP="$(mktemp -d)"
DAEMON_PID=""
REJECT_PID=""
HOLDER_PID=""
PASS=0
FAIL=0

cleanup() {
    if [[ -n "$HOLDER_PID" ]] && kill -0 "$HOLDER_PID" 2>/dev/null; then
        kill -TERM "$HOLDER_PID" 2>/dev/null || true
        wait "$HOLDER_PID" 2>/dev/null || true
    fi
    if [[ -n "$REJECT_PID" ]] && kill -0 "$REJECT_PID" 2>/dev/null; then
        kill -TERM "$REJECT_PID" 2>/dev/null || true
        wait "$REJECT_PID" 2>/dev/null || true
    fi
    if [[ -n "$DAEMON_PID" ]] && kill -0 "$DAEMON_PID" 2>/dev/null; then
        kill -TERM "$DAEMON_PID" 2>/dev/null || true
        wait "$DAEMON_PID" 2>/dev/null || true
    fi
    rm -rf "$TMP"
}
trap cleanup EXIT

pass() {
    PASS=$((PASS + 1))
    printf 'PASS: %s\n' "$1"
}

fail() {
    FAIL=$((FAIL + 1))
    printf 'FAIL: %s\n' "$1" >&2
}

wait_for_socket() {
    local path="$1" pid="$2" _
    for _ in $(seq 1 150); do
        if [[ -S "$path" ]]; then
            return 0
        fi
        if ! kill -0 "$pid" 2>/dev/null; then
            return 1
        fi
        sleep 0.02
    done
    return 1
}

wait_for_file() {
    local path="$1" pid="$2" _
    for _ in $(seq 1 250); do
        if [[ -f "$path" ]]; then
            return 0
        fi
        if ! kill -0 "$pid" 2>/dev/null; then
            return 1
        fi
        sleep 0.02
    done
    return 1
}

count_fds() {
    local pid="$1"
    find "/proc/$pid/fd" -mindepth 1 -maxdepth 1 2>/dev/null | wc -l | tr -d ' '
}

wait_fds_equal() {
    local pid="$1" expected="$2" current="" _
    for _ in $(seq 1 200); do
        current="$(count_fds "$pid")"
        if [[ "$current" == "$expected" ]]; then
            return 0
        fi
        sleep 0.02
    done
    return 1
}

children_of() {
    local pid="$1"
    cat "/proc/$pid/task/$pid/children" 2>/dev/null || true
}

wait_children_empty() {
    local pid="$1" current="" _
    for _ in $(seq 1 250); do
        current="$(children_of "$pid")"
        if [[ -z "${current// /}" ]]; then
            return 0
        fi
        sleep 0.02
    done
    return 1
}

cpu_ticks() {
    local pid="$1"
    awk '{print $14 + $15}' "/proc/$pid/stat"
}

field() {
    local file="$1" key="$2"
    awk -F= -v k="$key" '$1 == k {print $2; exit}' "$file"
}

check_field() {
    local file="$1" key="$2" expected="$3" label="$4" actual=""
    actual="$(field "$file" "$key")"
    if [[ "$actual" == "$expected" ]]; then
        pass "$label ($key=$actual)"
    else
        fail "$label (expected $key=$expected, got ${actual:-<empty>})"
    fi
}

run_client() {
    local out_file="$1" err_file="$2"
    shift 2
    local rc=0
    "$CLIENT" "$@" >"$out_file" 2>"$err_file" || rc=$?
    if [[ "$rc" -eq 0 ]]; then
        pass "client exit 0: $out_file"
    else
        fail "client exit $rc: $out_file"
        cat "$err_file" >&2 || true
    fi
}

validate_avc_file() {
    local path="$1"
    python3 - "$path" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
if not data.startswith(b'\x00\x00\x00\x01') and not data.startswith(b'\x00\x00\x01'):
    raise SystemExit('missing Annex-B start code')
scs = []
i = 0
n = len(data)
while i + 3 <= n:
    if data[i] == 0 and data[i+1] == 0 and data[i+2] == 1:
        four = i > 0 and data[i-1] == 0
        scs.append((i - 1 if four else i, i + 3))
        i += 3
    else:
        i += 1
types = []
for k, (_s, ns) in enumerate(scs):
    ne = scs[k+1][0] if k + 1 < len(scs) else n
    if ne > ns:
        types.append(data[ns] & 0x1f)
if sorted(set(t for t in types if t in (1, 5, 7, 8))) != [1, 5, 7, 8]:
    raise SystemExit('unexpected AVC NAL types: %r' % (sorted(set(types)),))
if types.count(5) != 3 or types.count(7) != 3 or types.count(8) != 3:
    raise SystemExit('unexpected AVC IDR/SPS/PPS counts: %r' % (types,))
if types.count(1) != 7:
    raise SystemExit('unexpected AVC non-IDR slice count: %r' % (types,))
PY
}

validate_hevc_file() {
    local path="$1"
    python3 - "$path" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
if not data.startswith(b'\x00\x00\x00\x01') and not data.startswith(b'\x00\x00\x01'):
    raise SystemExit('missing Annex-B start code')
scs = []
i = 0
n = len(data)
while i + 3 <= n:
    if data[i] == 0 and data[i+1] == 0 and data[i+2] == 1:
        four = i > 0 and data[i-1] == 0
        scs.append((i - 1 if four else i, i + 3))
        i += 3
    else:
        i += 1
types = []
for k, (_s, ns) in enumerate(scs):
    ne = scs[k+1][0] if k + 1 < len(scs) else n
    if ne > ns and ne - ns >= 2:
        types.append((data[ns] >> 1) & 0x3f)
if not {32, 33, 34, 19, 1}.issubset(set(types)):
    raise SystemExit('unexpected HEVC NAL types: %r' % (sorted(set(types)),))
for t in (32, 33, 34, 19):
    if types.count(t) != 3:
        raise SystemExit('unexpected HEVC NAL type %d count: %r' % (t, types))
if types.count(1) != 5:
    raise SystemExit('unexpected HEVC TRAIL_R count: %r' % (types,))
PY
}

# ---------------------------------------------------------------------------
# Suite A: --isolate 1 (default) full worker isolation + protocol coverage
# ---------------------------------------------------------------------------
run_isolate1_suite() {
    local sock="$TMP/venc_iso1.sock"
    local pidfile="$TMP/vencd_iso1.pid"
    local log="$TMP/daemon_iso1.log"
    local baseline_fds="" threads="" t1="" t2="" pid_content="" sock_mode=""
    local out="" err="" raw_out="" raw_rc=0 raw_passed="" raw_failed=""
    local busy_out="" busy_rc=0 busy_passed="" busy_failed=""
    local reject_sock="$TMP/venc_reject_iso1.sock"
    local reject_log="$TMP/reject_iso1.log"
    local reject_out="$TMP/reject_iso1.out"
    local reject_rc=0
    local holder_ready="$TMP/iso1_holder_ready"
    local holder_out="$TMP/iso1_holder.out"
    local holder_err="$TMP/iso1_holder.err"
    local children="" child_pid="" parent_fds="" worker_fds=""
    local parent_rc=0 holder_rc=0 all_gone=1
    local -a child_pids=()
    local input_nv12="$TMP/input_320x240.nv12"
    local out_nv12="$TMP/out_input.nv12"
    local in_rc=0

    "$DAEMON" --socket "$sock" --max-sessions 4 --isolate 1 \
        --mock-backend --allow-uid "0,1000,2000,$(id -u)" \
        --pidfile "$pidfile" --verbose >"$log" 2>&1 &
    DAEMON_PID=$!
    if wait_for_socket "$sock" "$DAEMON_PID"; then
        pass "isolate1 daemon listening socket ready"
    else
        fail "isolate1 daemon failed to create listening socket"
        cat "$log" >&2 || true
        exit 1
    fi
    pid_content="$(tr -d '\n' <"$pidfile")"
    if [[ "$pid_content" == "$DAEMON_PID" ]]; then
        pass "isolate1 pidfile contains parent pid"
    else
        fail "isolate1 pidfile mismatch (got '$pid_content', expected '$DAEMON_PID')"
    fi
    sock_mode="$(stat -c '%a' "$sock")"
    if [[ "$sock_mode" == "666" ]]; then
        pass "isolate1 socket default mode 0666"
    else
        fail "isolate1 socket mode expected 666, got $sock_mode"
    fi
    threads="$(awk '/^Threads:/ {print $2}' "/proc/$DAEMON_PID/status")"
    if [[ "$threads" == "1" ]]; then
        pass "isolate1 parent is single-threaded (Threads=1)"
    else
        fail "isolate1 parent Threads expected 1, got $threads"
    fi
    baseline_fds="$(count_fds "$DAEMON_PID")"
    t1="$(cpu_ticks "$DAEMON_PID")"
    sleep 0.3
    t2="$(cpu_ticks "$DAEMON_PID")"
    if [[ "$t1" == "$t2" ]]; then
        pass "isolate1 parent idle poll uses 0 CPU ticks"
    else
        fail "isolate1 parent idle CPU ticks changed: $t1 -> $t2"
    fi

    # AVC 10 frames, gop 4, fd-attached memfd NV12 input.
    out="$TMP/iso1_avc.out"
    err="$TMP/iso1_avc.err"
    run_client "$out" "$err" --socket "$sock" --codec avc \
        --width 320 --height 240 --frames 10 --gop-size 4 \
        --fps-num 30 --fps-den 1 --bitrate 2000000 --rc-mode vbr --qp 26 \
        --out "$TMP/iso1_avc.h264"
    check_field "$out" frames 10 "iso1 avc frames"
    check_field "$out" frame_acks 10 "iso1 avc frame_acks"
    check_field "$out" frames_with_output 10 "iso1 avc frames_with_output"
    check_field "$out" bitstreams 10 "iso1 avc bitstreams"
    check_field "$out" keyframes 3 "iso1 avc keyframes (gop=4)"
    check_field "$out" config_flags 3 "iso1 avc config_flags"
    check_field "$out" self_contained_keyframes 3 "iso1 avc self-contained IDRs"
    check_field "$out" missing_ps_keyframes 0 "iso1 avc missing_ps_keyframes"
    check_field "$out" bad_messages 0 "iso1 avc bad_messages"
    check_field "$out" unexpected_pts 0 "iso1 avc unexpected_pts"
    check_field "$out" input_mode fd "iso1 avc input_mode"
    check_field "$out" open_stride 320 "iso1 avc open_stride (aligned 64)"
    check_field "$out" open_slice_height 240 "iso1 avc open_slice_height"
    check_field "$out" eos 1 "iso1 avc eos"
    check_field "$out" flush_ok 1 "iso1 avc flush_ok"
    check_field "$out" close_ok 1 "iso1 avc close_ok"
    check_field "$out" fd_leaks 0 "iso1 avc fd_leaks"
    check_field "$out" ok 1 "iso1 avc ok"
    if validate_avc_file "$TMP/iso1_avc.h264" 2>"$TMP/avc_val.err"; then
        pass "iso1 avc output Annex-B NALU validation (3x SPS/PPS/IDR + 7x P)"
    else
        fail "iso1 avc output Annex-B validation: $(cat "$TMP/avc_val.err")"
    fi
    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "isolate1 parent fd exact baseline after AVC client"
    else
        fail "isolate1 parent fd changed after AVC client"
    fi
    if wait_children_empty "$DAEMON_PID"; then
        pass "isolate1 no worker children remain after AVC client"
    else
        fail "isolate1 worker children remained after AVC client"
    fi

    # HEVC 8 frames, FORCE_IDR every 3 frames overriding huge gop, inline path.
    out="$TMP/iso1_hevc.out"
    err="$TMP/iso1_hevc.err"
    run_client "$out" "$err" --socket "$sock" --codec hevc \
        --width 384 --height 256 --frames 8 --gop-size 100 \
        --force-idr-every 3 --inline 1 --rc-mode cqp --qp 30 \
        --out "$TMP/iso1_hevc.hevc"
    check_field "$out" frames 8 "iso1 hevc frames"
    check_field "$out" frame_acks 8 "iso1 hevc frame_acks"
    check_field "$out" frames_with_output 8 "iso1 hevc frames_with_output"
    check_field "$out" bitstreams 8 "iso1 hevc bitstreams"
    check_field "$out" keyframes 3 "iso1 hevc FORCE_IDR keyframes"
    check_field "$out" config_flags 3 "iso1 hevc config_flags"
    check_field "$out" self_contained_keyframes 3 "iso1 hevc self-contained IRAPs"
    check_field "$out" missing_ps_keyframes 0 "iso1 hevc missing_ps_keyframes"
    check_field "$out" bad_messages 0 "iso1 hevc bad_messages"
    check_field "$out" input_mode inline "iso1 hevc input_mode"
    check_field "$out" open_stride 384 "iso1 hevc open_stride (aligned 64)"
    check_field "$out" open_slice_height 256 "iso1 hevc open_slice_height"
    check_field "$out" eos 1 "iso1 hevc eos"
    check_field "$out" flush_ok 1 "iso1 hevc flush_ok"
    check_field "$out" close_ok 1 "iso1 hevc close_ok"
    check_field "$out" fd_leaks 0 "iso1 hevc fd_leaks"
    check_field "$out" ok 1 "iso1 hevc ok"
    if validate_hevc_file "$TMP/iso1_hevc.hevc" 2>"$TMP/hevc_val.err"; then
        pass "iso1 hevc output Annex-B NALU validation (3x VPS/SPS/PPS/IDR + 5x P)"
    else
        fail "iso1 hevc output Annex-B validation: $(cat "$TMP/hevc_val.err")"
    fi

    # Raw packed NV12 file input mode (3 frames of 320x240).
    python3 - "$input_nv12" <<'PY'
import sys
out = bytearray()
for f in range(2):
    for i in range(320 * 240 + 320 * 120):
        out.append((i * 5 + f * 29 + 0x20) & 0xff)
open(sys.argv[1], 'wb').write(out)
PY
    out="$TMP/iso1_input.out"
    err="$TMP/iso1_input.err"
    in_rc=0
    "$CLIENT" --socket "$sock" --codec avc --width 320 --height 240 \
        --frames 3 --gop-size 2 --in-nv12 "$input_nv12" \
        --out "$out_nv12" >"$out" 2>"$err" || in_rc=$?
    if [[ "$in_rc" -eq 0 ]]; then
        pass "client exit 0: raw NV12 file input"
    else
        fail "client exit $in_rc: raw NV12 file input"
        cat "$err" >&2 || true
    fi
    check_field "$out" frames 3 "iso1 in-nv12 frames"
    check_field "$out" frames_with_output 3 "iso1 in-nv12 frames_with_output"
    check_field "$out" keyframes 2 "iso1 in-nv12 keyframes (gop=2)"
    check_field "$out" missing_ps_keyframes 0 "iso1 in-nv12 missing_ps_keyframes"
    check_field "$out" fd_leaks 0 "iso1 in-nv12 fd_leaks"
    check_field "$out" ok 1 "iso1 in-nv12 ok"

    # CBR RC mode smoke with 3 frames and fd path.
    out="$TMP/iso1_cbr.out"
    err="$TMP/iso1_cbr.err"
    run_client "$out" "$err" --socket "$sock" --codec avc \
        --width 160 --height 160 --frames 3 --gop-size 30 \
        --bitrate 1000000 --rc-mode cbr
    check_field "$out" frames 3 "iso1 cbr frames"
    check_field "$out" fd_leaks 0 "iso1 cbr fd_leaks"
    check_field "$out" ok 1 "iso1 cbr ok"
    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "isolate1 parent fd exact baseline after client runs"
    else
        fail "isolate1 parent fd changed after client runs"
    fi
    if wait_children_empty "$DAEMON_PID"; then
        pass "isolate1 no worker children remain after client runs"
    else
        fail "isolate1 worker children remained after client runs"
    fi

    # Raw protocol suite (flows + malformed/edge cases + fd baseline checks).
    raw_out="$TMP/iso1_raw.out"
    raw_rc=0
    python3 "$PY_HELPER" raw-suite --socket "$sock" \
        --daemon-pid "$DAEMON_PID" --baseline-fds "$baseline_fds" \
        >"$raw_out" 2>&1 || raw_rc=$?
    tail -n 8 "$raw_out" || true
    raw_passed="$(field "$raw_out" raw_checks_passed)"
    raw_failed="$(field "$raw_out" raw_checks_failed)"
    if [[ "$raw_rc" -eq 0 && "${raw_failed:-1}" -eq 0 ]]; then
        pass "raw protocol suite (pass=$raw_passed fail=$raw_failed)"
        PASS=$((PASS + ${raw_passed:-0}))
    else
        fail "raw protocol suite rc=$raw_rc pass=${raw_passed:-?} fail=${raw_failed:-?}"
        grep '^FAIL' "$raw_out" >&2 || true
        FAIL=$((FAIL + 1 + ${raw_failed:-0}))
    fi
    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "isolate1 parent fd exact baseline after raw suite"
    else
        fail "isolate1 parent fd changed after raw suite"
    fi
    if wait_children_empty "$DAEMON_PID"; then
        pass "isolate1 no worker children remain after raw suite"
    else
        fail "isolate1 worker children remained after raw suite"
    fi

    # Max-sessions BUSY rejection + release recovery (max-sessions=4).
    busy_out="$TMP/iso1_busy.out"
    busy_rc=0
    python3 "$PY_HELPER" busy-suite --socket "$sock" --max-sessions 4 \
        >"$busy_out" 2>&1 || busy_rc=$?
    busy_passed="$(field "$busy_out" busy_checks_passed)"
    busy_failed="$(field "$busy_out" busy_checks_failed)"
    if [[ "$busy_rc" -eq 0 && "${busy_failed:-1}" -eq 0 ]]; then
        pass "max-sessions BUSY rejection + recovery (pass=$busy_passed)"
        PASS=$((PASS + ${busy_passed:-0}))
    else
        fail "busy suite rc=$busy_rc pass=${busy_passed:-?} fail=${busy_failed:-?}"
        cat "$busy_out" >&2 || true
        FAIL=$((FAIL + 1 + ${busy_failed:-0}))
    fi
    if ! wait_children_empty "$DAEMON_PID"; then
        fail "isolate1 worker children remained after busy suite"
    fi

    # SO_PEERCRED rejection in isolate mode (separate daemon excluding our uid).
    "$DAEMON" --socket "$reject_sock" --max-sessions 2 --isolate 1 \
        --mock-backend --allow-uid 2000 --pidfile "$TMP/reject_iso1.pid" \
        --verbose >"$reject_log" 2>&1 &
    REJECT_PID=$!
    if wait_for_socket "$reject_sock" "$REJECT_PID"; then
        pass "isolate1 unauthorized-test daemon ready"
    else
        fail "isolate1 unauthorized-test daemon failed to start"
        cat "$reject_log" >&2 || true
        exit 1
    fi
    reject_rc=0
    python3 "$PY_HELPER" expect-reject --socket "$reject_sock" \
        --expected-code 2 >"$reject_out" 2>&1 || reject_rc=$?
    cat "$reject_out"
    if [[ "$reject_rc" -eq 0 ]]; then
        pass "isolate1 SO_PEERCRED rejected unauthorized uid"
    else
        fail "isolate1 SO_PEERCRED rejection test failed rc=$reject_rc"
    fi
    check_field "$reject_out" reject_error_ok 1 "iso1 unauthorized error payload"
    check_field "$reject_out" reject_code 2 "iso1 unauthorized error code"
    check_field "$reject_out" reject_closed_ok 1 "iso1 unauthorized connection closed"
    if kill -0 "$REJECT_PID" 2>/dev/null; then
        pass "iso1 daemon survives unauthorized client"
    else
        fail "iso1 daemon died after unauthorized client"
    fi
    if ! grep -Fq "spawned worker" "$reject_log"; then
        pass "iso1 unauthorized client did not spawn a worker"
    else
        fail "iso1 unauthorized client spawned a worker"
    fi
    if kill -TERM "$REJECT_PID" 2>/dev/null && wait "$REJECT_PID"; then
        pass "iso1 reject-test daemon SIGTERM clean exit"
    else
        fail "iso1 reject-test daemon did not exit cleanly on SIGTERM"
    fi
    REJECT_PID=""

    # Active worker + parent SIGTERM: parent must kill/reap worker and clean up.
    python3 "$PY_HELPER" hold-session --socket "$sock" \
        --ready-file "$holder_ready" --timeout 5 \
        >"$holder_out" 2>"$holder_err" &
    HOLDER_PID=$!
    if wait_for_file "$holder_ready" "$HOLDER_PID"; then
        pass "isolate1 active holder session ready"
    else
        fail "isolate1 active holder session failed"
        cat "$holder_err" >&2 || true
    fi
    children="$(children_of "$DAEMON_PID")"
    if [[ -n "${children// /}" ]]; then
        child_pid="${children%% *}"
        pass "isolate1 active worker child present (pid=$child_pid)"
    else
        child_pid=""
        fail "isolate1 no active worker child found"
    fi
    parent_fds="$(count_fds "$DAEMON_PID")"
    if [[ "$parent_fds" == "$baseline_fds" ]]; then
        pass "isolate1 parent fd count exact baseline with active worker"
    else
        fail "isolate1 parent fd count changed with active worker: $parent_fds vs $baseline_fds"
    fi
    if [[ -n "$child_pid" ]]; then
        worker_fds="$(count_fds "$child_pid")"
        if [[ "$worker_fds" == "4" ]]; then
            pass "isolate1 worker inherits only stdio+cfd (4 fds)"
        else
            fail "isolate1 worker fd count expected 4 (stdio+cfd), got $worker_fds"
        fi
    fi

    parent_rc=0
    kill -TERM "$DAEMON_PID" 2>/dev/null || true
    wait "$DAEMON_PID" || parent_rc=$?
    DAEMON_PID=""
    if [[ "$parent_rc" -eq 0 ]]; then
        pass "isolate1 parent SIGTERM clean exit 0 with active worker"
    else
        fail "isolate1 parent SIGTERM exit $parent_rc"
    fi
    if [[ ! -e "$pidfile" && ! -e "$sock" ]]; then
        pass "isolate1 parent removed pidfile and listening socket"
    else
        fail "isolate1 parent left pidfile or socket behind"
    fi
    if [[ -n "$children" ]]; then
        read -r -a child_pids <<<"$children"
        all_gone=1
        for child in "${child_pids[@]}"; do
            if kill -0 "$child" 2>/dev/null; then
                all_gone=0
            fi
        done
        if [[ "$all_gone" -eq 1 ]]; then
            pass "isolate1 parent reaped/killed active worker child"
        else
            fail "isolate1 active worker child still alive after parent exit"
        fi
    else
        fail "isolate1 could not verify active worker cleanup (no child pid)"
    fi
    holder_rc=0
    wait "$HOLDER_PID" || holder_rc=$?
    HOLDER_PID=""
    if [[ "$holder_rc" -eq 0 ]]; then
        pass "isolate1 holder client exited after parent shutdown"
    else
        fail "isolate1 holder client exit $holder_rc"
    fi
}

# ---------------------------------------------------------------------------
# Suite B: --isolate 0 + U2604_VENC_SOCK env override
# ---------------------------------------------------------------------------
run_isolate0_env_suite() {
    local sock="$TMP/venc_iso0.sock"
    local pidfile="$TMP/vencd_iso0.pid"
    local log="$TMP/daemon_iso0.log"
    local baseline_fds="" out="" err="" rc=0

    U2604_VENC_SOCK="$sock" "$DAEMON" --max-sessions 4 --isolate 0 \
        --allow-uid "0,1000,$(id -u)" --pidfile "$pidfile" --verbose \
        >"$log" 2>&1 &
    DAEMON_PID=$!
    if wait_for_socket "$sock" "$DAEMON_PID"; then
        pass "isolate0 daemon listening via U2604_VENC_SOCK env"
    else
        fail "isolate0 daemon failed to start with U2604_VENC_SOCK"
        cat "$log" >&2 || true
        exit 1
    fi
    baseline_fds="$(count_fds "$DAEMON_PID")"
    out="$TMP/iso0.out"
    err="$TMP/iso0.err"
    rc=0
    U2604_VENC_SOCK="$sock" "$CLIENT" --codec avc --width 320 --height 240 \
        --frames 3 --gop-size 2 >"$out" 2>"$err" || rc=$?
    if [[ "$rc" -eq 0 ]]; then
        pass "isolate0 client exit 0 via U2604_VENC_SOCK env"
    else
        fail "isolate0 client exit $rc via U2604_VENC_SOCK env"
        cat "$err" >&2 || true
    fi
    check_field "$out" frames 3 "iso0 frames"
    check_field "$out" keyframes 2 "iso0 keyframes"
    check_field "$out" missing_ps_keyframes 0 "iso0 missing_ps_keyframes"
    check_field "$out" fd_leaks 0 "iso0 fd_leaks"
    check_field "$out" ok 1 "iso0 ok"
    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "isolate0 daemon fd count returned to baseline"
    else
        fail "isolate0 daemon fd count changed (baseline=$baseline_fds)"
    fi
    if kill -TERM "$DAEMON_PID" 2>/dev/null && wait "$DAEMON_PID"; then
        pass "isolate0 daemon SIGTERM clean exit"
    else
        fail "isolate0 daemon did not exit cleanly on SIGTERM"
    fi
    DAEMON_PID=""
    if [[ ! -e "$pidfile" && ! -e "$sock" ]]; then
        pass "isolate0 daemon removed pidfile and socket"
    else
        fail "isolate0 daemon left pidfile or socket behind"
    fi
}

# ---------------------------------------------------------------------------
# Suite C: --sock alias smoke
# ---------------------------------------------------------------------------
run_sock_alias_suite() {
    local sock="$TMP/venc_alias.sock"
    local log="$TMP/daemon_alias.log"
    local out="$TMP/alias.out"
    local err="$TMP/alias.err"
    local rc=0

    "$DAEMON" --sock "$sock" --isolate 1 --mock-backend \
        --allow-uid "$(id -u)" --verbose >"$log" 2>&1 &
    DAEMON_PID=$!
    if wait_for_socket "$sock" "$DAEMON_PID"; then
        pass "--sock alias daemon listening socket ready"
    else
        fail "--sock alias daemon failed to start"
        cat "$log" >&2 || true
        exit 1
    fi
    "$CLIENT" --sock "$sock" --codec hevc --width 320 --height 240 \
        --frames 2 --inline 1 >"$out" 2>"$err" || rc=$?
    if [[ "$rc" -eq 0 ]]; then
        pass "--sock alias client exit 0"
    else
        fail "--sock alias client exit $rc"
        cat "$err" >&2 || true
    fi
    check_field "$out" frames 2 "alias frames"
    check_field "$out" missing_ps_keyframes 0 "alias missing_ps_keyframes"
    check_field "$out" fd_leaks 0 "alias fd_leaks"
    check_field "$out" ok 1 "alias ok"
    if kill -TERM "$DAEMON_PID" 2>/dev/null && wait "$DAEMON_PID"; then
        pass "--sock alias daemon SIGTERM clean exit"
    else
        fail "--sock alias daemon did not exit cleanly on SIGTERM"
    fi
    DAEMON_PID=""
}

run_isolate1_suite
run_isolate0_env_suite
run_sock_alias_suite

# ---------------------------------------------------------------------------
# Source and binary host-home-path string scan
# ---------------------------------------------------------------------------
BAD_STRINGS=0
if grep -R -n -E '/home/[h]u' \
    "$SCRIPT_DIR/u2604_venc_proto.h" \
    "$SCRIPT_DIR/u2604-vencd.cpp" \
    "$SCRIPT_DIR/u2604-venc-client.cpp" \
    "$SCRIPT_DIR/build.sh" \
    "$SCRIPT_DIR/test-venc-bridge.sh" \
    "$SCRIPT_DIR/test_venc_raw.py" >/dev/null 2>&1; then
    BAD_STRINGS=1
fi
for bin in "$DAEMON" "$CLIENT" \
    "$BUILD_DIR/u2604-vencd-aarch64" \
    "$BUILD_DIR/u2604-venc-client-linux-aarch64"; do
    if [[ -f "$bin" ]]; then
        if strings -a "$bin" | grep -E '/home/[h]u' >/dev/null 2>&1; then
            BAD_STRINGS=1
        fi
    fi
done
if [[ "$BAD_STRINGS" -eq 0 ]]; then
    pass "zero host-specific home path strings in sources and binaries"
else
    fail "found host-specific home path string in sources or binaries"
fi

printf 'PHASE VENC TEST SUMMARY: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [[ "$FAIL" -ne 0 ]]; then
    exit 1
fi
