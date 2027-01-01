#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# End-to-end host integration tests for T74 Phase 2 VA-API driver
# (u2604_drv_video.so) and the optional DRM render-node LD_PRELOAD shim
# (libu2604_dri_render.so).  Runs against the Phase 1 mock daemon with
# --isolate 1 and real system libva.so.2 / libva-drm.so.2.
#
# Environment:
#   BUILD_DIR       build output dir (default: ./build next to this script)
#   VDEC_PROTO_DIR  Phase 1 host/vdec-bridge dir (default: ../../host/vdec-bridge)
#   VDEC_MOCK       override path to u2604-vdecd-host-mock (default:
#                   ${BUILD_DIR}/u2604-vdecd-host-mock; auto-built via
#                   host/vdec-bridge/build.sh when missing)
#   VENC_BRIDGE_DIR T86 host/venc-bridge dir (default: ../../host/venc-bridge)
#   VENC_MOCK       override path to u2604-vencd-host-mock (default:
#                   ${BUILD_DIR}/u2604-vencd-host-mock; auto-built via
#                   host/venc-bridge/build.sh when missing)

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
if [[ -d "$BUILD_DIR" ]]; then
    BUILD_DIR="$(cd -- "$BUILD_DIR" && pwd)"
fi
HOST_DIR="$BUILD_DIR/host"
TEST_BIN="$HOST_DIR/test_vaapi_host"
DRIVER="$HOST_DIR/u2604_drv_video.so"
SHIM="$HOST_DIR/libu2604_dri_render.so"
VDEC_PROTO_DIR="${VDEC_PROTO_DIR:-$SCRIPT_DIR/../../host/vdec-bridge}"
if [[ -d "$VDEC_PROTO_DIR" ]]; then
    VDEC_PROTO_DIR="$(cd -- "$VDEC_PROTO_DIR" && pwd)"
fi
VENC_BRIDGE_DIR="${VENC_BRIDGE_DIR:-$SCRIPT_DIR/../../host/venc-bridge}"
if [[ -d "$VENC_BRIDGE_DIR" ]]; then
    VENC_BRIDGE_DIR="$(cd -- "$VENC_BRIDGE_DIR" && pwd)"
fi

if [[ -n "${VDECD_MOCK:-}" ]]; then
    DAEMON="$VDECD_MOCK"
else
    DAEMON="$BUILD_DIR/u2604-vdecd-host-mock"
    if [[ ! -x "$DAEMON" && -f "$VDEC_PROTO_DIR/build.sh" ]]; then
        echo "[test] u2604-vdecd-host-mock missing; building via $VDEC_PROTO_DIR/build.sh" >&2
        BUILD_DIR="$BUILD_DIR" bash "$VDEC_PROTO_DIR/build.sh" >&2
    fi
fi

if [[ -n "${VENC_MOCK:-}" ]]; then
    VENC_DAEMON="$VENC_MOCK"
else
    VENC_DAEMON="$BUILD_DIR/u2604-vencd-host-mock"
    if [[ ! -x "$VENC_DAEMON" && -f "$VENC_BRIDGE_DIR/build.sh" ]]; then
        echo "[test] u2604-vencd-host-mock missing; building via $VENC_BRIDGE_DIR/build.sh" >&2
        HOST_ONLY=1 BUILD_DIR="$BUILD_DIR" bash "$VENC_BRIDGE_DIR/build.sh" >&2
    fi
fi

for path in "$DAEMON" "$VENC_DAEMON" "$TEST_BIN" "$DRIVER" "$SHIM"; do
    if [[ ! -e "$path" ]]; then
        echo "error: missing required artifact (run build.sh first): $path" >&2
        exit 1
    fi
done
if [[ ! -x "$DAEMON" ]]; then
    echo "error: daemon is not executable: $DAEMON" >&2
    exit 1
fi
if [[ ! -x "$VENC_DAEMON" ]]; then
    echo "error: encode daemon is not executable: $VENC_DAEMON" >&2
    exit 1
fi

TMP="$(mktemp -d)"
DAEMON_PID=""
VENC_DAEMON_PID=""
PASS=0
FAIL=0

cleanup() {
    if [[ -n "$VENC_DAEMON_PID" ]] && kill -0 "$VENC_DAEMON_PID" 2>/dev/null; then
        kill -TERM "$VENC_DAEMON_PID" 2>/dev/null || true
        wait "$VENC_DAEMON_PID" 2>/dev/null || true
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

count_fds() {
    local pid="$1"
    find "/proc/$pid/fd" -mindepth 1 -maxdepth 1 2>/dev/null | wc -l | tr -d ' '
}

children_of() {
    local pid="$1"
    cat "/proc/$pid/task/$pid/children" 2>/dev/null || true
}

wait_daemon_clean() {
    local pid="$1" expected="$2" _ current children
    for _ in $(seq 1 200); do
        if ! kill -0 "$pid" 2>/dev/null; then
            return 1
        fi
        current="$(count_fds "$pid")"
        children="$(children_of "$pid")"
        if [[ "$current" == "$expected" && -z "${children// /}" ]]; then
            return 0
        fi
        sleep 0.02
    done
    return 1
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

SOCKET="$TMP/vdec.sock"
DAEMON_LOG="$TMP/daemon.log"
"$DAEMON" --socket "$SOCKET" --isolate 1 --allow-uid "$(id -u)" \
    >"$DAEMON_LOG" 2>&1 &
DAEMON_PID=$!

if ! wait_for_socket "$SOCKET" "$DAEMON_PID"; then
    echo "error: mock daemon did not create socket $SOCKET" >&2
    cat "$DAEMON_LOG" >&2 || true
    exit 1
fi
BASE_FDS="$(count_fds "$DAEMON_PID")"
pass "mock daemon started (--isolate 1, fd baseline=$BASE_FDS)"

VSOCKET="$TMP/venc.sock"
VDAEMON_LOG="$TMP/venc_daemon.log"
"$VENC_DAEMON" --socket "$VSOCKET" --isolate 1 --mock-backend \
    --max-sessions 8 --allow-uid "0,1000,2000,$(id -u)" \
    --pidfile "$TMP/vencd.pid" --verbose >"$VDAEMON_LOG" 2>&1 &
VENC_DAEMON_PID=$!
if ! wait_for_socket "$VSOCKET" "$VENC_DAEMON_PID"; then
    echo "error: mock encode daemon did not create socket $VSOCKET" >&2
    cat "$VDAEMON_LOG" >&2 || true
    exit 1
fi
VENC_BASE_FDS="$(count_fds "$VENC_DAEMON_PID")"
pass "mock encode daemon started (--isolate 1, fd baseline=$VENC_BASE_FDS)"

# ---------------------------------------------------------------------------
# 1-6: VA-API driver tests through real libva.so.2 + libva-drm.so.2
# ---------------------------------------------------------------------------
TEST_OUT="$TMP/test_vaapi_host.out"
TEST_RC=0
LIBVA_DRIVERS_PATH="$HOST_DIR" \
    LIBVA_DRIVER_NAME=u2604 \
    U2604_VDEC_SOCKET="$SOCKET" \
    U2604_VENC_SOCK="$VSOCKET" \
    "$TEST_BIN" >"$TEST_OUT" 2>&1 || TEST_RC=$?
cat "$TEST_OUT"
if [[ "$TEST_RC" -eq 0 ]]; then
    pass "test_vaapi_host exit 0 (unit + H264/HEVC/VP9/AV1/stress)"
else
    fail "test_vaapi_host exit $TEST_RC"
fi
if grep -q '^SUMMARY: ' "$TEST_OUT"; then
    pass "test_vaapi_host summary: $(grep '^SUMMARY: ' "$TEST_OUT")"
    if grep -q '^PASS: encode: external u2604-vencd mock daemon' "$TEST_OUT"; then
        pass "test_vaapi_host exercised external u2604-vencd mock daemon"
    else
        fail "test_vaapi_host did not exercise external encode daemon"
    fi
else
    fail "test_vaapi_host summary missing"
fi

# ---------------------------------------------------------------------------
# 6b: Real ffmpeg h264_vaapi / hevc_vaapi against mock venc daemon
# ---------------------------------------------------------------------------
FFMPEG_BIN="${FFMPEG:-ffmpeg}"
FF_ENCODERS="$TMP/ffmpeg_encoders.txt"
if command -v "$FFMPEG_BIN" >/dev/null 2>&1 &&
    "$FFMPEG_BIN" -hide_banner -encoders >"$FF_ENCODERS" 2>/dev/null &&
    grep -q 'h264_vaapi' "$FF_ENCODERS"; then
    VAAPI_DEV="/dev/dri/card0"
    if [[ ! -e "$VAAPI_DEV" ]]; then
        VAAPI_DEV="/dev/dri/renderD128"
    fi
    if [[ -e "$VAAPI_DEV" ]]; then
        FF_H264_OUT="$TMP/ffmpeg_h264.h264"
        FF_H264_LOG="$TMP/ffmpeg_h264.log"
        FF_RC=0
        LIBVA_DRIVERS_PATH="$HOST_DIR" LIBVA_DRIVER_NAME=u2604 \
            U2604_VDEC_SOCKET="$SOCKET" U2604_VENC_SOCK="$VSOCKET" \
            "$FFMPEG_BIN" -hide_banner -v error -y -vaapi_device "$VAAPI_DEV" \
            -f lavfi -i testsrc=size=320x240:rate=30:duration=0.5 \
            -vf format=nv12,hwupload -c:v h264_vaapi -b:v 1M -maxrate 1M \
            -g 15 -f h264 "$FF_H264_OUT" >"$FF_H264_LOG" 2>&1 || FF_RC=$?
        if [[ "$FF_RC" -eq 0 && -s "$FF_H264_OUT" ]] &&
            python3 - "$FF_H264_OUT" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
if not data.startswith(b'\x00\x00\x00\x01'):
    raise SystemExit(1)
types = []
i, n = 0, len(data)
scs = []
while i + 3 <= n:
    if data[i] == 0 and data[i+1] == 0 and data[i+2] == 1:
        scs.append(i + 3)
        i += 3
    else:
        i += 1
for k, ns in enumerate(scs):
    ne = scs[k+1] - 4 if k + 1 < len(scs) else n
    if ne > ns:
        types.append(data[ns] & 0x1f)
if not {5, 7, 8}.issubset(set(types)):
    raise SystemExit(1)
PY
        then
            pass "ffmpeg -vaapi_device $VAAPI_DEV -c:v h264_vaapi encode (mock vencd)"
        else
            fail "ffmpeg h264_vaapi encode failed rc=$FF_RC"
            cat "$FF_H264_LOG" >&2 || true
        fi

        FF_HEVC_OUT="$TMP/ffmpeg_hevc.hevc"
        FF_HEVC_LOG="$TMP/ffmpeg_hevc.log"
        FF_RC=0
        LIBVA_DRIVERS_PATH="$HOST_DIR" LIBVA_DRIVER_NAME=u2604 \
            U2604_VDEC_SOCKET="$SOCKET" U2604_VENC_SOCK="$VSOCKET" \
            "$FFMPEG_BIN" -hide_banner -v error -y -vaapi_device "$VAAPI_DEV" \
            -f lavfi -i testsrc=size=320x240:rate=30:duration=0.5 \
            -vf format=nv12,hwupload -c:v hevc_vaapi -b:v 1M -maxrate 1M \
            -g 15 -f hevc "$FF_HEVC_OUT" >"$FF_HEVC_LOG" 2>&1 || FF_RC=$?
        if [[ "$FF_RC" -eq 0 && -s "$FF_HEVC_OUT" ]] &&
            python3 - "$FF_HEVC_OUT" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
if not data.startswith(b'\x00\x00\x00\x01'):
    raise SystemExit(1)
scs = []
i, n = 0, len(data)
while i + 3 <= n:
    if data[i] == 0 and data[i+1] == 0 and data[i+2] == 1:
        scs.append(i + 3)
        i += 3
    else:
        i += 1
types = []
for k, ns in enumerate(scs):
    ne = scs[k+1] - 4 if k + 1 < len(scs) else n
    if ne - ns >= 2:
        types.append((data[ns] >> 1) & 0x3f)
if not {19, 32, 33, 34}.issubset(set(types)):
    raise SystemExit(1)
PY
        then
            pass "ffmpeg -vaapi_device $VAAPI_DEV -c:v hevc_vaapi encode (mock vencd)"
        else
            fail "ffmpeg hevc_vaapi encode failed rc=$FF_RC"
            cat "$FF_HEVC_LOG" >&2 || true
        fi
    else
        printf 'SKIP: ffmpeg VAAPI encode (no DRM node found)\n'
    fi
else
    printf 'SKIP: ffmpeg h264_vaapi encoder not available\n'
fi

# Exact daemon fd baseline after vaDestroyContext + vaTerminate.
if wait_daemon_clean "$DAEMON_PID" "$BASE_FDS"; then
    pass "u2604-vdecd returned to exact fd baseline ($BASE_FDS) with no workers"
else
    CUR_FDS="$(count_fds "$DAEMON_PID" 2>/dev/null || echo '?')"
    CUR_CHILDREN="$(children_of "$DAEMON_PID" 2>/dev/null || true)"
    fail "u2604-vdecd fd leak/busy: expected=$BASE_FDS got=$CUR_FDS children=${CUR_CHILDREN:-none}"
fi

# Exact encode daemon fd baseline after vaDestroyContext + vaTerminate.
if wait_daemon_clean "$VENC_DAEMON_PID" "$VENC_BASE_FDS"; then
    pass "u2604-vencd returned to exact fd baseline ($VENC_BASE_FDS) with no workers"
else
    VENC_CUR_FDS="$(count_fds "$VENC_DAEMON_PID" 2>/dev/null || echo '?')"
    VENC_CUR_CHILDREN="$(children_of "$VENC_DAEMON_PID" 2>/dev/null || true)"
    fail "u2604-vencd fd leak/busy: expected=$VENC_BASE_FDS got=$VENC_CUR_FDS children=${VENC_CUR_CHILDREN:-none}"
fi

# ---------------------------------------------------------------------------
# 7: libu2604_dri_render.so LD_PRELOAD shim unit test
# ---------------------------------------------------------------------------
SHIM_TARGET="$TMP/shim_render_target"
OTHER_FILE="$TMP/other_file"
printf 'U2604_SHIM_TARGET_MARKER' >"$SHIM_TARGET"
printf 'OTHER_FILE_MARKER' >"$OTHER_FILE"
TARGET_SIZE="$(wc -c <"$SHIM_TARGET" | tr -d ' ')"

SHIM_OUT="$TMP/shim_enabled.out"
LD_PRELOAD="$SHIM" \
    U2604_DRI_RENDER_SHIM=1 \
    U2604_DRI_RENDER_TARGET="$SHIM_TARGET" \
    U2604_PROBE_OTHER="$OTHER_FILE" \
    "$TEST_BIN" --shim-probe >"$SHIM_OUT" 2>&1 || true
cat "$SHIM_OUT"
SHIM_OK=1
if ! grep -qx 'open_fd=-1' "$SHIM_OUT"; then :; else SHIM_OK=0; fi
if grep -qx 'fstat_isreg=1' "$SHIM_OUT" &&
    grep -qx "fstat_size=$TARGET_SIZE" "$SHIM_OUT" &&
    grep -qx 'content=U2604_SHIM_TARGET_MARKER' "$SHIM_OUT" &&
    grep -qx 'stat_rc=0' "$SHIM_OUT" &&
    grep -qx 'stat_isreg=1' "$SHIM_OUT" &&
    grep -qx 'lstat_rc=0' "$SHIM_OUT" &&
    grep -qx 'lstat_isreg=1' "$SHIM_OUT" &&
    grep -qx 'access_rc=0' "$SHIM_OUT" &&
    grep -qx 'other_content=OTHER_FILE_MARKER' "$SHIM_OUT"; then
    :
else
    SHIM_OK=0
fi
if [[ "$SHIM_OK" -eq 1 ]]; then
    pass "shim enabled: open/openat/access/stat/lstat redirect renderD128 -> target"
    pass "shim enabled: unrelated paths unaffected"
else
    fail "shim enabled redirect verification"
fi

SHIM_OFF_OUT="$TMP/shim_disabled.out"
LD_PRELOAD="$SHIM" \
    U2604_DRI_RENDER_SHIM=0 \
    U2604_DRI_RENDER_TARGET="$SHIM_TARGET" \
    U2604_PROBE_OTHER="$OTHER_FILE" \
    "$TEST_BIN" --shim-probe >"$SHIM_OFF_OUT" 2>&1 || true
cat "$SHIM_OFF_OUT"
SHIM_OFF_OK=1
if grep -qx 'content=U2604_SHIM_TARGET_MARKER' "$SHIM_OFF_OUT"; then
    SHIM_OFF_OK=0
fi
if grep -qx 'stat_isreg=1' "$SHIM_OFF_OUT"; then
    SHIM_OFF_OK=0
fi
if ! grep -qx 'other_content=OTHER_FILE_MARKER' "$SHIM_OFF_OUT"; then
    SHIM_OFF_OK=0
fi
if [[ "$SHIM_OFF_OK" -eq 1 ]]; then
    pass "shim disabled: renderD128 not redirected, unrelated paths unaffected"
else
    fail "shim disabled no-op verification"
fi

# ---------------------------------------------------------------------------
# Zero hardcoded /home/[h]u strings in sources and build artifacts
# ---------------------------------------------------------------------------
BAD_STRINGS=0
if grep -R -n -E '/home/[h]u' \
    "$SCRIPT_DIR/h264_bitstream.h" \
    "$SCRIPT_DIR/hevc_bitstream.h" \
    "$SCRIPT_DIR/av1_bitstream.h" \
    "$SCRIPT_DIR/u2604_drv_video.cpp" \
    "$SCRIPT_DIR/libu2604_dri_render.c" \
    "$SCRIPT_DIR/build.sh" \
    "$SCRIPT_DIR/test-vaapi-vdec.sh" \
    "$SCRIPT_DIR/test_vaapi_host.cpp" >/dev/null 2>&1; then
    BAD_STRINGS=1
fi
for bin in "$DRIVER" "$SHIM" "$TEST_BIN" \
    "$BUILD_DIR/arm64/u2604_drv_video.so" \
    "$BUILD_DIR/arm64/libu2604_dri_render.so"; do
    if [[ -f "$bin" ]]; then
        if strings "$bin" | grep -E '/home/[h]u' >/dev/null 2>&1; then
            BAD_STRINGS=1
        fi
    fi
done
if [[ "$BAD_STRINGS" -eq 0 ]]; then
    pass "zero host-specific home path strings in sources and binaries"
else
    fail "found host-specific home path string in sources or binaries"
fi

if kill -TERM "$VENC_DAEMON_PID" 2>/dev/null && wait "$VENC_DAEMON_PID"; then
    pass "u2604-vencd mock daemon SIGTERM clean exit"
else
    fail "u2604-vencd mock daemon did not exit cleanly on SIGTERM"
fi
VENC_DAEMON_PID=""
if [[ ! -e "$TMP/vencd.pid" && ! -e "$VSOCKET" ]]; then
    pass "u2604-vencd removed pidfile and listening socket"
else
    fail "u2604-vencd left pidfile or socket behind"
fi

printf 'PHASE2 TEST SUMMARY: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [[ "$FAIL" -ne 0 ]]; then
    exit 1
fi
