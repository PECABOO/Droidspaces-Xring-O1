#!/bin/sh
# =============================================================================
# u2604-wine-polish.sh — Wine / Hangover 11.16 桌面体验完善包
#
#   目标平台 : Ubuntu 26.04 (resolute) arm64 容器 + Hangover 11.16
#              (ARM64 wine + FEX/ARM64EC + DXVK 2.7.1 arm64ec + PanVK)
#   设计原则 : 可备份 / 可幂等重跑 / 可一键回滚 / 绝不污染现役 Steam 登录态
#
# 用法:
#   u2604-wine-polish.sh --check                 # 只读自检（默认动作）
#   u2604-wine-polish.sh --apply                 # 应用到独立测试前缀
#   u2604-wine-polish.sh --apply --prefix DIR    # 应用到指定前缀
#   u2604-wine-polish.sh --rollback              # 回滚（按键级删除 + 还原启动器）
#   u2604-wine-polish.sh --rollback --restore-reg --purge-prefix
#   u2604-wine-polish.sh --render-reg --out DIR  # 只渲染 .reg（不碰任何前缀）
#
# 退出码: 0 正常 / 1 有 FAIL / 2 用法错误 / 3 安全护栏拒绝 / 4 环境前置缺失
# =============================================================================
set -u

PROG=u2604-wine-polish
VERSION=1.0.0
SCHEMA=1

SELF_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd) || exit 4

MARKER_DIR=.u2604-polish
DEFAULT_FONT_SANS="Noto Sans CJK SC"
DEFAULT_FONT_SERIF="Noto Serif CJK SC"
DEFAULT_FONT_TC="Noto Sans CJK TC"
DEFAULT_FONT_JP="Noto Sans CJK JP"
DEFAULT_FONT_KR="Noto Sans CJK KR"
DEFAULT_DPI=144

# ---- 运行状态 ---------------------------------------------------------------
ACTION=check
PREFIX=""
DPI=$DEFAULT_DPI
FONT_SANS=$DEFAULT_FONT_SANS
FONT_SERIF=$DEFAULT_FONT_SERIF
FONT_TC=$DEFAULT_FONT_TC
FONT_JP=$DEFAULT_FONT_JP
FONT_KR=$DEFAULT_FONT_KR
BIN_DIR=""
REG_DIR=""
OUT_DIR=""
DRY_RUN=0
STAGE_ONLY=0
ALLOW_EXISTING=0
ALLOW_STEAM=0
FORCE=0
NO_LAUNCHER=0
PURGE_PREFIX=0
RESTORE_REG=0
FIX_SYSWOW64=0
QUIET=0

PASS_N=0
FAIL_N=0
SKIP_N=0
WARN_N=0

WINE_BIN=""
WINESERVER_BIN=""
WINE_AVAILABLE=0
WORKDIR=""
RENDER_DIR=""
BACKUP_DIR=""
STAMP=$(date +%Y%m%d-%H%M%S)
PREFIX_CREATED=0
CHANGED=0

# =============================================================================
# 基础输出
# =============================================================================
log()  { [ "$QUIET" = 1 ] || printf '%s\n' "$*"; }
info() { [ "$QUIET" = 1 ] || printf '  %s\n' "$*"; }
warn() { printf 'WARN  %s\n' "$*" >&2; WARN_N=$((WARN_N + 1)); }
err()  { printf 'ERROR %s\n' "$*" >&2; }

die() {
    _code=$1
    shift
    err "$*"
    exit "$_code"
}

emit() {
    _st=$1
    _id=$2
    shift 2
    case $_st in
        PASS) PASS_N=$((PASS_N + 1)) ;;
        FAIL) FAIL_N=$((FAIL_N + 1)) ;;
        SKIP) SKIP_N=$((SKIP_N + 1)) ;;
        WARN) WARN_N=$((WARN_N + 1)) ;;
        *)    ;;
    esac
    printf '[%-4s] %-26s %s\n' "$_st" "$_id" "$*"
}

have() { command -v "$1" >/dev/null 2>&1; }

usage() {
    cat <<'EOF'
u2604-wine-polish.sh — Wine / Hangover 11.16 桌面体验完善包 (u2604)

用法:
  u2604-wine-polish.sh [动作] [选项]

动作（默认 --check，只读）:
  --check              自检：模板、渲染、启动器、前缀状态、字体、注册表
  --apply              应用：备份 -> 建前缀(如需) -> 导入 3 个 .reg -> 装启动器
  --rollback           回滚：按键级删除注册表值 + 还原/移除启动器 + 清标记
  --render-reg         只把 3 个模板渲染成最终 .reg（不碰任何前缀）

选项:
  --prefix DIR         目标 WINEPREFIX（默认独立测试前缀
                       ${XDG_DATA_HOME:-$HOME/.local/share}/u2604-wine-polish/pfx）
  --dpi N              逻辑 DPI：96/120/144/168/192（默认 144 = 150%）
  --font-sans NAME     黑体类替换字体（默认 "Noto Sans CJK SC"）
  --font-serif NAME    宋体类替换字体（默认 "Noto Serif CJK SC"）
  --font-tc NAME       繁体替换字体（默认 "Noto Sans CJK TC"）
  --font-jp NAME       日文替换字体（默认 "Noto Sans CJK JP"）
  --font-kr NAME       韩文替换字体（默认 "Noto Sans CJK KR"）
  --bin-dir DIR        启动器安装目录（默认 $HOME/.local/bin）
  --reg-dir DIR        .reg 模板目录（默认脚本所在目录）
  --out DIR            --render-reg 输出目录（默认 <脚本目录>/build/reg）
  --allow-existing-prefix   允许作用于已存在但非本工具创建的前缀
  --allow-steam-prefix      额外允许作用于 Steam compatdata 前缀（危险）
  --fix-syswow64       为 Hangover 缺陷补齐 syswow64（仅目标前缀，opt-in）
  --no-launcher        不安装 wine-u2604 启动器
  --stage              无 wine 环境下只做「预置」：渲染+装启动器，注册表延后
  --force              忽略状态文件，强制重新导入/覆盖
  --dry-run            只打印将执行的动作，不写任何文件
  --quiet              减少过程输出
  -h, --help           显示本帮助
  -V, --version        显示版本

回滚专用:
  --restore-reg        用备份整体还原 system.reg/user.reg（更彻底，需先停 wineserver）
  --purge-prefix       删除由本工具创建的前缀（仅当状态文件记录 prefix_created=1）

退出码: 0 正常 / 1 有 FAIL / 2 用法错误 / 3 安全护栏拒绝 / 4 环境前置缺失
EOF
}

# =============================================================================
# 参数解析
# =============================================================================
need_val() {
    [ $# -ge 2 ] || die 2 "选项 $1 需要一个参数"
}

while [ $# -gt 0 ]; do
    case $1 in
        --check)    ACTION=check ;;
        --apply)    ACTION=apply ;;
        --rollback) ACTION=rollback ;;
        --render-reg) ACTION=render ;;
        --prefix)   need_val "$@"; PREFIX=$2; shift ;;
        --dpi)      need_val "$@"; DPI=$2; shift ;;
        --font-sans)  need_val "$@"; FONT_SANS=$2; shift ;;
        --font-serif) need_val "$@"; FONT_SERIF=$2; shift ;;
        --font-tc)    need_val "$@"; FONT_TC=$2; shift ;;
        --font-jp)    need_val "$@"; FONT_JP=$2; shift ;;
        --font-kr)    need_val "$@"; FONT_KR=$2; shift ;;
        --bin-dir)  need_val "$@"; BIN_DIR=$2; shift ;;
        --reg-dir)  need_val "$@"; REG_DIR=$2; shift ;;
        --out)      need_val "$@"; OUT_DIR=$2; shift ;;
        --allow-existing-prefix) ALLOW_EXISTING=1 ;;
        --allow-steam-prefix)    ALLOW_STEAM=1 ;;
        --fix-syswow64)          FIX_SYSWOW64=1 ;;
        --no-launcher)           NO_LAUNCHER=1 ;;
        --stage)                 STAGE_ONLY=1 ;;
        --force)                 FORCE=1 ;;
        --dry-run)               DRY_RUN=1 ;;
        --restore-reg)           RESTORE_REG=1 ;;
        --purge-prefix)          PURGE_PREFIX=1 ;;
        --quiet)                 QUIET=1 ;;
        -h|--help)    usage; exit 0 ;;
        -V|--version) printf '%s %s (schema %s)\n' "$PROG" "$VERSION" "$SCHEMA"; exit 0 ;;
        *) die 2 "未知参数: $1（--help 查看用法）" ;;
    esac
    shift
done

# =============================================================================
# 默认路径与校验
# =============================================================================
[ -n "$REG_DIR" ] || REG_DIR=$SELF_DIR
[ -n "$BIN_DIR" ] || BIN_DIR=${XDG_BIN_HOME:-$HOME/.local/bin}
[ -n "$OUT_DIR" ] || OUT_DIR=$SELF_DIR/build/reg
if [ -z "$PREFIX" ]; then
    PREFIX=${XDG_DATA_HOME:-$HOME/.local/share}/u2604-wine-polish/pfx
fi

REG_CJK=$REG_DIR/cjk-fonts.reg
REG_HIDPI=$REG_DIR/hidpi.reg
REG_AUDIO=$REG_DIR/audio-pulse.reg
LAUNCHER_SRC=$SELF_DIR/wine-u2604

is_uint() {
    case ${1:-} in
        ''|*[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

is_uint "$DPI" || die 2 "--dpi 需要正整数，收到: $DPI"
if [ "$DPI" -lt 96 ] || [ "$DPI" -gt 480 ]; then
    die 2 "--dpi 超出合理范围 96..480，收到: $DPI"
fi
case $DPI in
    96|120|144|168|192|216|240) : ;;
    *) warn "--dpi $DPI 不是常见档位（96/120/144/168/192/216/240），仍继续" ;;
esac

# 字体名要能安全塞进 sed 表达式（禁止 | & \ / 等会被 sed/grep 当元字符的字符）
for _f in "$FONT_SANS" "$FONT_SERIF" "$FONT_TC" "$FONT_JP" "$FONT_KR"; do
    if [ -z "$_f" ]; then
        die 2 "字体名不能为空"
    fi
    if printf '%s' "$_f" | grep -Eq '[|&\\/]'; then
        die 2 "字体名含非法字符(| & \\ /): $_f"
    fi
done
unset _f

# 规范化前缀路径（必须绝对路径）
case $PREFIX in
    /*) : ;;
    *) die 2 "--prefix 必须是绝对路径: $PREFIX" ;;
esac
PREFIX=$(printf '%s\n' "$PREFIX" | sed -e 's:/*$::')
[ -n "$PREFIX" ] || die 2 "--prefix 不能是根目录"

WORKDIR=${U2604_WINE_WORKDIR:-${TMPDIR:-/tmp}/u2604-wine-polish-work}
# 工作目录只放本工具自己的渲染/日志产物；--dry-run 也可能写这里，
# 但绝不会写前缀、启动器或任何用户配置（各动作里均有显式判断）。
mkdir -p "$WORKDIR" || die 4 "无法创建临时目录 $WORKDIR"

# =============================================================================
# 安全护栏：绝不误伤现役前缀
# =============================================================================
is_steam_prefix() {
    case $1 in
        */steamapps/compatdata/*) return 0 ;;
        */Steam/steamapps/*)      return 0 ;;
        *) return 1 ;;
    esac
}

is_known_user_prefix() {
    case $1 in
        "$HOME/.wine"|"$HOME/.wine-hangover"|"$HOME/.wine64") return 0 ;;
        "$HOME/.wine/"*|"$HOME/.wine-hangover/"*)             return 0 ;;
        *) return 1 ;;
    esac
}

guard_prefix() {
    if is_steam_prefix "$PREFIX"; then
        if [ "$ALLOW_STEAM" != 1 ]; then
            die 3 "拒绝操作 Steam 兼容前缀 $PREFIX
        （现役 Steam 登录态/兼容工具数据，如确需操作请显式加 --allow-steam-prefix）"
        fi
        warn "已获 --allow-steam-prefix，将操作 Steam 前缀: $PREFIX"
    fi
    if is_known_user_prefix "$PREFIX" && [ "$ALLOW_EXISTING" != 1 ]; then
        die 3 "拒绝操作常见用户前缀 $PREFIX
        （默认只写独立测试前缀；确需操作请显式加 --allow-existing-prefix）"
    fi
    if [ -d "$PREFIX" ] && [ ! -f "$PREFIX/$MARKER_DIR/state" ] && [ "$ALLOW_EXISTING" != 1 ]; then
        die 3 "前缀 $PREFIX 已存在但不是本工具创建的（缺 $MARKER_DIR/state）
        为免破坏现有配置，请加 --allow-existing-prefix 或换一个 --prefix"
    fi
}

# =============================================================================
# wine 探测
# =============================================================================
detect_wine() {
    WINE_BIN=
    for _c in /usr/bin/wine /usr/local/bin/wine; do
        if [ -x "$_c" ]; then
            WINE_BIN=$_c
            break
        fi
    done
    if [ -z "$WINE_BIN" ] && have wine; then
        WINE_BIN=$(command -v wine)
    fi
    if [ -z "$WINE_BIN" ] && [ -x /usr/local/bin/wine-mali ]; then
        WINE_BIN=/usr/local/bin/wine-mali
    fi
    if [ -n "$WINE_BIN" ]; then
        WINE_AVAILABLE=1
    fi
    WINESERVER_BIN=
    if have wineserver; then
        WINESERVER_BIN=$(command -v wineserver)
    elif [ -x /usr/bin/wineserver ]; then
        WINESERVER_BIN=/usr/bin/wineserver
    fi
}

# =============================================================================
# .reg 渲染
# =============================================================================
scale_metric() {
    printf '%d' "$(( $1 * DPI / 96 ))"
}

render_one() {
    _tpl=$1
    _out=$2
    [ -f "$_tpl" ] || { err "模板缺失: $_tpl"; return 1; }
    sed \
        -e "s|@@CJK_SANS@@|$FONT_SANS|g" \
        -e "s|@@CJK_SERIF@@|$FONT_SERIF|g" \
        -e "s|@@CJK_SANS_TC@@|$FONT_TC|g" \
        -e "s|@@CJK_SANS_JP@@|$FONT_JP|g" \
        -e "s|@@CJK_SANS_KR@@|$FONT_KR|g" \
        -e "s|@@DPI_DEC@@|$DPI|g" \
        -e "s|@@DPI_HEX@@|$(printf '%08x' "$DPI")|g" \
        -e "s|@@CAPTION_H@@|$(scale_metric -270)|g" \
        -e "s|@@SM_CAPTION_H@@|$(scale_metric -180)|g" \
        -e "s|@@MENU_H@@|$(scale_metric -270)|g" \
        -e "s|@@SCROLL_W@@|$(scale_metric -255)|g" \
        -e "s|@@SCROLL_H@@|$(scale_metric -255)|g" \
        -e "s|@@BORDER_W@@|$(scale_metric -15)|g" \
        -e "s|@@PADDED_BORDER_W@@|$(scale_metric -60)|g" \
        "$_tpl" > "$_out" || { err "渲染失败: $_tpl"; return 1; }
    if grep -q '@@[A-Z_]*@@' "$_out" 2>/dev/null; then
        err "渲染后仍有未替换 token: $_out"
        grep -n '@@[A-Z_]*@@' "$_out" >&2 || true
        return 1
    fi
    return 0
}

render_all() {
    _dir=$1
    mkdir -p "$_dir" || { err "无法创建输出目录 $_dir"; return 1; }
    render_one "$REG_CJK"   "$_dir/cjk-fonts.reg"   || return 1
    render_one "$REG_HIDPI" "$_dir/hidpi.reg"       || return 1
    render_one "$REG_AUDIO" "$_dir/audio-pulse.reg" || return 1
    return 0
}

# =============================================================================
# 注册表语法校验（PC 侧 tools/check-reg.py，设备上可能不存在 -> SKIP）
# =============================================================================
validate_reg() {
    _v=$SELF_DIR/tools/check-reg.py
    if [ ! -f "$_v" ]; then
        emit SKIP reg-syntax "未找到 tools/check-reg.py"
        return 0
    fi
    if have python3; then
        _py=python3
    else
        emit SKIP reg-syntax "无 python3，跳过 .reg 语法校验"
        return 0
    fi
    if "$_py" "$_v" "$@" >"$WORKDIR/regcheck.log" 2>&1; then
        emit PASS reg-syntax "$(printf '%s' "$*" | wc -w | tr -d ' ') 个 .reg 语法通过"
        return 0
    fi
    emit FAIL reg-syntax "见 $WORKDIR/regcheck.log"
    sed -e 's/^/        /' "$WORKDIR/regcheck.log" >&2
    return 1
}

# =============================================================================
# 前缀内进程的精确枚举与停止（绝不使用 pkill -f / killall）
# =============================================================================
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

stop_prefix_procs() {
    _pfx=$1
    _list=$WORKDIR/pids.txt
    prefix_pids "$_pfx" > "$_list" 2>/dev/null || true
    if [ -s "$_list" ]; then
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
    fi
    if [ -n "$WINESERVER_BIN" ]; then
        WINEPREFIX=$_pfx "$WINESERVER_BIN" -k >/dev/null 2>&1 || true
    fi
    return 0
}

# =============================================================================
# 前缀创建（Hangover 的 wineboot -u 不会自己退出，必须按前缀作用域收尾）
# =============================================================================
count_files() {
    if [ -d "$1" ]; then
        ls -1 "$1" 2>/dev/null | wc -l | tr -d ' '
    else
        printf '0'
    fi
}

create_prefix() {
    _pfx=$1
    log "  [apply] 创建前缀 $_pfx（wineboot -u，随后按前缀作用域收尾）"
    mkdir -p "$_pfx" || { err "无法创建 $_pfx"; return 1; }
    WINEPREFIX=$_pfx WINEARCH=win64 WINEDEBUG=-all "$WINE_BIN" wineboot -u \
        > "$WORKDIR/wineboot.log" 2>&1 &
    _bg=$!
    _i=0
    while [ "$_i" -lt 180 ]; do
        if [ -f "$_pfx/system.reg" ] && [ -f "$_pfx/user.reg" ]; then
            if [ "$(count_files "$_pfx/drive_c/windows/system32")" -gt 300 ]; then
                break
            fi
        fi
        sleep 1
        _i=$((_i + 1))
    done
    stop_prefix_procs "$_pfx"
    wait "$_bg" 2>/dev/null || true
    if [ ! -f "$_pfx/system.reg" ] || [ ! -f "$_pfx/user.reg" ]; then
        err "前缀创建失败（未见 system.reg/user.reg），日志: $WORKDIR/wineboot.log"
        return 1
    fi
    PREFIX_CREATED=1
    return 0
}

# Hangover 11.16 已知缺陷：wineboot 不填充 syswow64，导致 32 位 PE c0000135
fix_syswow64() {
    _pfx=$1
    _src=/usr/lib/wine/i386-windows
    _dst=$_pfx/drive_c/windows/syswow64
    if [ ! -d "$_src" ]; then
        warn "未找到 $_src，跳过 syswow64 补齐"
        return 0
    fi
    _n=$(count_files "$_dst")
    if [ "$_n" -gt 100 ]; then
        log "  [apply] syswow64 已有 $_n 个文件，无需补齐"
        return 0
    fi
    log "  [apply] 补齐 syswow64（Hangover 已知缺陷，从 $_src 复制）"
    if [ "$DRY_RUN" = 1 ]; then
        log "  [dry-run] cp -a $_src/. $_dst/"
        return 0
    fi
    mkdir -p "$_dst" || return 1
    cp -a "$_src/." "$_dst/" || { err "syswow64 补齐失败"; return 1; }
    CHANGED=1
    info "syswow64 文件数: $(count_files "$_dst")"
    return 0
}

# =============================================================================
# 注册表导入 / 查询 / 删除
# =============================================================================
reg_import() {
    _pfx=$1
    _file=$2
    if [ "$DRY_RUN" = 1 ]; then
        log "  [dry-run] WINEPREFIX=$_pfx $WINE_BIN reg import $_file"
        return 0
    fi
    if WINEPREFIX=$_pfx WINEDEBUG=-all "$WINE_BIN" reg import "$_file" \
        > "$WORKDIR/reg-import.log" 2>&1; then
        return 0
    fi
    if WINEPREFIX=$_pfx WINEDEBUG=-all "$WINE_BIN" regedit /S "$_file" \
        >> "$WORKDIR/reg-import.log" 2>&1; then
        return 0
    fi
    err "导入失败: $_file（日志 $WORKDIR/reg-import.log）"
    return 1
}

# reg query 取最后一个字段（REG_DWORD 的值）
#
# 必须先去 CR：本平台 Wine 的 reg query 输出是 CRLF，末字段会是 `0x90\r`，
# 交给 norm_dword 的 $(( )) 就是 "arithmetic syntax error: invalid arithmetic
# operator"（Wave 2B 真机实测，dpi-logpixels 因此判 FAIL 并让 --apply 退出 1）。
reg_query_value() {
    _pfx=$1
    _key=$2
    _val=$3
    WINEPREFIX=$_pfx WINEDEBUG=-all "$WINE_BIN" reg query "$_key" /v "$_val" 2>/dev/null \
        | tr -d '\r' \
        | awk 'NF>=3 {v=$NF} END {if (v!="") print v}'
}

reg_query_value_last() {
    _pfx=$1
    _key=$2
    _val=$3
    WINEPREFIX=$_pfx WINEDEBUG=-all "$WINE_BIN" reg query "$_key" /v "$_val" 2>/dev/null \
        | tr -d '\r' | sed -n 's/^[[:space:]]*'"$_val"'[[:space:]]\{1,\}[A-Z_]*[[:space:]]\{1,\}//p' \
        | tail -n 1
}

# 把 0x90 / 144 统一成十进制
#
# 第二道防线：即使调用方忘了先去 CR（或从别的来源拼进来带 \r\n 的值），
# 这里也一定把 CR/LF 剥干净再做算术。
norm_dword() {
    _raw=$(printf '%s' "${1:-}" | tr -d '\r\n')
    case $_raw in
        '') printf '' ;;
        0x*|0X*) printf '%d' "$(( _raw ))" ;;
        *[!0-9]*) printf '%s' "$_raw" ;;
        *) printf '%s' "$_raw" ;;
    esac
}

reg_delete_value() {
    _pfx=$1
    _key=$2
    _val=$3
    if [ "$DRY_RUN" = 1 ]; then
        log "  [dry-run] reg delete \"$_key\" /v \"$_val\""
        return 0
    fi
    WINEPREFIX=$_pfx WINEDEBUG=-all "$WINE_BIN" reg delete "$_key" /v "$_val" /f \
        >/dev/null 2>&1 || true
    return 0
}

# 从渲染后的 .reg 里抽出 (key, value) 对，用于精确回滚
list_reg_pairs() {
    awk '
        /^[[:space:]]*;/ { next }
        /^\[/ {
            key = $0
            sub(/^\[/, "", key)
            sub(/\][[:space:]]*$/, "", key)
            next
        }
        /^[[:space:]]*"/ {
            line = $0
            name = line
            sub(/^[[:space:]]*"/, "", name)
            sub(/".*$/, "", name)
            if (name != "" && key != "") printf "%s\t%s\n", key, name
        }
    ' "$1"
}

# =============================================================================
# 备份与状态文件
# =============================================================================
backup_dir_for() {
    printf '%s/%s/backup/%s' "$1" "$MARKER_DIR" "$STAMP"
}

backup_registry() {
    _pfx=$1
    _bd=$(backup_dir_for "$_pfx")
    if [ "$DRY_RUN" = 1 ]; then
        log "  [dry-run] 备份注册表到 $_bd"
        return 0
    fi
    mkdir -p "$_bd" || { err "无法创建备份目录 $_bd"; return 1; }
    _n=0
    for _f in system.reg user.reg userdef.reg; do
        if [ -f "$_pfx/$_f" ]; then
            cp -p "$_pfx/$_f" "$_bd/$_f" || return 1
            _n=$((_n + 1))
        fi
    done
    if have sha256sum && [ "$_n" -gt 0 ]; then
        ( cd "$_bd" && sha256sum ./*.reg > manifest.sha256 2>/dev/null ) || true
    fi
    info "已备份 $_n 个注册表文件 -> $_bd"
    return 0
}

state_get() {
    _pfx=$1
    _key=$2
    _sf=$_pfx/$MARKER_DIR/state
    [ -f "$_sf" ] || { printf ''; return 0; }
    sed -n "s/^$_key=//p" "$_sf" | tail -n 1
}

write_state() {
    _pfx=$1
    _bd=$2
    if [ "$DRY_RUN" = 1 ]; then
        log "  [dry-run] 写状态文件 $_pfx/$MARKER_DIR/state"
        return 0
    fi
    mkdir -p "$_pfx/$MARKER_DIR" || return 1
    {
        printf 'schema=%s\n' "$SCHEMA"
        printf 'tool=%s\n' "$PROG"
        printf 'version=%s\n' "$VERSION"
        printf 'applied_at=%s\n' "$(date -Iseconds 2>/dev/null || date)"
        printf 'prefix=%s\n' "$_pfx"
        printf 'dpi=%s\n' "$DPI"
        printf 'font_sans=%s\n' "$FONT_SANS"
        printf 'font_serif=%s\n' "$FONT_SERIF"
        printf 'font_tc=%s\n' "$FONT_TC"
        printf 'font_jp=%s\n' "$FONT_JP"
        printf 'font_kr=%s\n' "$FONT_KR"
        printf 'backup_dir=%s\n' "$_bd"
        printf 'prefix_created=%s\n' "$PREFIX_CREATED"
        printf 'launcher=%s\n' "$LAUNCHER_DST"
        printf 'bin_dir=%s\n' "$BIN_DIR"
        printf 'rendered_cjk_sha256=%s\n' "$(sha256_of "$RENDER_DIR/cjk-fonts.reg")"
        printf 'rendered_hidpi_sha256=%s\n' "$(sha256_of "$RENDER_DIR/hidpi.reg")"
        printf 'rendered_audio_sha256=%s\n' "$(sha256_of "$RENDER_DIR/audio-pulse.reg")"
    } > "$_pfx/$MARKER_DIR/state" || { err "写状态文件失败"; return 1; }
    return 0
}

sha256_of() {
    if [ -f "${1:-}" ] && have sha256sum; then
        sha256sum "$1" 2>/dev/null | awk '{print $1}'
    else
        printf ''
    fi
}

# =============================================================================
# 启动器安装
# =============================================================================
LAUNCHER_DST=""
install_launcher() {
    if [ "$NO_LAUNCHER" = 1 ]; then
        info "跳过启动器安装（--no-launcher）"
        return 0
    fi
    if [ ! -f "$LAUNCHER_SRC" ]; then
        err "启动器源缺失: $LAUNCHER_SRC"
        return 1
    fi
    LAUNCHER_DST=$BIN_DIR/wine-u2604
    if [ -f "$LAUNCHER_DST" ] && cmp -s "$LAUNCHER_SRC" "$LAUNCHER_DST"; then
        info "启动器已是最新: $LAUNCHER_DST"
        return 0
    fi
    if [ "$DRY_RUN" = 1 ]; then
        log "  [dry-run] 安装启动器 $LAUNCHER_SRC -> $LAUNCHER_DST"
        return 0
    fi
    mkdir -p "$BIN_DIR" || { err "无法创建 $BIN_DIR"; return 1; }
    if [ -f "$LAUNCHER_DST" ]; then
        cp -p "$LAUNCHER_DST" "$LAUNCHER_DST.bak.$STAMP" || return 1
        info "旧启动器已备份: $LAUNCHER_DST.bak.$STAMP"
    fi
    cp "$LAUNCHER_SRC" "$LAUNCHER_DST.tmp.$$" || return 1
    chmod 0755 "$LAUNCHER_DST.tmp.$$" || return 1
    mv "$LAUNCHER_DST.tmp.$$" "$LAUNCHER_DST" || return 1
    CHANGED=1
    info "启动器已安装: $LAUNCHER_DST"
    return 0
}

# =============================================================================
# 动作: --render-reg
# =============================================================================
do_render() {
    log "== $PROG $VERSION : render-reg =="
    log "  dpi=$DPI sans=$FONT_SANS serif=$FONT_SERIF"
    render_all "$OUT_DIR" || die 4 "渲染失败"
    for _f in cjk-fonts.reg hidpi.reg audio-pulse.reg; do
        printf '  %-18s %s\n' "$_f" "$OUT_DIR/$_f"
    done
    validate_reg "$OUT_DIR/cjk-fonts.reg" "$OUT_DIR/hidpi.reg" "$OUT_DIR/audio-pulse.reg"
    [ "$FAIL_N" -eq 0 ] || exit 1
    exit 0
}

# =============================================================================
# 动作: --apply
# =============================================================================
do_apply() {
    log "== $PROG $VERSION : apply =="
    log "  prefix = $PREFIX"
    log "  dpi    = $DPI"
    log "  dry-run= $DRY_RUN  stage= $STAGE_ONLY"

    guard_prefix

    # 1) 模板存在性 + 渲染 + 语法校验
    RENDER_DIR=$WORKDIR/reg
    render_all "$RENDER_DIR" || die 4 "模板渲染失败（检查 --reg-dir）"
    validate_reg "$RENDER_DIR/cjk-fonts.reg" "$RENDER_DIR/hidpi.reg" "$RENDER_DIR/audio-pulse.reg"
    [ "$FAIL_N" -eq 0 ] || die 1 "渲染后的 .reg 未通过语法校验，已中止（未改动任何文件）"

    # 2) wine 可用性
    detect_wine
    if [ "$WINE_AVAILABLE" = 0 ]; then
        if [ "$STAGE_ONLY" = 1 ] || [ "$DRY_RUN" = 1 ]; then
            emit SKIP wine "无 wine（stage/dry-run 模式），注册表导入将延后到 Wave 2B"
        else
            die 4 "未找到 wine（Hangover 11.16）。离线预置请加 --stage"
        fi
    else
        _wv=$(WINEDEBUG=-all "$WINE_BIN" --version 2>/dev/null || printf 'unknown')
        emit PASS wine "$_wv @ $WINE_BIN"
    fi

    # 3) 前缀
    if [ -f "$PREFIX/system.reg" ]; then
        emit PASS prefix "已初始化 $PREFIX"
    elif [ "$WINE_AVAILABLE" = 1 ] && [ "$DRY_RUN" = 0 ] && [ "$STAGE_ONLY" = 0 ]; then
        create_prefix "$PREFIX" || die 4 "前缀创建失败"
        emit PASS prefix "已创建 $PREFIX"
    else
        # stage / dry-run / 无 wine：只落目录骨架 + 状态文件，注册表延后到上机
        if [ "$DRY_RUN" = 0 ] && [ ! -d "$PREFIX" ]; then
            mkdir -p "$PREFIX" || die 4 "无法创建前缀目录 $PREFIX"
            PREFIX_CREATED=1
        fi
        emit SKIP prefix "前缀未初始化（stage/dry-run/无 wine），Wave 2B 首次 --apply 时 wineboot"
    fi

    # 4) 备份
    if [ -f "$PREFIX/user.reg" ]; then
        BACKUP_DIR=$(backup_dir_for "$PREFIX")
        backup_registry "$PREFIX" || die 4 "备份失败，已中止（未改动注册表）"
        emit PASS backup "$BACKUP_DIR"
    else
        BACKUP_DIR=$(backup_dir_for "$PREFIX")
        info "前缀尚无 user.reg，跳过备份（首次创建）"
    fi

    # 5) 导入三个 .reg
    if [ "$WINE_AVAILABLE" = 1 ] && [ "$STAGE_ONLY" = 0 ]; then
        _skip=0
        if [ "$FORCE" != 1 ] && [ -f "$PREFIX/$MARKER_DIR/state" ]; then
            if [ "$(state_get "$PREFIX" rendered_hidpi_sha256)" = "$(sha256_of "$RENDER_DIR/hidpi.reg")" ] \
               && [ "$(state_get "$PREFIX" dpi)" = "$DPI" ]; then
                info "状态文件显示同一套配置已应用，跳过重复导入（--force 可强制）"
                _skip=1
            fi
        fi
        if [ "$_skip" = 0 ]; then
            for _r in cjk-fonts hidpi audio-pulse; do
                reg_import "$PREFIX" "$RENDER_DIR/$_r.reg" || die 4 "导入 $_r.reg 失败"
                emit PASS "reg-import/$_r" "已导入"
            done
            CHANGED=1
        fi
    else
        emit SKIP "reg-import" "无 wine 或 stage 模式，注册表延后（渲染产物在 $RENDER_DIR）"
    fi

    # 6) syswow64 补齐（opt-in，针对 Hangover 已知缺陷）
    if [ "$FIX_SYSWOW64" = 1 ] && [ -d "$PREFIX/drive_c" ]; then
        fix_syswow64 "$PREFIX" || warn "syswow64 补齐未完成"
    fi

    # 7) 启动器
    install_launcher || die 4 "启动器安装失败"

    # 8) 状态文件
    if [ -d "$PREFIX" ]; then
        write_state "$PREFIX" "$BACKUP_DIR" || die 4 "写状态文件失败"
    fi

    # 9) 应用后即时校验（动态部分）
    if [ "$WINE_AVAILABLE" = 1 ] && [ "$STAGE_ONLY" = 0 ] && [ "$DRY_RUN" = 0 ]; then
        check_dynamic || true
    fi

    log ""
    log "-- apply 汇总: PASS=$PASS_N FAIL=$FAIL_N SKIP=$SKIP_N WARN=$WARN_N changed=$CHANGED"
    [ "$FAIL_N" -eq 0 ] || exit 1
    exit 0
}

# =============================================================================
# 动态校验（需要 wine + 已存在的目标前缀）
# =============================================================================
check_dynamic() {
    _pfx=$PREFIX
    if [ ! -f "$_pfx/user.reg" ]; then
        emit SKIP dyn-registry "前缀无 user.reg"
        return 0
    fi

    # DPI
    _got=$(norm_dword "$(reg_query_value "$_pfx" 'HKCU\Control Panel\Desktop' LogPixels)")
    if [ "$_got" = "$DPI" ]; then
        emit PASS dpi-logpixels "LogPixels=$_got"
    else
        emit FAIL dpi-logpixels "期望 $DPI，实际 '${_got}'"
    fi

    # 字体替换
    _got=$(reg_query_value_last "$_pfx" 'HKCU\Software\Wine\Fonts\Replacements' 'Microsoft YaHei')
    case $_got in
        *"$FONT_SANS"*) emit PASS font-replace "Microsoft YaHei -> $_got" ;;
        '')             emit FAIL font-replace "Replacements 键缺失" ;;
        *)              emit FAIL font-replace "期望 $FONT_SANS，实际 '$_got'" ;;
    esac

    # 音频驱动
    _got=$(reg_query_value_last "$_pfx" 'HKCU\Software\Wine\Drivers' Audio)
    if [ "$_got" = "pulse" ]; then
        emit PASS audio-driver "Audio=pulse"
    else
        emit FAIL audio-driver "期望 pulse，实际 '${_got}'"
    fi

    # 残留进程
    prefix_pids "$_pfx" > "$WORKDIR/leftover.txt" 2>/dev/null || true
    if [ -s "$WORKDIR/leftover.txt" ]; then
        emit WARN leftovers "$(tr '\n' ' ' < "$WORKDIR/leftover.txt")"
    else
        emit PASS leftovers "无残留 wine 进程"
    fi
    return 0
}

# =============================================================================
# 动作: --check
# =============================================================================
check_static() {
    # 模板
    _miss=0
    for _f in "$REG_CJK" "$REG_HIDPI" "$REG_AUDIO" "$LAUNCHER_SRC"; do
        [ -f "$_f" ] || { err "缺失: $_f"; _miss=$((_miss + 1)); }
    done
    if [ "$_miss" -eq 0 ]; then
        emit PASS files "3 个 .reg 模板 + wine-u2604 均在位"
    else
        emit FAIL files "$_miss 个必需文件缺失"
        return 1
    fi

    # 渲染 + 语法
    RENDER_DIR=$WORKDIR/reg
    if render_all "$RENDER_DIR"; then
        emit PASS render "渲染到 $RENDER_DIR"
    else
        emit FAIL render "渲染失败"
        return 1
    fi
    validate_reg "$RENDER_DIR/cjk-fonts.reg" "$RENDER_DIR/hidpi.reg" "$RENDER_DIR/audio-pulse.reg"

    # 字体（fontconfig 层）
    if have fc-match; then
        for _f in "$FONT_SANS" "$FONT_SERIF"; do
            _m=$(fc-match -f '%{family[0]}' "$_f" 2>/dev/null || printf '')
            case $_m in
                *CJK*) emit PASS "font/$_f" "fontconfig -> $_m" ;;
                '')    emit FAIL "font/$_f" "fc-match 无输出（未安装 fonts-noto-cjk？）" ;;
                *)     emit FAIL "font/$_f" "fontconfig -> $_m（不是 CJK 字体）" ;;
            esac
        done
    else
        emit SKIP font "无 fc-match（fontconfig 不可用）"
    fi

    # 启动器
    if [ "$NO_LAUNCHER" = 1 ]; then
        emit SKIP launcher "已指定 --no-launcher"
    else
        _dst=$BIN_DIR/wine-u2604
        _applied=""
        [ -f "$PREFIX/$MARKER_DIR/state" ] && _applied=1
        if [ -x "$_dst" ] && cmp -s "$LAUNCHER_SRC" "$_dst"; then
            emit PASS launcher "$_dst（与源一致）"
        elif [ -x "$_dst" ]; then
            emit WARN launcher "$_dst 存在但与源不一致（重跑 --apply 可同步）"
        elif [ -n "$_applied" ]; then
            emit FAIL launcher "$_dst 未安装（状态文件显示已 --apply，应装未装）"
        else
            emit WARN launcher "$_dst 未安装（尚未 --apply，属预期）"
        fi
    fi

    # 前缀状态
    if [ -d "$PREFIX" ]; then
        if [ -f "$PREFIX/$MARKER_DIR/state" ]; then
            emit PASS prefix-state "已应用（dpi=$(state_get "$PREFIX" dpi)）"
        else
            emit WARN prefix-state "$PREFIX 存在但无本工具状态（--apply 会先备份）"
        fi
    else
        emit SKIP prefix-state "$PREFIX 尚不存在（首次 --apply 创建）"
    fi
    return 0
}

do_check() {
    log "== $PROG $VERSION : check =="
    log "  prefix = $PREFIX   dpi = $DPI"
    check_static
    detect_wine
    if [ "$WINE_AVAILABLE" = 1 ]; then
        emit PASS wine "$(WINEDEBUG=-all "$WINE_BIN" --version 2>/dev/null || printf unknown) @ $WINE_BIN"
        check_dynamic
    else
        emit SKIP wine "本机无 wine（PC 侧预检模式），动态项跳过"
    fi
    log ""
    log "-- check 汇总: PASS=$PASS_N FAIL=$FAIL_N SKIP=$SKIP_N WARN=$WARN_N"
    [ "$FAIL_N" -eq 0 ] || exit 1
    exit 0
}

# =============================================================================
# 动作: --rollback
# =============================================================================
do_rollback() {
    log "== $PROG $VERSION : rollback =="
    log "  prefix = $PREFIX"
    detect_wine

    if [ ! -d "$PREFIX" ]; then
        emit SKIP prefix "$PREFIX 不存在（前缀本体无需回滚）"
        _launcher=$BIN_DIR/wine-u2604
    else
        _bd=$(state_get "$PREFIX" backup_dir)
        _created=$(state_get "$PREFIX" prefix_created)
        _launcher=$(state_get "$PREFIX" launcher)
    fi
    [ -n "$_launcher" ] || _launcher=$BIN_DIR/wine-u2604

    # 1) 先停该前缀的 wine 进程（作用域精确）
    if [ "$WINE_AVAILABLE" = 1 ] && [ "$DRY_RUN" = 0 ] && [ -d "$PREFIX" ]; then
        stop_prefix_procs "$PREFIX"
        emit PASS stop-prefix "已按前缀作用域停止 wine 进程"
    else
        emit SKIP stop-prefix "无 wine 或 dry-run"
    fi

    # 2) 注册表：默认按键级删除；--restore-reg 则整体还原备份
    if [ "$RESTORE_REG" = 1 ]; then
        if [ -n "$_bd" ] && [ -d "$_bd" ]; then
            if [ "$DRY_RUN" = 1 ]; then
                log "  [dry-run] 从 $_bd 还原 system.reg/user.reg"
            else
                _ok=0
                for _f in system.reg user.reg userdef.reg; do
                    if [ -f "$_bd/$_f" ]; then
                        cp -p "$_bd/$_f" "$PREFIX/$_f" && _ok=$((_ok + 1))
                    fi
                done
                emit PASS restore-reg "已还原 $_ok 个注册表文件"
            fi
        else
            emit FAIL restore-reg "备份目录不存在: ${_bd:-<空>}"
        fi
    elif [ -d "$PREFIX" ]; then
        if [ "$WINE_AVAILABLE" = 1 ] && [ -f "$PREFIX/user.reg" ]; then
            _pairs=$WORKDIR/rollback-pairs.txt
            : > "$_pairs"
            for _r in cjk-fonts hidpi audio-pulse; do
                _src=$REG_DIR/$_r.reg
                [ -f "$_src" ] || continue
                _rend=$WORKDIR/rollback-$_r.reg
                render_one "$_src" "$_rend" 2>/dev/null || continue
                list_reg_pairs "$_rend" >> "$_pairs"
            done
            _n=0
            while IFS='	' read -r _key _val; do
                [ -n "${_key:-}" ] || continue
                [ -n "${_val:-}" ] || continue
                reg_delete_value "$PREFIX" "$_key" "$_val"
                _n=$((_n + 1))
            done < "$_pairs"
            emit PASS unreg "已按键级删除 $_n 个注册表值"
        else
            emit SKIP unreg "无 wine，跳过注册表回滚"
        fi
    fi

    # 3) 启动器
    if [ -f "$_launcher" ]; then
        _bak=$(ls -1 "$_launcher".bak.* 2>/dev/null | sort | tail -n 1)
        if [ "$DRY_RUN" = 1 ]; then
            log "  [dry-run] 移除启动器 $_launcher（备份 ${_bak:-无}）"
        elif [ -n "$_bak" ] && [ -f "$_bak" ]; then
            cp -p "$_bak" "$_launcher" && emit PASS launcher "已从 $_bak 还原"
        else
            rm -f "$_launcher" && emit PASS launcher "已移除 $_launcher"
        fi
    else
        emit SKIP launcher "启动器不在 $_launcher"
    fi

    # 4) 前缀本体
    if [ "$PURGE_PREFIX" = 1 ] && [ -d "$PREFIX" ]; then
        if [ "$_created" = "1" ]; then
            if [ "$DRY_RUN" = 1 ]; then
                log "  [dry-run] rm -rf $PREFIX"
            else
                case $PREFIX in
                    ''|/) die 3 "拒绝删除异常前缀路径: '$PREFIX'" ;;
                esac
                rm -rf "$PREFIX" && emit PASS purge-prefix "已删除本工具创建的前缀"
                log ""
                log "-- rollback 汇总: PASS=$PASS_N FAIL=$FAIL_N SKIP=$SKIP_N WARN=$WARN_N"
                [ "$FAIL_N" -eq 0 ] || exit 1
                exit 0
            fi
        else
            emit WARN purge-prefix "状态文件未记录 prefix_created=1，拒绝删除 $PREFIX"
        fi
    fi

    # 5) 清标记
    if [ -d "$PREFIX/$MARKER_DIR" ]; then
        if [ "$DRY_RUN" = 1 ]; then
            log "  [dry-run] 清理 $PREFIX/$MARKER_DIR"
        else
            rm -rf "${PREFIX:?}/$MARKER_DIR"
            emit PASS marker "已清理状态目录"
        fi
    fi

    log ""
    log "-- rollback 汇总: PASS=$PASS_N FAIL=$FAIL_N SKIP=$SKIP_N WARN=$WARN_N"
    [ "$FAIL_N" -eq 0 ] || exit 1
    exit 0
}

# =============================================================================
# 主分发
# =============================================================================
case $ACTION in
    render)   do_render ;;
    apply)    do_apply ;;
    rollback) do_rollback ;;
    check)    do_check ;;
    *) die 2 "内部错误: 未知动作 $ACTION" ;;
esac
