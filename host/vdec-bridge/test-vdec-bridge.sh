#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# End-to-end host integration tests for the T74 Phase 1 zero-copy DMA-BUF
# video decode bridge. Binaries are read from BUILD_DIR (default: ./build)
# built by build.sh.
# Runs two explicit daemon modes:
#   --isolate 0 : existing full in-process suite (client + raw protocol +
#                 SO_PEERCRED reject + idle CPU + clean shutdown)
#   --isolate 1 : worker-process isolation suite (1080p AVC 120f + 4K HEVC 60f
#                 + raw protocol backpressure/flush/abrupt-disconnect/
#                 max_sessions-busy + SO_PEERCRED reject + exact parent fd
#                 baseline + clean SIGTERM shutdown with active worker child)

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
if [[ ! -d "$BUILD_DIR" ]]; then
    echo "error: missing build directory (run build.sh first): $BUILD_DIR" >&2
    exit 1
fi
BUILD_DIR="$(cd -- "$BUILD_DIR" && pwd)"

DAEMON="$BUILD_DIR/u2604-vdecd-host-mock"
CLIENT="$BUILD_DIR/u2604-vdec-client-host"
PY_HELPER="$SCRIPT_DIR/test_vdec_raw.py"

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
    echo "error: python3 is required for synthetic bitstream generation" >&2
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
    if [[ -n "$DAEMON_PID" ]] && kill -0 "$DAEMON_PID" 2>/dev/null; then
        kill -TERM "$DAEMON_PID" 2>/dev/null || true
        wait "$DAEMON_PID" 2>/dev/null || true
    fi
    if [[ -n "$REJECT_PID" ]] && kill -0 "$REJECT_PID" 2>/dev/null; then
        kill -TERM "$REJECT_PID" 2>/dev/null || true
        wait "$REJECT_PID" 2>/dev/null || true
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
    for _ in $(seq 1 100); do
        if [[ -S "$path" ]]; then
            return 0
        fi
        if ! kill -0 "$pid" 2>/dev/null; then
            return 1
        fi
        sleep 0.05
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
    for _ in $(seq 1 150); do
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

# ---------------------------------------------------------------------------
# Synthetic inputs
# ---------------------------------------------------------------------------
python3 "$PY_HELPER" gen-annexb --codec avc --frames 240 --width 1920 \
    --height 1080 --out "$TMP/avc240.annexb"
python3 "$PY_HELPER" gen-annexb --codec hevc --frames 120 --width 3840 \
    --height 2160 --out "$TMP/hevc120.annexb"
python3 "$PY_HELPER" gen-annexb --codec avc --frames 3 --width 128 \
    --height 72 --out "$TMP/avc3_small.annexb"
python3 "$PY_HELPER" gen-annexb --codec avc --frames 2 --width 128 \
    --height 72 --big-frame-bytes 262144 --out "$TMP/avc_big.annexb"
python3 "$PY_HELPER" gen-ivf --codec av1 --frames 5 --width 128 --height 72 \
    --out "$TMP/av1_5.ivf"
python3 "$PY_HELPER" gen-ivf --codec vp9 --frames 5 --width 128 --height 72 \
    --out "$TMP/vp9_5.ivf"
python3 "$PY_HELPER" gen-annexb --codec avc --frames 120 --width 1920 \
    --height 1080 --out "$TMP/avc120.annexb"
python3 "$PY_HELPER" gen-annexb --codec hevc --frames 60 --width 3840 \
    --height 2160 --out "$TMP/hevc60.annexb"
pass "synthetic AVC/HEVC Annex-B and AV1/VP9 IVF inputs generated"

# ---------------------------------------------------------------------------
# Suite A: --isolate 0 (existing full in-process suite)
# ---------------------------------------------------------------------------
run_isolate0_suite() {
    local sock="$TMP/vdec_iso0.sock"
    local pidfile="$TMP/vdecd_iso0.pid"
    local log="$TMP/daemon_iso0.log"
    local baseline_fds="" t1="" t2="" pid_content="" sock_mode=""
    local out="" err="" raw_out="" raw_rc=0 raw_passed="" raw_failed=""
    local nv12_size="" stdout_nv12_size=""
    local out_nv12="" out_stdout_nv12="" err_stdout_summary=""
    local out_small="" err_small=""
    local reject_sock="$TMP/vdec_reject_iso0.sock"
    local reject_log="$TMP/reject_iso0.log"
    local reject_out="$TMP/reject_iso0.out"
    local reject_rc=0

    "$DAEMON" --socket "$sock" --max-sessions 4 --isolate 0 \
        --allow-uid "0,1000,2000,$(id -u)" --pidfile "$pidfile" --verbose \
        >"$log" 2>&1 &
    DAEMON_PID=$!
    if wait_for_socket "$sock" "$DAEMON_PID"; then
        pass "isolate0 daemon listening socket ready"
    else
        fail "isolate0 daemon failed to create listening socket"
        cat "$log" >&2 || true
        exit 1
    fi
    pid_content="$(tr -d '\n' < "$pidfile")"
    if [[ "$pid_content" == "$DAEMON_PID" ]]; then
        pass "isolate0 pidfile contains daemon pid"
    else
        fail "isolate0 pidfile mismatch (got '$pid_content', expected '$DAEMON_PID')"
    fi
    sock_mode="$(stat -c '%a' "$sock")"
    if [[ "$sock_mode" == "666" ]]; then
        pass "isolate0 socket default mode 0666"
    else
        fail "isolate0 socket mode expected 666, got $sock_mode"
    fi
    baseline_fds="$(count_fds "$DAEMON_PID")"
    t1="$(cpu_ticks "$DAEMON_PID")"
    sleep 0.3
    t2="$(cpu_ticks "$DAEMON_PID")"
    if [[ "$t1" == "$t2" ]]; then
        pass "isolate0 daemon idle poll uses 0 CPU ticks (utime+stime=$t2)"
    else
        fail "isolate0 daemon idle CPU ticks changed: $t1 -> $t2"
    fi

    out="$TMP/iso0_avc240.out"
    err="$TMP/iso0_avc240.err"
    run_client "$out" "$err" --socket "$sock" \
        --in-annexb "$TMP/avc240.annexb" --codec avc \
        --width 1920 --height 1080 --mmap-verify 1 \
        --hold-frames 6 --hold-delay-ms 5
    check_field "$out" frames 240 "iso0 avc240 frames"
    check_field "$out" frames_released 240 "iso0 avc240 frames_released"
    check_field "$out" mmap_ok 240 "iso0 avc240 mmap_ok"
    check_field "$out" nonzero_frames 240 "iso0 avc240 nonzero_frames"
    check_field "$out" max_pending 6 "iso0 avc240 backpressure max_pending"
    check_field "$out" backpressure_violations 0 "iso0 avc240 backpressure violations"
    check_field "$out" backpressure_ok 1 "iso0 avc240 backpressure_ok"
    check_field "$out" dmabuf_size 3110400 "iso0 avc240 dmabuf_size"
    check_field "$out" stride 1920 "iso0 avc240 stride"
    check_field "$out" slice_height 1080 "iso0 avc240 slice_height"
    check_field "$out" fd_leaks 0 "iso0 avc240 fd_leaks"
    check_field "$out" eos 1 "iso0 avc240 eos"
    check_field "$out" ok 1 "iso0 avc240 ok"

    out="$TMP/iso0_hevc120.out"
    err="$TMP/iso0_hevc120.err"
    run_client "$out" "$err" --socket "$sock" \
        --in-annexb "$TMP/hevc120.annexb" --codec hevc \
        --width 3840 --height 2160 --mmap-verify 1
    check_field "$out" frames 120 "iso0 hevc120 frames"
    check_field "$out" mmap_ok 120 "iso0 hevc120 mmap_ok"
    check_field "$out" nonzero_frames 120 "iso0 hevc120 nonzero_frames"
    check_field "$out" dmabuf_size 12441600 "iso0 hevc120 dmabuf_size"
    check_field "$out" stride 3840 "iso0 hevc120 stride"
    check_field "$out" slice_height 2160 "iso0 hevc120 slice_height"
    check_field "$out" fd_leaks 0 "iso0 hevc120 fd_leaks"
    check_field "$out" ok 1 "iso0 hevc120 ok"

    out="$TMP/iso0_big.out"
    err="$TMP/iso0_big.err"
    run_client "$out" "$err" --socket "$sock" \
        --in-annexb "$TMP/avc_big.annexb" --codec avc \
        --width 128 --height 72 --mmap-verify 1
    check_field "$out" frames 2 "iso0 large-packet frames"
    check_field "$out" nonzero_frames 2 "iso0 large-packet nonzero_frames"
    check_field "$out" fd_leaks 0 "iso0 large-packet fd_leaks"
    check_field "$out" ok 1 "iso0 large-packet ok"

    out_nv12="$TMP/iso0_out.nv12"
    out_small="$TMP/iso0_small.out"
    err_small="$TMP/iso0_small.err"
    run_client "$out_small" "$err_small" --socket "$sock" \
        --in-annexb "$TMP/avc3_small.annexb" --codec avc \
        --width 128 --height 72 --mmap-verify 1 --out-nv12 "$out_nv12"
    check_field "$out_small" frames 3 "iso0 out-nv12 frames"
    check_field "$out_small" mmap_ok 3 "iso0 out-nv12 mmap_ok"
    check_field "$out_small" nonzero_frames 3 "iso0 out-nv12 nonzero_frames"
    check_field "$out_small" fd_leaks 0 "iso0 out-nv12 fd_leaks"
    check_field "$out_small" ok 1 "iso0 out-nv12 ok"
    nv12_size="$(stat -c '%s' "$out_nv12")"
    if [[ "$nv12_size" == "41472" ]]; then
        pass "iso0 out-nv12 file size 41472 bytes (3 x 128x72 NV12)"
    else
        fail "iso0 out-nv12 file size expected 41472, got $nv12_size"
    fi
    if python3 -c 'import sys; d=open(sys.argv[1],"rb").read(); raise SystemExit(0 if len(d)==int(sys.argv[2]) and any(d) else 1)' \
        "$out_nv12" 41472; then
        pass "iso0 out-nv12 file contains non-zero luma bytes"
    else
        fail "iso0 out-nv12 file is empty or wrong size"
    fi

    out_stdout_nv12="$TMP/iso0_stdout.nv12"
    err_stdout_summary="$TMP/iso0_stdout_summary.txt"
    local stdout_rc=0
    "$CLIENT" --socket "$sock" --in-annexb "$TMP/avc3_small.annexb" \
        --codec avc --width 128 --height 72 --mmap-verify 1 \
        --frames-limit 1 --out-nv12 - >"$out_stdout_nv12" \
        2>"$err_stdout_summary" || stdout_rc=$?
    if [[ "$stdout_rc" -eq 0 ]]; then
        pass "iso0 client exit 0: out-nv12 stdout mode"
    else
        fail "iso0 client exit $stdout_rc: out-nv12 stdout mode"
        cat "$err_stdout_summary" >&2 || true
    fi
    stdout_nv12_size="$(stat -c '%s' "$out_stdout_nv12")"
    if [[ "$stdout_nv12_size" == "13824" ]]; then
        pass "iso0 out-nv12 stdout size 13824 bytes (1 x 128x72 NV12)"
    else
        fail "iso0 out-nv12 stdout size expected 13824, got $stdout_nv12_size"
    fi
    check_field "$err_stdout_summary" frames 1 "iso0 out-nv12 stdout frames"
    check_field "$err_stdout_summary" ok 1 "iso0 out-nv12 stdout ok"

    out="$TMP/iso0_av1.out"
    err="$TMP/iso0_av1.err"
    run_client "$out" "$err" --socket "$sock" \
        --in-annexb "$TMP/av1_5.ivf" --codec av1 \
        --width 128 --height 72 --mmap-verify 1
    check_field "$out" frames 5 "iso0 av1 frames"
    check_field "$out" nonzero_frames 5 "iso0 av1 nonzero_frames"
    check_field "$out" fd_leaks 0 "iso0 av1 fd_leaks"
    check_field "$out" ok 1 "iso0 av1 ok"

    out="$TMP/iso0_vp9.out"
    err="$TMP/iso0_vp9.err"
    run_client "$out" "$err" --socket "$sock" \
        --in-annexb "$TMP/vp9_5.ivf" --codec vp9 \
        --width 128 --height 72 --mmap-verify 1
    check_field "$out" frames 5 "iso0 vp9 frames"
    check_field "$out" nonzero_frames 5 "iso0 vp9 nonzero_frames"
    check_field "$out" fd_leaks 0 "iso0 vp9 fd_leaks"
    check_field "$out" ok 1 "iso0 vp9 ok"

    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "iso0 daemon fd count returned to baseline after client tests"
    else
        fail "iso0 daemon fd count did not return to baseline after client tests"
    fi

    raw_out="$TMP/iso0_raw.out"
    raw_rc=0
    python3 "$PY_HELPER" raw-suite --socket "$sock" \
        --daemon-pid "$DAEMON_PID" --baseline-fds "$baseline_fds" \
        >"$raw_out" 2>&1 || raw_rc=$?
    cat "$raw_out"
    raw_passed="$(field "$raw_out" raw_checks_passed)"
    raw_failed="$(field "$raw_out" raw_checks_failed)"
    if [[ "$raw_rc" -eq 0 && "${raw_failed:-1}" -eq 0 ]]; then
        PASS=$((PASS + ${raw_passed:-0}))
    else
        FAIL=$((FAIL + 1 + ${raw_failed:-0}))
    fi

    "$DAEMON" --socket "$reject_sock" --max-sessions 2 --isolate 0 \
        --allow-uid 2000 --pidfile "$TMP/reject_iso0.pid" --verbose \
        >"$reject_log" 2>&1 &
    REJECT_PID=$!
    if wait_for_socket "$reject_sock" "$REJECT_PID"; then
        pass "iso0 unauthorized-test daemon ready"
    else
        fail "iso0 unauthorized-test daemon failed to start"
        cat "$reject_log" >&2 || true
        exit 1
    fi
    reject_rc=0
    python3 "$PY_HELPER" expect-reject --socket "$reject_sock" \
        --expected-code 2 >"$reject_out" 2>&1 || reject_rc=$?
    cat "$reject_out"
    if [[ "$reject_rc" -eq 0 ]]; then
        pass "iso0 SO_PEERCRED rejected unauthorized uid"
    else
        fail "iso0 SO_PEERCRED rejection test failed rc=$reject_rc"
    fi
    check_field "$reject_out" reject_error_ok 1 "iso0 unauthorized error payload"
    check_field "$reject_out" reject_code 2 "iso0 unauthorized error code"
    check_field "$reject_out" reject_closed_ok 1 "iso0 unauthorized connection closed"
    if kill -0 "$REJECT_PID" 2>/dev/null; then
        pass "iso0 daemon survives unauthorized client"
    else
        fail "iso0 daemon died after unauthorized client"
    fi
    if kill -TERM "$REJECT_PID" 2>/dev/null && wait "$REJECT_PID"; then
        pass "iso0 reject-test daemon SIGTERM clean exit"
    else
        fail "iso0 reject-test daemon did not exit cleanly on SIGTERM"
    fi
    REJECT_PID=""

    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "iso0 daemon fd count returned to baseline after raw suite"
    else
        fail "iso0 daemon fd count leaked after raw suite"
    fi
    if kill -TERM "$DAEMON_PID" 2>/dev/null && wait "$DAEMON_PID"; then
        pass "iso0 main daemon SIGTERM clean exit"
    else
        fail "iso0 main daemon did not exit cleanly on SIGTERM"
    fi
    DAEMON_PID=""
    if [[ ! -e "$pidfile" && ! -e "$sock" ]]; then
        pass "iso0 daemon removed pidfile and listening socket"
    else
        fail "iso0 daemon left pidfile or socket behind"
    fi
}

# ---------------------------------------------------------------------------
# Suite B: --isolate 1 (worker-process isolation on host mock)
# ---------------------------------------------------------------------------
run_isolate1_suite() {
    local sock="$TMP/vdec_iso1.sock"
    local pidfile="$TMP/vdecd_iso1.pid"
    local log="$TMP/daemon_iso1.log"
    local baseline_fds="" threads="" pid_content="" sock_mode=""
    local out="" err="" raw_out="" raw_rc=0 raw_passed="" raw_failed=""
    local reject_sock="$TMP/vdec_reject_iso1.sock"
    local reject_log="$TMP/reject_iso1.log"
    local reject_out="$TMP/reject_iso1.out"
    local reject_rc=0
    local holder_ready="$TMP/iso1_holder_ready"
    local holder_out="$TMP/iso1_holder.out"
    local holder_err="$TMP/iso1_holder.err"
    local children="" child_pid="" parent_fds="" worker_fds=""
    local parent_rc=0 holder_rc=0 all_gone=1
    local -a child_pids=()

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
    pid_content="$(tr -d '\n' < "$pidfile")"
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

    out="$TMP/iso1_avc120.out"
    err="$TMP/iso1_avc120.err"
    run_client "$out" "$err" --socket "$sock" \
        --in-annexb "$TMP/avc120.annexb" --codec avc \
        --width 1920 --height 1080 --mmap-verify 1 \
        --hold-frames 6 --hold-delay-ms 5
    check_field "$out" frames 120 "iso1 avc120 frames"
    check_field "$out" frames_released 120 "iso1 avc120 frames_released"
    check_field "$out" mmap_ok 120 "iso1 avc120 mmap_ok"
    check_field "$out" nonzero_frames 120 "iso1 avc120 nonzero_frames"
    check_field "$out" max_pending 6 "iso1 avc120 max_pending"
    check_field "$out" backpressure_violations 0 "iso1 avc120 backpressure violations"
    check_field "$out" backpressure_ok 1 "iso1 avc120 backpressure_ok"
    check_field "$out" dmabuf_size 3110400 "iso1 avc120 dmabuf_size"
    check_field "$out" stride 1920 "iso1 avc120 stride"
    check_field "$out" slice_height 1080 "iso1 avc120 slice_height"
    check_field "$out" fd_leaks 0 "iso1 avc120 fd_leaks"
    check_field "$out" eos 1 "iso1 avc120 eos"
    check_field "$out" ok 1 "iso1 avc120 ok"

    out="$TMP/iso1_hevc60.out"
    err="$TMP/iso1_hevc60.err"
    run_client "$out" "$err" --socket "$sock" \
        --in-annexb "$TMP/hevc60.annexb" --codec hevc \
        --width 3840 --height 2160 --mmap-verify 1
    check_field "$out" frames 60 "iso1 hevc60 frames"
    check_field "$out" mmap_ok 60 "iso1 hevc60 mmap_ok"
    check_field "$out" nonzero_frames 60 "iso1 hevc60 nonzero_frames"
    check_field "$out" dmabuf_size 12441600 "iso1 hevc60 dmabuf_size"
    check_field "$out" stride 3840 "iso1 hevc60 stride"
    check_field "$out" slice_height 2160 "iso1 hevc60 slice_height"
    check_field "$out" fd_leaks 0 "iso1 hevc60 fd_leaks"
    check_field "$out" ok 1 "iso1 hevc60 ok"

    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "isolate1 parent fd count exact baseline after client runs"
    else
        fail "isolate1 parent fd count changed after client runs"
    fi
    if wait_children_empty "$DAEMON_PID"; then
        pass "isolate1 no worker children remain after client runs"
    else
        fail "isolate1 worker children remained after client runs"
    fi
    if grep -Fq "spawned worker" "$log" && grep -Fq "worker start" "$log"; then
        pass "isolate1 verbose flag passed through to worker"
    else
        fail "isolate1 worker verbose log lines missing"
    fi

    raw_out="$TMP/iso1_raw.out"
    raw_rc=0
    python3 "$PY_HELPER" raw-suite --socket "$sock" \
        --daemon-pid "$DAEMON_PID" --baseline-fds "$baseline_fds" \
        >"$raw_out" 2>&1 || raw_rc=$?
    cat "$raw_out"
    raw_passed="$(field "$raw_out" raw_checks_passed)"
    raw_failed="$(field "$raw_out" raw_checks_failed)"
    if [[ "$raw_rc" -eq 0 && "${raw_failed:-1}" -eq 0 ]]; then
        PASS=$((PASS + ${raw_passed:-0}))
    else
        FAIL=$((FAIL + 1 + ${raw_failed:-0}))
    fi
    if wait_fds_equal "$DAEMON_PID" "$baseline_fds"; then
        pass "isolate1 parent fd count exact baseline after raw suite"
    else
        fail "isolate1 parent fd count changed after raw suite"
    fi
    if wait_children_empty "$DAEMON_PID"; then
        pass "isolate1 no worker children remain after raw suite"
    else
        fail "isolate1 worker children remained after raw suite"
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
        pass "isolate1 daemon survives unauthorized client"
    else
        fail "isolate1 daemon died after unauthorized client"
    fi
    if ! grep -Fq "spawned worker" "$reject_log"; then
        pass "isolate1 unauthorized client did not spawn a worker"
    else
        fail "isolate1 unauthorized client spawned a worker"
    fi
    if kill -TERM "$REJECT_PID" 2>/dev/null && wait "$REJECT_PID"; then
        pass "isolate1 reject-test daemon SIGTERM clean exit"
    else
        fail "isolate1 reject-test daemon did not exit cleanly on SIGTERM"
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

run_isolate0_suite
run_isolate1_suite

# ---------------------------------------------------------------------------
# Final summary
# ---------------------------------------------------------------------------
if [[ "$FAIL" -eq 0 ]]; then
    printf 'test-vdec-bridge: PASS (%d checks)\n' "$PASS"
    exit 0
fi
printf 'test-vdec-bridge: FAIL (%d passed, %d failed)\n' "$PASS" "$FAIL" >&2
exit 1
