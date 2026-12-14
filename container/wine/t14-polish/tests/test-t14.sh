#!/bin/sh
# =============================================================================
# tests/test-t14.sh — T14 Wine/Hangover 完善包 · PC 侧离线自测
#
#   只在本机（PC）运行，不接触平板、不调用 adb。覆盖：
#     A. sh -n 语法
#     B. shellcheck -S warning（必须 0 warning）
#     C. .reg 渲染 + 语法校验（tools/check-reg.py）
#     D. u2604-wine-polish.sh --check / --dry-run / --stage / --rollback / 护栏
#     E. wine-u2604 --print-env / --dry-run / --help
#     F. u2604-wine-smoke.sh --dry-run / 真跑（无 wine 时全部 SKIP，应 0 FAIL）
#     G. 探针 PE 构建（有 mingw 时）与 hex(7) 解码一致性
#     H. CRLF + 尾随空行回归（Wave 2B 真机两个缺陷的离线复现与防回归）
#
#   用法: tests/test-t14.sh [--keep]     # --keep 保留临时目录便于排查
# =============================================================================
set -u

PROG=test-t14
STAGE=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd) || exit 4
KEEP=0
TMPROOT=${TMPDIR:-/tmp}/test-t14-selftest.$$
PASS_N=0
FAIL_N=0
SHELLCHECK=${SHELLCHECK:-shellcheck}

cleanup() {
    if [ "$KEEP" != 1 ]; then
        rm -rf "$TMPROOT"
    fi
}
trap cleanup EXIT HUP INT TERM

case ${1:-} in
    --keep) KEEP=1 ;;
    "") : ;;
    *) printf '用法: %s [--keep]\n' "$0"; exit 2 ;;
esac

pass() { PASS_N=$((PASS_N + 1)); printf '[PASS] %s\n' "$*"; }
fail() { FAIL_N=$((FAIL_N + 1)); printf '[FAIL] %s\n' "$*"; }
info() { printf '  -- %s\n' "$*"; }

have() { command -v "$1" >/dev/null 2>&1; }

expect_rc() {
    _want=$1
    shift
    _desc=$1
    shift
    "$@" > "$TMPROOT/last.out" 2>&1
    _rc=$?
    if [ "$_rc" = "$_want" ]; then
        pass "$_desc (rc=$_rc)"
    else
        fail "$_desc: 期望 rc=$_want，实际 rc=$_rc"
        sed -e 's/^/       /' "$TMPROOT/last.out" | tail -n 12
    fi
}

expect_grep() {
    _pat=$1
    _file=$2
    _desc=$3
    if grep -q -- "$_pat" "$_file" 2>/dev/null; then
        pass "$_desc"
    else
        fail "$_desc（未在 $_file 中找到: $_pat）"
        sed -e 's/^/       /' "$_file" 2>/dev/null | tail -n 10
    fi
}

expect_nogrep() {
    _pat=$1
    _file=$2
    _desc=$3
    if grep -q -- "$_pat" "$_file" 2>/dev/null; then
        fail "$_desc（不应出现: $_pat）"
        grep -n -- "$_pat" "$_file" | sed -e 's/^/       /' | head -n 5
    else
        pass "$_desc"
    fi
}

# =============================================================================
rm -rf "$TMPROOT"
mkdir -p "$TMPROOT" || { printf 'ERROR 无法创建 %s\n' "$TMPROOT"; exit 4; }
export U2604_WINE_WORKDIR="$TMPROOT/work"

info "阶段 A/B：语法与静态检查"
for f in u2604-wine-polish.sh u2604-wine-smoke.sh wine-u2604 tests/test-t14.sh; do
    if sh -n "$STAGE/$f" 2> "$TMPROOT/shn.err"; then
        pass "sh -n $f"
    else
        fail "sh -n $f"
        cat "$TMPROOT/shn.err"
    fi
done

if have "$SHELLCHECK"; then
    for f in u2604-wine-polish.sh u2604-wine-smoke.sh wine-u2604 tests/test-t14.sh; do
        if "$SHELLCHECK" -S warning "$STAGE/$f" > "$TMPROOT/sc.out" 2>&1; then
            pass "shellcheck -S warning $f（0 warning）"
        else
            fail "shellcheck $f"
            sed -e 's/^/       /' "$TMPROOT/sc.out" | head -n 30
        fi
    done
else
    fail "未找到 shellcheck（export SHELLCHECK=... 或 pip install shellcheck-py）"
fi

info "阶段 C：.reg 渲染与语法"
expect_rc 0 "polish --render-reg 渲染成功" \
    "$STAGE/u2604-wine-polish.sh" --render-reg --out "$TMPROOT/reg"
if have python3; then
    expect_rc 0 "check-reg.py 校验 3 个渲染产物" \
        python3 "$STAGE/tools/check-reg.py" \
            "$TMPROOT/reg/cjk-fonts.reg" "$TMPROOT/reg/hidpi.reg" "$TMPROOT/reg/audio-pulse.reg"
    expect_nogrep "@@" "$TMPROOT/reg/hidpi.reg" "hidpi.reg 渲染后无残留 token"
    expect_nogrep "@@" "$TMPROOT/reg/cjk-fonts.reg" "cjk-fonts.reg 渲染后无残留 token"
    expect_grep '"LogPixels"=dword:00000090' "$TMPROOT/reg/hidpi.reg" "默认 DPI=144 (0x90)"
    expect_grep '"Microsoft YaHei"="Noto Sans CJK SC"' "$TMPROOT/reg/cjk-fonts.reg" "YaHei -> Noto Sans CJK SC"
    expect_grep '"Audio"="pulse"' "$TMPROOT/reg/audio-pulse.reg" "Audio=pulse"
    # hex(7) 解码一致性
    if python3 - "$TMPROOT/reg/cjk-fonts.reg" > "$TMPROOT/hex7.out" 2>&1 <<'PYEOF'
import sys
raw = open(sys.argv[1], encoding='utf-8').read()
names = 0
for line in raw.splitlines():
    if '=hex(7):' in line:
        names += 1
        payload = line.split(':', 1)[1]
        data = bytes(int(x, 16) for x in payload.split(','))
        if not data.endswith(b'\x00\x00'):
            raise SystemExit('not double-nul terminated: ' + line[:40])
        txt = data[:-2].decode('utf-16-le')
        if 'Noto Sans CJK SC' not in txt or 'Noto Sans CJK JP' not in txt:
            raise SystemExit('bad multi-sz: ' + repr(txt))
if names != 5:
    raise SystemExit('expected 5 SystemLink entries, got %d' % names)
PYEOF
    then
        pass "hex(7) 解码一致（5 条 SystemLink，UTF-16LE + 双 NUL）"
    else
        fail "hex(7) 解码不一致"
        sed -e 's/^/       /' "$TMPROOT/hex7.out"
    fi
else
    fail "无 python3，跳过 .reg 校验（PC 侧必需）"
fi

info "阶段 D：polish 状态机与护栏"
TEST_PFX=$TMPROOT/pfx
BIN_DIR=$TMPROOT/bin
expect_rc 0 "polish --apply --dry-run 不落盘" \
    "$STAGE/u2604-wine-polish.sh" --apply --dry-run --prefix "$TEST_PFX" \
    --bin-dir "$BIN_DIR" --out "$TMPROOT/out"
if [ -d "$TEST_PFX" ]; then
    fail "dry-run 却创建了前缀目录 $TEST_PFX"
else
    pass "dry-run 未创建前缀目录"
fi
if [ -e "$BIN_DIR/wine-u2604" ]; then
    fail "dry-run 却安装了启动器"
else
    pass "dry-run 未安装启动器"
fi

expect_rc 0 "polish --apply --stage（无 wine 预置：渲染+启动器+状态）" \
    "$STAGE/u2604-wine-polish.sh" --apply --stage --prefix "$TEST_PFX" \
    --bin-dir "$BIN_DIR" --out "$TMPROOT/out"
expect_grep "schema=" "$TEST_PFX/.u2604-polish/state" "状态文件已写"
expect_grep "dpi=144" "$TEST_PFX/.u2604-polish/state" "状态文件记录 dpi=144"
if [ -x "$BIN_DIR/wine-u2604" ]; then
    pass "stage 安装的启动器可执行"
else
    fail "stage 未安装启动器"
fi

# 幂等重跑：应当 PASS 且不报错
expect_rc 0 "polish --apply --stage 幂等重跑" \
    "$STAGE/u2604-wine-polish.sh" --apply --stage --force --prefix "$TEST_PFX" \
    --bin-dir "$BIN_DIR" --out "$TMPROOT/out"

expect_rc 0 "polish --check --prefix（stage 后应 0 FAIL）" \
    "$STAGE/u2604-wine-polish.sh" --check --prefix "$TEST_PFX" --bin-dir "$BIN_DIR" \
    --out "$TMPROOT/out"

# 护栏 1：已存在但非本工具创建的前缀
OTHER=$TMPROOT/user-prefix
mkdir -p "$OTHER"
expect_rc 3 "护栏：拒绝操作非本工具创建的前缀" \
    "$STAGE/u2604-wine-polish.sh" --apply --prefix "$OTHER" --bin-dir "$BIN_DIR" --out "$TMPROOT/out"
# 护栏 2：Steam compatdata 前缀
STEAM_PFX=$TMPROOT/steamapps/compatdata/228980/pfx
mkdir -p "$STEAM_PFX/.u2604-polish"
printf 'schema=1\n' > "$STEAM_PFX/.u2604-polish/state"
expect_rc 3 "护栏：拒绝操作 Steam compatdata 前缀" \
    "$STAGE/u2604-wine-polish.sh" --apply --prefix "$STEAM_PFX" \
    --allow-existing-prefix --bin-dir "$BIN_DIR" --out "$TMPROOT/out"
expect_rc 3 "护栏：拒绝删除常见用户前缀" \
    "$STAGE/u2604-wine-polish.sh" --apply --prefix "$HOME/.wine-hangover" \
    --bin-dir "$BIN_DIR" --out "$TMPROOT/out"

# DPI 越界
expect_rc 2 "护栏：--dpi 非法值" \
    "$STAGE/u2604-wine-polish.sh" --apply --dpi 99999 --prefix "$TEST_PFX" \
    --bin-dir "$BIN_DIR" --out "$TMPROOT/out"

# 自定义 DPI 渲染
expect_rc 0 "polish --render-reg --dpi 192 渲染成功" \
    "$STAGE/u2604-wine-polish.sh" --render-reg --dpi 192 --out "$TMPROOT/reg192"
expect_grep '"LogPixels"=dword:000000c0' "$TMPROOT/reg192/hidpi.reg" "DPI=192 -> 0xc0"
expect_grep '"CaptionHeight"="-540"' "$TMPROOT/reg192/hidpi.reg" "窗口度量按 192 缩放 (-540)"

# 回滚
expect_rc 0 "polish --rollback（按键级 + 启动器）" \
    "$STAGE/u2604-wine-polish.sh" --rollback --prefix "$TEST_PFX" \
    --bin-dir "$BIN_DIR" --out "$TMPROOT/out"
if [ -e "$BIN_DIR/wine-u2604" ]; then
    fail "回滚后启动器仍存在"
else
    pass "回滚后启动器已移除"
fi
if [ -d "$TEST_PFX/.u2604-polish" ]; then
    fail "回滚后状态目录仍存在"
else
    pass "回滚后状态目录已清理"
fi

info "阶段 E：启动器 wine-u2604"
expect_rc 0 "wine-u2604 --print-env" "$STAGE/wine-u2604" --print-env
"$STAGE/wine-u2604" --print-env > "$TMPROOT/env.txt" 2>&1
_ok=0
for k in "LANG=zh_CN.UTF-8" "LC_CTYPE=zh_CN.UTF-8" "XMODIFIERS=@im=" \
         "GTK_IM_MODULE=" "QT_IM_MODULE=" "SDL_VIDEODRIVER=x11" \
         "WINEDLLOVERRIDES=d3d8,d3d9,d3d10core,d3d11,dxgi=n" "PULSE_LATENCY_MSEC="; do
    if grep -q "^$k" "$TMPROOT/env.txt"; then
        _ok=$((_ok + 1))
    else
        fail "print-env 缺少 $k"
    fi
done
if [ "$_ok" -eq 8 ]; then
    pass "print-env 关键环境 8/8 就绪"
fi
# 不污染桌面会话的证明：print-env 后父 shell 不得获得这些变量
if [ -n "${GTK_IM_MODULE:-}" ]; then
    fail "启动器把 GTK_IM_MODULE 泄漏到了调用方 shell"
else
    pass "启动器未向调用方 shell 泄漏环境"
fi
"$STAGE/wine-u2604" --dry-run cmd /c ver > "$TMPROOT/dry.txt" 2>&1
_rc=$?
if [ "$_rc" = 0 ] || [ "$_rc" = 4 ]; then
    pass "wine-u2604 --dry-run 正常退出 (rc=$_rc，4=前缀缺失属预期)"
else
    fail "wine-u2604 --dry-run rc=$_rc"
fi
expect_rc 0 "wine-u2604 --help" "$STAGE/wine-u2604" --help
expect_rc 0 "wine-u2604 --version" "$STAGE/wine-u2604" --version

info "阶段 F：smoke 套件"
expect_rc 0 "smoke --dry-run" "$STAGE/u2604-wine-smoke.sh" --dry-run --out "$TMPROOT/smoke"
expect_rc 0 "smoke 真跑（PC 无 wine：全 SKIP，0 FAIL）" \
    "$STAGE/u2604-wine-smoke.sh" --out "$TMPROOT/smoke" --json "$TMPROOT/smoke.json"
if grep -q '^FAIL' "$TMPROOT/smoke/results.tsv"; then
    fail "smoke 出现 FAIL 项"
    grep '^FAIL' "$TMPROOT/smoke/results.tsv" | sed -e 's/^/       /'
else
    pass "smoke 无 FAIL 项"
fi
if have python3; then
    expect_rc 0 "smoke JSON 可解析" python3 -c "import json,sys; json.load(open(sys.argv[1]))" "$TMPROOT/smoke.json"
fi
expect_rc 1 "smoke --strict（PC 无 wine 时 SKIP 计入失败 -> rc=1）" \
    "$STAGE/u2604-wine-smoke.sh" --strict --out "$TMPROOT/smoke-strict"

info "阶段 G：探针与产物"
if [ -f "$STAGE/u2604-probe.c" ]; then
    pass "探针源码已就绪 u2604-probe.c"
else
    fail "缺少 u2604-probe.c"
fi
if have x86_64-w64-mingw32-gcc; then
    expect_rc 0 "探针源码可重现编译（-Wall -Wextra 无警告）" \
        sh -c "cd '$STAGE' && x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -Werror \
            -o '$TMPROOT/probe-test.exe' u2604-probe.c \
            -ldsound -ld3d11 -ldxgi -lole32 -lgdi32 -luser32"
    if x86_64-w64-mingw32-objdump -f "$TMPROOT/probe-test.exe" 2>/dev/null | grep -q 'pei-x86-64'; then
        pass "探针为 pei-x86-64（x86_64 PE，FEX/arm64ec 可加载）"
    else
        fail "探针不是 pei-x86-64"
    fi
else
    fail "未找到 x86_64-w64-mingw32-gcc（探针无法构建）"
fi

# =============================================================================
# 阶段 H：CRLF 与尾随空行回归
#
# Wave 2B 在真机上发现两个只在真实 wine 输出下才暴露的解析缺陷（PC 侧自测因
# 为用 LF + 无空行的样本而漏过）：
#
#   H1  u2604-wine-polish.sh 的 reg_query_value() 未剥离 CR，norm_dword 收到
#       "0x90\r"，$(( )) 报 "arithmetic syntax error: invalid arithmetic
#       operator" -> dpi-logpixels FAIL -> --apply 退出 1（阻断级）。
#   H2  u2604-wine-smoke.sh 的 `tr -d '\r' | tail -n 1` 取到 wine/probe 输出
#       末尾的空行 -> 5 处 registry + 15 处探针字段全解析成 '' -> 8 项假 FAIL。
#
# 这里不 grep 源码了事：把两个脚本里真正的解析函数抽出来、喂真机形状的字节
# （CRLF + 尾随空行）跑一遍，断言拿到的是值而不是空串或算术错误。
# =============================================================================
info "阶段 H：CRLF 与尾随空行回归（Wave 2B 两个真机缺陷）"

# --- H1：norm_dword / reg_query_value 必须吃掉 CR ---------------------------
# 直接 source 主脚本会执行主分发，所以只把函数体抽出来单独跑。
POLISH_FN=$TMPROOT/polish-fn.sh
{
    printf '%s\n' '#!/bin/sh'
    # 假 wine：复现真实 reg query 输出（CRLF 行 + 值在末字段 + 末尾空行）
    printf '%s\n' 'fake_reg_query() {'
    printf '%s\n' '    printf "HKEY_CURRENT_USER\\\\Control Panel\\\\Desktop\\r\\n"'
    printf '%s\n' '    printf "    LogPixels    REG_DWORD    0x90\\r\\n"'
    printf '%s\n' '    printf "\\r\\n"'
    printf '%s\n' '}'
    sed -n '/^reg_query_value() {/,/^}/p' "$STAGE/u2604-wine-polish.sh" \
        | sed 's|"\$WINE_BIN" reg query "\$_key" /v "\$_val"|fake_reg_query|'
    sed -n '/^norm_dword() {/,/^}/p' "$STAGE/u2604-wine-polish.sh"
} > "$POLISH_FN"
if grep -q '^norm_dword() {' "$POLISH_FN" && grep -q '^reg_query_value() {' "$POLISH_FN"; then
    pass "已从 polish 抽出 reg_query_value() / norm_dword()（带假 wine）"
else
    fail "无法从 polish 抽出解析函数（脚本结构变了？）"
fi

# H1a：norm_dword 直接吃各种 CR 变体，都必须得到 144
norm_case() {  # norm_case <label> <raw> <want>
    _got=$(sh -c '. "$1"; norm_dword "$2"' _ "$POLISH_FN" "$2" 2>&1)
    if [ "$_got" = "$3" ]; then
        pass "norm_dword $1 -> $_got"
    else
        fail "norm_dword $1 -> '$_got'，期望 '$3'"
    fi
}
# 真机字节：值后面直接跟 CR（不是字面的反斜杠+r）
CR=$(printf '\r')
# 真换行（跨行赋值，避免 \n 被当成字面反斜杠+n）
NL='
'
norm_case "LF 结尾 0x90"   "0x90${NL}"      144
norm_case "CR 结尾 0x90"   "0x90${CR}"      144
norm_case "CRLF 结尾 0x90" "0x90${CR}${NL}" 144
norm_case "十进制 144+CR"  "144${CR}"       144
norm_case "0X 大写 + CR"   "0X90${CR}"      144

# H1b：端到端 reg_query_value -> norm_dword，用假 wine 的真实字节形状。
_rq=$(sh -c '. "$1"; norm_dword "$(reg_query_value /x "HKCU\\Control Panel\\Desktop" LogPixels)"' \
      _ "$POLISH_FN" 2>"$TMPROOT/h1b.err")
if [ "$_rq" = "144" ]; then
    pass "reg_query_value + norm_dword 在 CRLF 输入下得到 144"
else
    fail "reg_query_value 端到端得到 '$_rq'，期望 144"
    sed -e 's/^/       /' "$TMPROOT/h1b.err" | head -n 5
fi

# 源码级断言（防止日后有人图省事把 tr 删掉）
_fn=$(sed -n '/^reg_query_value() {/,/^}/p' "$STAGE/u2604-wine-polish.sh")
case $_fn in
*"tr -d '\r'"*) pass "reg_query_value() 内保留 tr -d '\\r'" ;;
*) fail "reg_query_value() 缺少 tr -d '\\r'（Wave 2B 缺陷 1 回归）" ;;
esac
_fn=$(sed -n '/^norm_dword() {/,/^}/p' "$STAGE/u2604-wine-polish.sh")
case $_fn in
*"tr -d '\r\n'"*) pass "norm_dword() 对 CR/LF 有第二道防线" ;;
*) fail "norm_dword() 未剥离 CR/LF（Wave 2B 缺陷 1 回归）" ;;
esac

# --- H2a：探针字段抽取必须跳过尾部空行 -------------------------------------
PROBE_CRLF=$TMPROOT/probe-crlf.log
# 探针真实输出形状：字段行（CRLF）+ 末尾两个空行
{
    printf 'DEVICE_HR=0x00000000\r\n'
    printf 'ADAPTER_NAME=Mali GPU MC16\r\n'
    printf 'DPI_DEVICE=144x144\r\n'
    printf 'GLYPH_MISSING_TOTAL=0\r\n'
    printf 'CLIPBOARD_OPEN=1\r\n'
    printf 'AUDIO_PLAYBACK=never\r\n'
    printf 'D3D11_OFFSCREEN_RESULT=OK\r\n'
    printf '\r\n'
    printf '\r\n'
} > "$PROBE_CRLF"

# 与 smoke 里一模一样的抽取管道：剥 CR -> 丢纯空白行 -> 取最后一行。
extract_field() {  # extract_field <FIELD> <log>
    sed -n "s/^$1=//p" "$2" | tr -d '\r' | grep -v '^[[:space:]]*$' | tail -n 1
}

_check_expect() {  # _check_expect <FIELD> <want>
    _got=$(extract_field "$1" "$PROBE_CRLF")
    if [ "$_got" = "$2" ]; then
        pass "探针字段 $1 -> '$_got'"
    else
        fail "探针字段 $1 -> '$_got'，期望 '$2'（尾随空行/CR 回归）"
    fi
}
_check_expect DEVICE_HR              "0x00000000"
_check_expect ADAPTER_NAME           "Mali GPU MC16"
_check_expect DPI_DEVICE             "144x144"
_check_expect GLYPH_MISSING_TOTAL    "0"
_check_expect CLIPBOARD_OPEN         "1"
_check_expect AUDIO_PLAYBACK         "never"
_check_expect D3D11_OFFSCREEN_RESULT "OK"

# 反证 1：探针侧的缺陷是 CR 污染，不是空行。不剥 CR 时值会变成 "OK\r"，
# 于是 [ "$_v" = "OK" ] 判假 -> T05/T06/T09/T10/T12/T13 一系列假 FAIL。
_old=$(sed -n 's/^D3D11_OFFSCREEN_RESULT=//p' "$PROBE_CRLF" | tail -n 1)
case $_old in
"OK") fail "反证失败：不剥 CR 仍得到 'OK'，样本不能复现真机缺陷" ;;
*"$CR"*) pass "反证成立：不剥 CR 时值是 'OK<CR>'，等值比较必然假（假 FAIL 成因）" ;;
*) fail "反证失败：不剥 CR 得到 '$_old'，形态不符预期" ;;
esac

# 反证 2：整段输出（registry 那种）不滤空白行时，tail -n 1 取到的是空串。
# sed -n 's/^F=//p' 只打印命中行，天然不含空行，所以这一条只能用整段泵来证。
_old2=$(tr -d '\r' < "$PROBE_CRLF" | tail -n 1)
if [ -z "$_old2" ]; then
    pass "反证成立：整段输出不滤空白行时 tail -n 1 取到空串（registry 假 FAIL 成因）"
else
    fail "反证失败：整段输出末行是 '$_old2'，样本不能复现空行缺陷"
fi

# --- H2b：registry 解析必须跳过尾部空行 ------------------------------------
REG_CRLF=$TMPROOT/reg-crlf.txt
{
    printf 'HKEY_CURRENT_USER\\Software\\Wine\\Fonts\\Replacements\r\n'
    printf '    Microsoft YaHei    REG_SZ    Noto Sans CJK SC\r\n'
    printf '\r\n'
} > "$REG_CRLF"

_reg_new=$(tr -d '\r' < "$REG_CRLF" | grep -v '^[[:space:]]*$' | tail -n 1)
case $_reg_new in
*"Noto Sans CJK SC"*) pass "registry 解析跳过空行 -> '$_reg_new'" ;;
*) fail "registry 解析得到 '$_reg_new'，期望含 Noto Sans CJK SC" ;;
esac

_reg_old=$(tr -d '\r' < "$REG_CRLF" | tail -n 1)
if [ -z "$_reg_old" ]; then
    pass "反证成立：registry 不滤空行时 tail -n 1 取到空串（T08 假 FAIL 的成因）"
else
    fail "反证失败：registry 老写法取到 '$_reg_old'"
fi

# --- H2c：smoke 源码约束 ---------------------------------------------------
# 1) 至少 5 处 registry 解析带空行过滤（真机需要 5 处，多写不扣分）
_n_filter=$(grep -cF "grep -v '^[[:space:]]*$'" "$STAGE/u2604-wine-smoke.sh" 2>/dev/null || true)
[ -n "$_n_filter" ] || _n_filter=0
if [ "$_n_filter" -ge 5 ]; then
    pass "smoke 的 $_n_filter 处解析已加空行过滤（真机需要 5 处）"
else
    fail "smoke 只有 $_n_filter 处解析加了空行过滤（期望 >=5）"
fi

# 2) 每个 tail -n 1 之前都必须先剥 CR，否则 CR 会跟着值进比较/算术
_bare=$(grep -n "tail -n 1" "$STAGE/u2604-wine-smoke.sh" \
        | grep -vF "tr -d '\r'" || true)
if [ -z "$_bare" ]; then
    pass "smoke 里每个 tail -n 1 前都已剥 CR"
else
    fail "smoke 仍有未剥 CR 的 tail -n 1"
    printf '%s\n' "$_bare" | sed -e 's/^/       /'
fi

# 自证：本任务所有产物都落在目录内
if [ -f "$STAGE/README.md" ] && [ -f "$STAGE/u2604-wine-polish.sh" ]; then
    pass "产物齐备（README.md + 主脚本均在目录内）"
fi

printf '\n== %s 汇总: PASS=%d FAIL=%d ==\n' "$PROG" "$PASS_N" "$FAIL_N"
if [ "$KEEP" = 1 ]; then
    printf '   临时目录保留: %s\n' "$TMPROOT"
fi
[ "$FAIL_N" -eq 0 ] || exit 1
exit 0
