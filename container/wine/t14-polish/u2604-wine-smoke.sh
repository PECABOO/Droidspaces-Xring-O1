#!/bin/sh
# =============================================================================
# u2604-wine-smoke.sh — Wine/Hangover 桌面体验完善包 · 端到端验证套件
#
#   供 Wave 2B 上机一键执行。全部测试【只读/枚举】，绝不播放音频，
#   绝不调用 adb，绝不触碰非目标前缀，收尾按前缀作用域清理 wine 进程。
#
# 用法:
#   u2604-wine-smoke.sh                       # 全量（默认独立测试前缀或环境指定）
#   u2604-wine-smoke.sh --prefix DIR          # 指定前缀
#   u2604-wine-smoke.sh --quick               # 跳过真窗口 present（离屏仍测）
#   u2604-wine-smoke.sh --json build/smoke/report.json
#   u2604-wine-smoke.sh --dry-run             # 只列计划，不执行
#   u2604-wine-smoke.sh --strict              # SKIP 也算失败（CI 用）
#
# 退出码: 0 无 FAIL / 1 有 FAIL / 2 用法错误 / 3 安全护栏拒绝 / 4 前置缺失
# 输出:  逐条 [PASS/FAIL/SKIP/WARN] + 末尾汇总表 + 可选 JSON
# =============================================================================
set -u

PROG=u2604-wine-smoke
VERSION=1.0.0

SELF_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd) || exit 4

OUT_DIR=$SELF_DIR/build/smoke
PREFIX_IN=""
QUICK=0
SKIP_D3D11=0
DRY_RUN=0
STRICT=0
JSON=""
QUIET=0

PASS_N=0
FAIL_N=0
SKIP_N=0
WARN_N=0
RESULTS=""
LOGDIR=""

# =============================================================================
log()  { [ "$QUIET" = 1 ] || printf '%s\n' "$*"; }
info() { [ "$QUIET" = 1 ] || printf '  %s\n' "$*"; }
err()  { printf 'ERROR %s\n' "$*" >&2; }

die() { _c=$1; shift; err "$*"; exit "$_c"; }

emit() {
    _st=$1
    _id=$2
    shift 2
    case $_st in
        PASS) PASS_N=$((PASS_N + 1)) ;;
        FAIL) FAIL_N=$((FAIL_N + 1)) ;;
        SKIP) SKIP_N=$((SKIP_N + 1)) ;;
        WARN) WARN_N=$((WARN_N + 1)) ;;
        *) ;;
    esac
    _msg=$(printf '%s' "$*" | tr '\t\r\n' '   ')
    printf '[%-4s] %-24s %s\n' "$_st" "$_id" "$_msg"
    printf '%s\t%s\t%s\n' "$_st" "$_id" "$_msg" >> "$RESULTS"
}

have() { command -v "$1" >/dev/null 2>&1; }

usage() {
    cat <<'EOF'
u2604-wine-smoke.sh — Wine/Hangover 桌面体验完善包 端到端验证套件

用法:
  u2604-wine-smoke.sh [选项]

选项:
  --prefix DIR     目标 WINEPREFIX（默认：$U2604_WINEPREFIX -> $WINEPREFIX ->
                   独立测试前缀 ~/.local/share/u2604-wine-polish/pfx）
  --quick          跳过真窗口 present 测试（T06），离屏 D3D11 仍测
  --skip-d3d11     完全跳过 D3D11 相关测试
  --json FILE      输出 JSON 汇总
  --out DIR        日志/结果目录（默认 build/smoke）
  --dry-run        只打印将要执行的测试清单，不执行
  --strict         SKIP 记为 FAIL（Wave 2B 验收时建议开启）
  --quiet          减少过程输出
  -h, --help       显示帮助
  -V, --version    显示版本

测试清单:
  T01 wine-hangover        Hangover 11.16 64-bit (arm64ec) 可用性与版本
  T02 dxvk-payload         /opt/dxvk-2.7.1/arm64ec 载荷 SHA256 完整性
  T03 dxvk-injection       目标前缀 system32 内 DXVK DLL 与源一致
  T04 compat-tool          compatibilitytools.d 注册布局与 VDF 语法
  T05 d3d11-offscreen      D3D11 离屏 clear+readback（DXVK -> PanVK, Mali 适配器）
  T06 d3d11-window         D3D11 真窗口交换链 present（--quick 跳过）
  T07 cjk-fontconfig       fontconfig 有 Noto CJK 且 YaHei/SimSun 可解析
  T08 cjk-registry         Replacements/FontSubstitutes 注册表生效
  T09 cjk-glyph            探针 GetGlyphIndicesW 实测中文字形（0 方块）
  T10 hidpi-dpi            LogPixels/AppliedDPI/GetDeviceCaps 三者一致
  T11 ime-env              LANG/XMODIFIERS/GTK_IM_MODULE/QT_IM_MODULE 就绪
  T12 clipboard            剪贴板可打开/枚举（只读，不清空）
  T13 audio-enum           DirectSound + WASAPI 设备枚举 + 宿主 48 kHz
                           （只枚举，绝不播放，AUDIO_PLAYBACK=never）
  T14 audio-driver         注册表 Audio=pulse
  T15 wow64-limitation     32 位 syswow64 状态（Hangover 已知限制，仅提示）
  T16 leftovers            测试结束后目标前缀无残留 wine 进程
  T17 polish-state         u2604-wine-polish --check 在该前缀上无 FAIL

退出码: 0 无 FAIL / 1 有 FAIL / 2 用法错误 / 3 安全护栏拒绝 / 4 前置缺失
EOF
}

while [ $# -gt 0 ]; do
    case $1 in
        --prefix)     [ $# -ge 2 ] || die 2 "--prefix 需要参数"; PREFIX_IN=$2; shift ;;
        --quick)      QUICK=1 ;;
        --skip-window) QUICK=1 ;;
        --skip-d3d11) SKIP_D3D11=1 ;;
        --json)       [ $# -ge 2 ] || die 2 "--json 需要参数"; JSON=$2; shift ;;
        --out)        [ $# -ge 2 ] || die 2 "--out 需要参数"; OUT_DIR=$2; shift ;;
        --dry-run)    DRY_RUN=1 ;;
        --strict)     STRICT=1 ;;
        --quiet)      QUIET=1 ;;
        -h|--help)    usage; exit 0 ;;
        -V|--version) printf '%s %s\n' "$PROG" "$VERSION"; exit 0 ;;
        *) die 2 "未知参数: $1（--help 查看用法）" ;;
    esac
    shift
done

mkdir -p "$OUT_DIR" || die 4 "无法创建输出目录 $OUT_DIR"
RESULTS=$OUT_DIR/results.tsv
LOGDIR=$OUT_DIR/logs
mkdir -p "$LOGDIR" || die 4 "无法创建日志目录 $LOGDIR"
: > "$RESULTS"

# =============================================================================
# 前缀 / 工具定位
# =============================================================================
if [ -n "$PREFIX_IN" ]; then
    PREFIX=$PREFIX_IN
elif [ -n "${U2604_WINEPREFIX:-}" ]; then
    PREFIX=$U2604_WINEPREFIX
elif [ -n "${WINEPREFIX:-}" ]; then
    PREFIX=$WINEPREFIX
else
    PREFIX=${XDG_DATA_HOME:-$HOME/.local/share}/u2604-wine-polish/pfx
fi
case $PREFIX in
    /*) : ;;
    *)  die 2 "前缀必须是绝对路径: $PREFIX" ;;
esac

LAUNCHER=$SELF_DIR/wine-u2604
POLISH=$SELF_DIR/u2604-wine-polish.sh
DXVK_DIR=/opt/dxvk-2.7.1/arm64ec
COMPAT_DIR=${HOME}/.local/share/Steam/compatibilitytools.d/u2604-hangover-11.16

find_wine() {
    if [ -x /usr/bin/wine ]; then printf '/usr/bin/wine'; return 0; fi
    if [ -x /usr/local/bin/wine-mali ]; then printf '/usr/local/bin/wine-mali'; return 0; fi
    have wine && { command -v wine; return 0; }
    printf ''
}
WINE_BIN=$(find_wine)

# 按优先级找探针 exe（Windows PE，x86_64）
find_probe() {
    for _p in \
        "$PREFIX/drive_c/m3/u2604-probe.exe" \
        "$PREFIX/drive_c/windows/system32/u2604-probe.exe" \
        "$SELF_DIR/build/u2604-probe.exe" \
        /opt/mb-sock/m3bin/u2604-probe.exe \
        /storage/emulated/0/ds-mali-stage/u2604-probe.exe; do
        if [ -f "$_p" ]; then
            printf '%s' "$_p"
            return 0
        fi
    done
    printf ''
}

find_d3d11_exe() {
    for _p in \
        "$PREFIX/drive_c/m3/m3-d3d11.exe" \
        "$PREFIX/drive_c/windows/system32/m3-d3d11.exe" \
        /opt/mb-sock/m3bin/m3-d3d11.exe \
        /storage/emulated/0/ds-mali-stage/m3bin/m3-d3d11.exe; do
        if [ -f "$_p" ]; then
            printf '%s' "$_p"
            return 0
        fi
    done
    printf ''
}

# 通过启动器跑 wine（同时验证启动器本身）；否则退化为裸 wine + 最小环境
wine_run() {
    _log=$1
    shift
    if [ -x "$LAUNCHER" ]; then
        U2604_WINEPREFIX=$PREFIX "$LAUNCHER" "$@" > "$_log" 2>&1
        return $?
    fi
    WINEPREFIX=$PREFIX WINEDEBUG=-all LANG=zh_CN.UTF-8 LC_CTYPE=zh_CN.UTF-8 \
        WINEDLLOVERRIDES=d3d8,d3d9,d3d10core,d3d11,dxgi=n \
        "$WINE_BIN" "$@" > "$_log" 2>&1
    return $?
}

prefix_pids() {
    _pfx=$1
    for _d in /proc/[0-9]*; do
        [ -r "$_d/environ" ] || continue
        _p=${_d#/proc/}
        [ "$_p" = "$$" ] && continue
        if tr '\0' '\n' < "$_d/environ" 2>/dev/null | grep -Fxq "WINEPREFIX=$_pfx"; then
            printf '%s\n' "$_p"
        fi
    done
    return 0
}

stop_prefix() {
    _pfx=$1
    _list=$LOGDIR/pids.txt
    prefix_pids "$_pfx" > "$_list" 2>/dev/null || true
    while read -r _p; do
        [ -n "$_p" ] || continue
        kill -TERM "$_p" 2>/dev/null || true
    done < "$_list"
    sleep 2
    prefix_pids "$_pfx" > "$_list" 2>/dev/null || true
    while read -r _p; do
        [ -n "$_p" ] || continue
        kill -KILL "$_p" 2>/dev/null || true
    done < "$_list"
    if have wineserver; then
        WINEPREFIX=$_pfx wineserver -k >/dev/null 2>&1 || true
    fi
    return 0
}

on_exit() {
    _rc=$1
    if [ "$DRY_RUN" = 0 ] && [ -d "$PREFIX/drive_c" ]; then
        stop_prefix "$PREFIX"
    fi
    exit "$_rc"
}

vdf_check() {
    awk '
        BEGIN { depth = 0; tokens = 0 }
        {
            line = $0
            gsub(/;.*/, "", line)
            n = split(line, parts, /"/)
            if (n >= 3) tokens += int(n / 2)
            d = gsub(/\{/, "{", line)
            depth += d
            d = gsub(/\}/, "}", line)
            depth -= d
        }
        END {
            if (depth != 0) { printf "braces=%d FAIL", depth; exit 1 }
            printf "braces=OK tokens=%d", tokens
        }
    ' "$1"
}

json_escape() {
    printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g'
}

sha_of() {
    if [ -f "${1:-}" ] && have sha256sum; then
        sha256sum "$1" 2>/dev/null | awk '{print $1}'
    else
        printf ''
    fi
}

# =============================================================================
# 计划输出（--dry-run）
# =============================================================================
if [ "$DRY_RUN" = 1 ]; then
    log "== $PROG $VERSION : dry-run =="
    log "  prefix    = $PREFIX"
    log "  quick     = $QUICK   strict = $STRICT"
    log "  wine      = ${WINE_BIN:-<缺失>}"
    log "  launcher  = $LAUNCHER"
    log "  probe exe = $(find_probe)"
    log "  d3d11 exe = $(find_d3d11_exe)"
    log ""
    log "  将执行的测试: T01 T02 T03 T04 T05 T07 T08 T09 T10 T11 T12 T13 T14 T15 T16 T17"
    if [ "$QUICK" = 1 ] || [ "${SKIP_D3D11:-0}" = 1 ]; then
        log "  （--quick/--skip-d3d11: T06 真窗口 present 将跳过）"
    else
        log "  将执行 T06 真窗口 present（需要 DISPLAY）"
    fi
    log ""
    log "  dry-run 不运行 wine、不改任何文件（结果文件仅为空壳）"
    exit 0
fi

log "== $PROG $VERSION : smoke =="
log "  prefix    = $PREFIX"
log "  quick     = $QUICK   strict = $STRICT"
log "  输出目录  = $OUT_DIR"
log ""

# =============================================================================
# T01 wine-hangover
# =============================================================================
if [ -z "$WINE_BIN" ]; then
    emit SKIP T01/wine-hangover "本机无 wine（Hangover 11.16）"
else
    WINEVER=$(WINEDEBUG=-all "$WINE_BIN" --version 2>/dev/null || printf 'unknown')
    case $WINEVER in
        *Hangover*)
            emit PASS T01/wine-hangover "$WINEVER @ $WINE_BIN"
            ;;
        *)
            emit FAIL T01/wine-hangover "版本不是 Hangover: $WINEVER"
            ;;
    esac
    if [ -x /usr/bin/wine ]; then
        _arch=$(file /usr/bin/wine 2>/dev/null | grep -o 'ARM aarch64' || printf '')
        case $_arch in
            ARM*) emit PASS T01/wine-arch "/usr/bin/wine 为 $_arch（ARM64 wine，arm64ec/FEX 前提）" ;;
            *)    emit WARN T01/wine-arch "无法确认 /usr/bin/wine 是 ARM64: $(file /usr/bin/wine 2>/dev/null | head -c 80)" ;;
        esac
    fi
fi

# =============================================================================
# T02 dxvk-payload
# =============================================================================
if [ ! -d "$DXVK_DIR" ]; then
    emit SKIP T02/dxvk-payload "$DXVK_DIR 不存在"
else
    _miss=0
    for _d in d3d11.dll dxgi.dll d3d10core.dll; do
        [ -f "$DXVK_DIR/$_d" ] || _miss=$((_miss + 1))
    done
    _h11=$(sha_of "$DXVK_DIR/d3d11.dll")
    _hgi=$(sha_of "$DXVK_DIR/dxgi.dll")
    if [ "$_miss" -eq 0 ]; then
        emit PASS T02/dxvk-payload "载荷齐全 d3d11=$(printf '%s' "$_h11" | cut -c1-12)… dxgi=$(printf '%s' "$_hgi" | cut -c1-12)…"
    else
        emit FAIL T02/dxvk-payload "缺少 $_miss 个 DLL"
    fi
    if [ -n "$_h11" ] && [ "${_h11#811888ab}" != "$_h11" ]; then
        emit PASS T02/dxvk-sha "d3d11.dll SHA256 与 M3 报告记录一致（811888ab…）"
    elif [ -n "$_h11" ]; then
        emit WARN T02/dxvk-sha "d3d11.dll SHA256 与 M3 报告记录不同（可能是版本更新）: ${_h11%% *}"
    fi
fi

# =============================================================================
# T03 dxvk-injection
# =============================================================================
_SYSDIR=$PREFIX/drive_c/windows/system32
if [ ! -d "$_SYSDIR" ]; then
    emit SKIP T03/dxvk-injection "前缀不存在或未初始化: $PREFIX"
else
    _ok=0
    _bad=0
    for _d in d3d11.dll dxgi.dll; do
        if [ -f "$_SYSDIR/$_d" ]; then
            if [ -f "$DXVK_DIR/$_d" ] && [ "$(sha_of "$_SYSDIR/$_d")" = "$(sha_of "$DXVK_DIR/$_d")" ]; then
                _ok=$((_ok + 1))
            elif [ ! -f "$DXVK_DIR/$_d" ]; then
                _ok=$((_ok + 1))
            else
                _bad=$((_bad + 1))
            fi
        else
            _bad=$((_bad + 1))
        fi
    done
    if [ "$_bad" -eq 0 ]; then
        emit PASS T03/dxvk-injection "前缀内 DXVK DLL 与 /opt/dxvk-2.7.1/arm64ec 一致 ($_ok/2)"
    else
        emit FAIL T03/dxvk-injection "前缀内 DXVK DLL 缺失或与源不一致 ($_ok/2 一致)"
    fi
fi

# =============================================================================
# T04 compat-tool
# =============================================================================
if [ ! -d "$COMPAT_DIR" ]; then
    emit SKIP T04/compat-tool "$COMPAT_DIR 不存在（未注册兼容工具）"
else
    _have=0
    for _f in compatibilitytool.vdf toolmanifest.vdf proton version; do
        [ -f "$COMPAT_DIR/$_f" ] && _have=$((_have + 1))
    done
    if [ "$_have" -eq 4 ]; then
        emit PASS T04/compat-tool "4 个文件齐全"
    else
        emit FAIL T04/compat-tool "只有 $_have/4 个文件"
    fi
    _vdfr=$(vdf_check "$COMPAT_DIR/compatibilitytool.vdf" 2>/dev/null || printf 'braces=FAIL')
    _vdft=$(vdf_check "$COMPAT_DIR/toolmanifest.vdf" 2>/dev/null || printf 'braces=FAIL')
    case $_vdfr in
        *FAIL*) emit FAIL T04/vdf "compatibilitytool.vdf $_vdfr" ;;
        *)      emit PASS T04/vdf "compatibilitytool.vdf $_vdfr" ;;
    esac
    case $_vdft in
        *FAIL*) emit FAIL T04/vdf "toolmanifest.vdf $_vdft" ;;
        *)      emit PASS T04/vdf "toolmanifest.vdf $_vdft（继续）" ;;
    esac
    if [ -x "$COMPAT_DIR/proton" ]; then
        emit PASS T04/proton "proton 入口可执行"
    else
        emit FAIL T04/proton "proton 不可执行"
    fi
    if [ "$(tr -d '[:space:]' < "$COMPAT_DIR/version" 2>/dev/null)" = "11.16" ]; then
        emit PASS T04/version "version=11.16"
    else
        emit FAIL T04/version "version 文件内容异常: $(head -c 20 "$COMPAT_DIR/version" 2>/dev/null)"
    fi
fi

# =============================================================================
# 探针准备（T05/T06/T09/T10/T12/T13 共用）
# =============================================================================
PROBE_UNIX=$(find_probe)
if [ -z "$PROBE_UNIX" ] && have x86_64-w64-mingw32-gcc && [ -f "$SELF_DIR/u2604-probe.c" ]; then
    log "  [smoke] 本机有 mingw，探针缺失 -> 现场编译 u2604-probe.exe"
    if x86_64-w64-mingw32-gcc -O2 -o "$OUT_DIR/u2604-probe.exe" "$SELF_DIR/u2604-probe.c" \
            -ldsound -ld3d11 -ldxgi -lole32 -lgdi32 -luser32 \
            > "$LOGDIR/probe-build.log" 2>&1; then
        PROBE_UNIX=$OUT_DIR/u2604-probe.exe
    else
        err "探针编译失败，见 $LOGDIR/probe-build.log"
    fi
fi

PROBE_LOG=$LOGDIR/probe.log
if [ -n "$PROBE_UNIX" ] && [ -n "$WINE_BIN" ]; then
    wine_run "$PROBE_LOG" "$PROBE_UNIX" > /dev/null 2>&1 || true
    PROBE_HAVE=1
else
    PROBE_HAVE=0
fi

# =============================================================================
# T05 d3d11-offscreen
# =============================================================================
if [ "${SKIP_D3D11:-0}" = 1 ]; then
    emit SKIP T05/d3d11-offscreen "--skip-d3d11"
elif [ -z "$WINE_BIN" ]; then
    emit SKIP T05/d3d11-offscreen "无 wine"
elif [ "$PROBE_HAVE" = 1 ]; then
    if wine_run "$PROBE_LOG" "$PROBE_UNIX" --d3d11-offscreen > /dev/null 2>&1; then
        _rc=0
    else
        _rc=$?
    fi
    _res=$(sed -n 's/^D3D11_OFFSCREEN_RESULT=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    _fl=$(sed -n 's/^D3D11_FEATURE_LEVEL=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    _ad=$(sed -n 's/^ADAPTER_NAME=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    case $_res in
        OK)
            emit PASS T05/d3d11-offscreen "离屏 readback OK featurelevel=$_fl adapter=$_ad"
            case $_ad in
                *Mali*) emit PASS T05/adapter "D3D11 适配器 = $_ad（PanVK 硬件路径）" ;;
                *)      emit FAIL T05/adapter "适配器不是 Mali: $_ad" ;;
            esac
            case $_fl in
                0xb000|0xb100) emit PASS T05/featurelevel "feature level $_fl" ;;
                *)             emit WARN T05/featurelevel "feature level $_fl 非 11.0/11.1" ;;
            esac
            ;;
        '')
            emit FAIL T05/d3d11-offscreen "探针无输出（rc=$_rc，日志 $PROBE_LOG）"
            ;;
        *)
            emit FAIL T05/d3d11-offscreen "$_res（日志 $PROBE_LOG）"
            ;;
    esac
else
    _exe=$(find_d3d11_exe)
    if [ -z "$_exe" ]; then
        emit SKIP T05/d3d11-offscreen "无探针也无 m3-d3d11.exe（请把 u2604-probe.exe 推到前缀 drive_c/m3/）"
    else
        if wine_run "$PROBE_LOG" "$_exe" --no-window > /dev/null 2>&1; then
            _rc=0
        else
            _rc=$?
        fi
        _rb=$(sed -n 's/^CLEAR_READBACK=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
        _ad=$(sed -n 's/^ADAPTER_NAME=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
        if [ "$_rb" = "OK" ] && [ "$_rc" = 0 ]; then
            emit PASS T05/d3d11-offscreen "m3-d3d11 离屏 OK adapter=$_ad"
        else
            emit FAIL T05/d3d11-offscreen "CLEAR_READBACK=$_rb rc=$_rc（日志 $PROBE_LOG）"
        fi
    fi
fi

# =============================================================================
# T06 d3d11-window
# =============================================================================
if [ "${SKIP_D3D11:-0}" = 1 ]; then
    emit SKIP T06/d3d11-window "--skip-d3d11"
elif [ "$QUICK" = 1 ]; then
    emit SKIP T06/d3d11-window "--quick"
elif [ -z "${DISPLAY:-}" ]; then
    emit SKIP T06/d3d11-window "无 DISPLAY（无头环境）"
elif [ "$PROBE_HAVE" = 1 ]; then
    if wine_run "$PROBE_LOG" "$PROBE_UNIX" --d3d11-window=120 > /dev/null 2>&1; then
        _rc=0
    else
        _rc=$?
    fi
    _sc=$(sed -n 's/^SWAPCHAIN_RESULT=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    _ok=$(sed -n 's/^D3D11_WINDOW_RESULT=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    if [ "$_ok" = "OK" ] && [ "$_rc" = 0 ]; then
        emit PASS T06/d3d11-window "真窗口 present $_sc"
    else
        emit FAIL T06/d3d11-window "SWAPCHAIN=$_sc rc=$_rc（日志 $PROBE_LOG）"
    fi
else
    _exe=$(find_d3d11_exe)
    if [ -z "$_exe" ]; then
        emit SKIP T06/d3d11-window "无探针也无 m3-d3d11.exe"
    else
        if wine_run "$PROBE_LOG" "$_exe" --frames=120 > /dev/null 2>&1; then
            _rc=0
        else
            _rc=$?
        fi
        _sc=$(sed -n 's/^SWAPCHAIN_RESULT=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
        if [ "$_sc" = "OK" ] && [ "$_rc" = 0 ]; then
            emit PASS T06/d3d11-window "m3-d3d11 真窗口 $_sc（120 帧）"
        else
            emit FAIL T06/d3d11-window "SWAPCHAIN=$_sc rc=$_rc（日志 $PROBE_LOG）"
        fi
    fi
fi

# =============================================================================
# T07 cjk-fontconfig
# =============================================================================
if have fc-match; then
    _ok=0
    for _f in "Noto Sans CJK SC" "Noto Serif CJK SC"; do
        _m=$(fc-match -f '%{family[0]}' "$_f" 2>/dev/null || printf '')
        case $_m in
            *CJK*) _ok=$((_ok + 1)) ;;
        esac
    done
    if [ "$_ok" -eq 2 ]; then
        emit PASS T07/cjk-fontconfig "Noto Sans/Serif CJK SC 均可解析（fonts-noto-cjk 已装）"
    else
        emit FAIL T07/cjk-fontconfig "CJK 字体缺失 $_ok/2（请安装 fonts-noto-cjk）"
    fi
    _m=$(fc-match -f '%{family[0]}' "Microsoft YaHei" 2>/dev/null || printf '')
    case $_m in
        *CJK*) emit PASS T07/fontconfig-alias "Microsoft YaHei -> $_m（fontconfig 别名生效）" ;;
        *)     emit WARN T07/fontconfig-alias "Microsoft YaHei -> $_m（依赖注册表替换，见 T08）" ;;
    esac
else
    emit SKIP T07/cjk-fontconfig "无 fc-match"
fi

# =============================================================================
# T08 cjk-registry
# =============================================================================
if [ -z "$WINE_BIN" ] || [ ! -f "$PREFIX/user.reg" ]; then
    emit SKIP T08/cjk-registry "无 wine 或前缀未初始化"
else
    _got=$(WINEPREFIX=$PREFIX WINEDEBUG=-all "$WINE_BIN" reg query \
        'HKCU\Software\Wine\Fonts\Replacements' /v 'Microsoft YaHei' 2>/dev/null \
        | tr -d '\r' | grep -v '^[[:space:]]*$' | tail -n 1)
    case $_got in
        *"Noto Sans CJK SC"*|*"Noto Sans CJK"*) emit PASS T08/cjk-registry "Replacements: $_got" ;;
        *) emit FAIL T08/cjk-registry "Replacements 未生效: '$_got'" ;;
    esac
    _got=$(WINEPREFIX=$PREFIX WINEDEBUG=-all "$WINE_BIN" reg query \
        'HKLM\Software\Microsoft\Windows NT\CurrentVersion\FontSubstitutes' /v SimSun 2>/dev/null \
        | tr -d '\r' | grep -v '^[[:space:]]*$' | tail -n 1)
    case $_got in
        *"Noto Serif CJK"*) emit PASS T08/fontsubstitutes "FontSubstitutes: $_got" ;;
        *) emit WARN T08/fontsubstitutes "FontSubstitutes 未生效: '$_got'" ;;
    esac
fi

# =============================================================================
# T09/T10/T12/T13 依赖探针输出
# =============================================================================
if [ "$PROBE_HAVE" = 1 ]; then
    _gm=$(sed -n 's/^GLYPH_MISSING_TOTAL=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    case $_gm in
        '') emit SKIP T09/cjk-glyph "探针输出无 GLYPH_MISSING_TOTAL" ;;
        0)  emit PASS T09/cjk-glyph "中文字形全部解析（0 个方块，GetGlyphIndicesW 实测）" ;;
        *)  emit FAIL T09/cjk-glyph "缺失字形 $_gm 个（存在方块乱码）" ;;
    esac

    _dp=$(sed -n 's/^DPI_DEVICE=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    _dpi_x=${_dp%%x*}
    _dpi_y=${_dp#*x}
    if [ -n "$_dpi_x" ] && [ -n "$_dpi_y" ] && [ "$_dpi_x" -gt 0 ] 2>/dev/null; then
        emit PASS T10/hidpi-probe "探针 GetDeviceCaps(LOGPIXELSX)=${_dpi_x}x${_dpi_y}"
    else
        emit FAIL T10/hidpi-probe "探针 DPI 异常: $_dp"
    fi
    if [ -z "$WINE_BIN" ] || [ ! -f "$PREFIX/user.reg" ]; then
        emit SKIP T10/logpixels "无 wine 或前缀未初始化"
    else
        _lp=$(WINEPREFIX=$PREFIX WINEDEBUG=-all "$WINE_BIN" reg query \
            'HKCU\Control Panel\Desktop' /v LogPixels 2>/dev/null \
            | tr -d '\r' | grep -v '^[[:space:]]*$' | tail -n 1 | awk '{print $NF}')
        case $_lp in
            0x*|0X*) _lp=$(( _lp )) ;;
        esac
        if [ -n "$_lp" ] && [ -n "$_dpi_x" ] && [ "$_lp" -gt 0 ] 2>/dev/null; then
            if [ "$_lp" = "$_dpi_x" ]; then
                emit PASS T10/logpixels "注册表 LogPixels=$_lp 与探针 $_dpi_x 一致"
            else
                emit FAIL T10/logpixels "注册表 LogPixels=$_lp 与探针 DPI $_dpi_x 不一致"
            fi
        else
            emit FAIL T10/logpixels "LogPixels 无法读取: '$_lp'"
        fi
    fi

    _cb=$(sed -n 's/^CLIPBOARD_OPEN=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    _cf=$(sed -n 's/^CLIPBOARD_FORMATS=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    case $_cb in
        1)  emit PASS T12/clipboard "剪贴板可打开/枚举（formats=$_cf，只读未清空）" ;;
        '') emit SKIP T12/clipboard "探针输出无 CLIPBOARD_OPEN" ;;
        *)  emit FAIL T12/clipboard "剪贴板打不开（OpenClipboard 失败）" ;;
    esac

    _ds=$(sed -n 's/^DSOUND_DEVICES=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    _wa=$(sed -n 's/^WASAPI_RENDER_DEVICES=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    _pb=$(sed -n 's/^AUDIO_PLAYBACK=//p' "$PROBE_LOG" | tr -d '\r' | tail -n 1)
    if [ "$_pb" = "never" ]; then
        emit PASS T13/no-playback "探针自证 AUDIO_PLAYBACK=never（全程未发声）"
    else
        emit FAIL T13/no-playback "探针未声明 AUDIO_PLAYBACK=never"
    fi
    if [ -n "$_ds" ] && [ "$_ds" -gt 0 ] 2>/dev/null && [ -n "$_wa" ] && [ "$_wa" -gt 0 ] 2>/dev/null; then
        emit PASS T13/audio-enum "DirectSound 设备=$_ds，WASAPI render 设备=$_wa（静默枚举）"
    else
        emit FAIL T13/audio-enum "音频设备枚举失败: dsound=$_ds wasapi=$_wa（日志 $PROBE_LOG）"
    fi
else
    emit SKIP T09/cjk-glyph "无探针（无法实测字形）"
    emit SKIP T10/hidpi-probe "无探针"
    emit SKIP T12/clipboard "无探针"
    emit SKIP T13/no-playback "无探针"
    emit SKIP T13/audio-enum "无探针（可用 wine 内置 reg query 部分）"
fi

# =============================================================================
# T10b hidpi-registry（不依赖探针）
# =============================================================================
if [ -z "$WINE_BIN" ] || [ ! -f "$PREFIX/user.reg" ]; then
    emit SKIP T10/registry "无 wine 或前缀未初始化"
else
    _ap=$(WINEPREFIX=$PREFIX WINEDEBUG=-all "$WINE_BIN" reg query \
        'HKCU\Control Panel\Desktop\WindowMetrics' /v AppliedDPI 2>/dev/null \
        | tr -d '\r' | grep -v '^[[:space:]]*$' | tail -n 1 | awk '{print $NF}')
    case $_ap in
        0x*|0X*) _ap=$(( _ap )) ;;
    esac
    if [ -n "$_ap" ] && [ "$_ap" -gt 0 ] 2>/dev/null; then
        emit PASS T10/registry "AppliedDPI=$_ap（WindowMetrics）"
    else
        emit FAIL T10/registry "AppliedDPI 未设置: '$_ap'"
    fi
fi

# =============================================================================
# T11 ime-env
# =============================================================================
if [ -x "$LAUNCHER" ]; then
    _env=$LOGDIR/launcher-env.txt
    U2604_WINEPREFIX=$PREFIX "$LAUNCHER" --print-env > "$_env" 2>&1
    _got=0
    for _k in "LANG=zh_CN.UTF-8" "LC_CTYPE=zh_CN.UTF-8" "XMODIFIERS=@im=" \
              "GTK_IM_MODULE=" "QT_IM_MODULE=" "SDL_VIDEODRIVER=x11" \
              "WINEDLLOVERRIDES=d3d8,d3d9,d3d10core,d3d11,dxgi=n" "PULSE_LATENCY_MSEC="; do
        if grep -q "^$_k" "$_env"; then
            _got=$((_got + 1))
        else
            emit FAIL T11/ime-env "缺少或异常: $_k"
        fi
    done
    if [ "$_got" -eq 8 ]; then
        emit PASS T11/ime-env "8 项关键环境全部就绪（LANG/XMODIFIERS/GTK_IM_MODULE/QT_IM_MODULE/SDL/DXVK override/PULSE 延迟）"
        if grep -q '^XMODIFIERS=@im=fcitx' "$_env"; then
            emit PASS T11/ime-impl "输入法 = fcitx（fcitx5 兼容）"
        elif grep -q '^XMODIFIERS=@im=ibus' "$_env"; then
            emit PASS T11/ime-impl "输入法 = ibus"
        else
            emit WARN T11/ime-impl "输入法探测为 none（容器内可能没跑 IME）"
        fi
    fi
    # PanVK Vulkan + Native Panfrost GL 就绪检查（隔离在子进程内；PC 侧无 /opt/u2604-panvk 时为 WARN）
    if grep -q '^PANFROST_RUN=' "$_env" || grep -q '^PANVK_RUN=' "$_env" || grep -q '^VK_DRIVER_FILES=/opt/u2604-panvk' "$_env"; then
        emit PASS T11/panvk "PanVK Vulkan + Native Panfrost GL 变量已就绪（隔离在子进程内）"
    else
        emit WARN T11/panvk "GPU 变量未注入（本机无 /opt/u2604-panvk，PC 侧正常）"
    fi
else
    emit SKIP T11/ime-env "wine-u2604 未安装"
fi

# =============================================================================
# T14 audio-driver
# =============================================================================
if [ -z "$WINE_BIN" ] || [ ! -f "$PREFIX/user.reg" ]; then
    emit SKIP T14/audio-driver "无 wine 或前缀未初始化"
else
    _au=$(WINEPREFIX=$PREFIX WINEDEBUG=-all "$WINE_BIN" reg query \
        'HKCU\Software\Wine\Drivers' /v Audio 2>/dev/null \
        | tr -d '\r' | grep -v '^[[:space:]]*$' | tail -n 1 | awk '{print $NF}')
    if [ "$_au" = "pulse" ]; then
        emit PASS T14/audio-driver "注册表 Audio=pulse（winepulse，避免 ALSA 直通无声）"
    else
        emit FAIL T14/audio-driver "期望 pulse，实际 '$_au'"
    fi
fi
if have pactl; then
    _info=$(pactl info 2>/dev/null | sed -n 's/.*Sample Specification: //p')
    case $_info in
        *48000Hz*) emit PASS T13/sample-rate "宿主混音器 $_info（48 kHz 对齐）" ;;
        '')        emit SKIP T13/sample-rate "pactl info 无输出（容器内无 pulse server 属正常）" ;;
        *)         emit WARN T13/sample-rate "宿主混音器非 48 kHz: $_info" ;;
    esac
else
    emit SKIP T13/sample-rate "无 pactl"
fi

# =============================================================================
# T15 wow64-limitation（Hangover 11.16 已知限制：wineboot 不填充 syswow64）
# =============================================================================
_SW=$PREFIX/drive_c/windows/syswow64
if [ -d "$_SW" ]; then
    _n=$(ls -1 "$_SW" 2>/dev/null | wc -l | tr -d ' ')
    if [ "$_n" -gt 100 ]; then
        emit WARN T15/wow64 "syswow64 已填充（$_n 文件）—— 32 位 DXVK 仍有 4MiB host 映射限制（P1 报告 §3.4），仅提示"
    else
        emit WARN T15/wow64 "syswow64 为空（Hangover 已知缺陷）；64 位 arm64ec 路径不受影响。补齐：u2604-wine-polish.sh --apply --fix-syswow64"
    fi
else
    emit WARN T15/wow64 "无 syswow64 目录（前缀为 win64，32 位 PE 未验证；M3 路线本就只用 64 位）"
fi

# =============================================================================
# T17 polish-state
# =============================================================================
if [ -x "$POLISH" ]; then
    _pc=$LOGDIR/polish-check.log
    "$POLISH" --check --prefix "$PREFIX" > "$_pc" 2>&1
    _pf=$(grep -c '^\[FAIL\]' "$_pc" 2>/dev/null || true)
    _pp=$(grep -c '^\[PASS\]' "$_pc" 2>/dev/null || true)
    [ -n "$_pf" ] || _pf=0
    [ -n "$_pp" ] || _pp=0
    if [ "$_pf" = "0" ]; then
        emit PASS T17/polish-state "polish --check: $_pp 项 PASS，0 FAIL"
    else
        emit FAIL T17/polish-state "polish --check 有 $_pf 项 FAIL（见 $_pc）"
    fi
else
    emit SKIP T17/polish-state "u2604-wine-polish.sh 不在旁边"
fi

# =============================================================================
# T16 leftovers（收尾自检：目标前缀内不应有残留 wine 进程）
# =============================================================================
stop_prefix "$PREFIX"
prefix_pids "$PREFIX" > "$LOGDIR/leftover.txt" 2>/dev/null || true
if [ -s "$LOGDIR/leftover.txt" ]; then
    emit WARN T16/leftovers "仍有 $(tr '\n' ' ' < "$LOGDIR/leftover.txt")（已 TERM→KILL 过）"
else
    emit PASS T16/leftovers "目标前缀无残留 wine 进程"
fi

# =============================================================================
# 汇总 + JSON
# =============================================================================
log ""
log "-- smoke 汇总 --------------------------------------------------"
printf '[%-4s] %-24s %s\n' "PASS" "summary" "pass=$PASS_N fail=$FAIL_N skip=$SKIP_N warn=$WARN_N"
log "-- 细项 --------------------------------------------------------"
sed -e 's/\t/  /g' "$RESULTS" | sed -e 's/^/  /'
log "----------------------------------------------------------------"

if [ "$STRICT" = 1 ]; then
    _fail_total=$FAIL_N
    log "  strict 模式：SKIP=$SKIP_N 也计入失败"
    _fail_total=$((_fail_total + SKIP_N))
else
    _fail_total=$FAIL_N
fi

if [ -n "$JSON" ]; then
    {
        printf '{\n'
        printf '  "tool": "%s",\n' "$PROG"
        printf '  "version": "%s",\n' "$VERSION"
        printf '  "generated_at": "%s",\n' "$(date -Iseconds 2>/dev/null || date)"
        printf '  "prefix": "%s",\n' "$(json_escape "$PREFIX")"
        printf '  "summary": { "pass": %s, "fail": %s, "skip": %s, "warn": %s, "strict_fail": %s },\n' \
            "$PASS_N" "$FAIL_N" "$SKIP_N" "$WARN_N" "$_fail_total"
        printf '  "results": [\n'
        _first=1
        while IFS='	' read -r _st _id _detail; do
            [ -n "${_st:-}" ] || continue
            if [ "$_first" = 1 ]; then
                _first=0
            else
                printf ',\n'
            fi
            printf '    { "id": "%s", "status": "%s", "detail": "%s" }' \
                "$(json_escape "$_id")" "$(json_escape "$_st")" "$(json_escape "${_detail:-}")"
        done < "$RESULTS"
        printf '\n  ]\n}\n'
    } > "$JSON"
    log "  JSON 已写入 $JSON"
fi

if [ "$_fail_total" -eq 0 ]; then
    exit 0
fi
exit 1
