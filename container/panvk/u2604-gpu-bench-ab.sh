#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# u2604-gpu-bench-ab.sh — Headless ABBA A/B benchmark & report harness (T84)
# for XRING O1 / Mali-G925 (Mesa Panfrost GL 4.6 vs PanVK+Zink, plus PanVK
# PANVK_KBASE_MSRTSS and PANVK_KBASE_WLS_PAD toggles).
#
# Runs strictly headless / offscreen (no foreground window disruption), uses
# interleaved ABBA ordering to cancel thermal drift, and outputs Markdown + JSON.

set -euo pipefail

SUITE="all"
REPEATS=1
OUT_DIR=""
MOCK_BIN_DIR=""
GL_BIN=""
VK_BIN="vkmark"
DRY_RUN=0
GL_ARGS="--off-screen"
VK_ARGS="--winsys headless"

usage() {
    cat <<'EOF'
Usage: u2604-gpu-bench-ab.sh [OPTIONS]

Headless ABBA benchmark harness for XRING O1 GPU driver stacks.

Options:
  --suite all|gl|vk     Which benchmark suite(s) to run (default: all)
  --repeats N           Number of ABBA cycles per comparison (default: 1)
  --out-dir DIR         Write report.md, report.json, and raw scores to DIR
  --mock-bin-dir DIR    Prepend DIR to PATH (for offline PC testing)
  --gl-bin BIN          Override GL benchmark binary (default: auto glmark2)
  --gl-args ARGS        Override GL benchmark arguments (default: --off-screen)
  --vk-bin BIN          Override Vulkan benchmark binary (default: vkmark)
  --vk-args ARGS        Override Vulkan benchmark args (default: --winsys headless)
  --dry-run             Print planned ABBA commands and exit 0
  -h, --help            Show this help and exit

Comparisons:
  GL: zink (baseline) vs native-panfrost (PANFROST_KBASE_SYNC_FD=1, FAST_BATCH_4K=1)
  VK: panvk-default (baseline) vs panvk-msrtss1 (PANVK_KBASE_MSRTSS=1)
  VK: panvk-default (baseline) vs panvk-wlspad0 (PANVK_KBASE_WLS_PAD=0)
EOF
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --suite)
            [ "$#" -ge 2 ] || { echo "error: --suite requires a value" >&2; exit 2; }
            SUITE=$2
            shift 2
            ;;
        --repeats)
            [ "$#" -ge 2 ] || { echo "error: --repeats requires a value" >&2; exit 2; }
            REPEATS=$2
            shift 2
            ;;
        --out-dir)
            [ "$#" -ge 2 ] || { echo "error: --out-dir requires a value" >&2; exit 2; }
            OUT_DIR=$2
            shift 2
            ;;
        --mock-bin-dir)
            [ "$#" -ge 2 ] || { echo "error: --mock-bin-dir requires a value" >&2; exit 2; }
            MOCK_BIN_DIR=$2
            shift 2
            ;;
        --gl-bin)
            [ "$#" -ge 2 ] || { echo "error: --gl-bin requires a value" >&2; exit 2; }
            GL_BIN=$2
            shift 2
            ;;
        --gl-args)
            [ "$#" -ge 2 ] || { echo "error: --gl-args requires a value" >&2; exit 2; }
            GL_ARGS=$2
            shift 2
            ;;
        --vk-bin)
            [ "$#" -ge 2 ] || { echo "error: --vk-bin requires a value" >&2; exit 2; }
            VK_BIN=$2
            shift 2
            ;;
        --vk-args)
            [ "$#" -ge 2 ] || { echo "error: --vk-args requires a value" >&2; exit 2; }
            VK_ARGS=$2
            shift 2
            ;;
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown option: $1" >&2
            exit 2
            ;;
    esac
done

case "$SUITE" in
    all|gl|vk) ;;
    *) echo "error: --suite must be all, gl, or vk" >&2; exit 2 ;;
esac
case "$REPEATS" in
    ''|*[!0-9]*|0) echo "error: --repeats must be a positive integer" >&2; exit 2 ;;
esac

if [ -n "$MOCK_BIN_DIR" ]; then
    export PATH="$MOCK_BIN_DIR:$PATH"
fi

if [ -z "$GL_BIN" ]; then
    for cand in glmark2-es2-wayland glmark2-es2 glmark2; do
        if command -v "$cand" >/dev/null 2>&1; then
            GL_BIN=$cand
            break
        fi
    done
    [ -n "$GL_BIN" ] || GL_BIN="glmark2"
fi

if [ -n "$OUT_DIR" ]; then
    mkdir -p "$OUT_DIR"
    SCORES_FILE="$OUT_DIR/scores.tsv"
    REPORT_MD="$OUT_DIR/report.md"
    REPORT_JSON="$OUT_DIR/report.json"
else
    TMP_RUN=$(mktemp -d "${TMPDIR:-/tmp}/u2604-gpu-ab.XXXXXX")
    trap 'rm -rf -- "$TMP_RUN"' EXIT
    SCORES_FILE="$TMP_RUN/scores.tsv"
    REPORT_MD="$TMP_RUN/report.md"
    REPORT_JSON="$TMP_RUN/report.json"
fi

: > "$SCORES_FILE"

read_sysfs_first() {
    local f
    for f in "$@"; do
        if [ -r "$f" ]; then
            tr -d '[:space:]' < "$f"
            return 0
        fi
    done
    printf 'unknown'
}

GPU_FREQ_PRE=$(read_sysfs_first /sys/class/devfreq/gpufreq/cur_freq)
GPU_TEMP_PRE=$(read_sysfs_first /sys/class/thermal/thermal_zone0/temp)
SOC_TEMP_PRE="unknown"
for tz in /sys/class/thermal/thermal_zone*; do
    [ -r "$tz/type" ] && [ -r "$tz/temp" ] || continue
    case "$(tr -d '[:space:]' < "$tz/type")" in
        *soc*) SOC_TEMP_PRE=$(tr -d '[:space:]' < "$tz/temp"); break ;;
    esac
done

parse_score() {
    local text=$1 score
    score=$(printf '%s\n' "$text" | awk '
        /(glmark2|vkmark)[[:space:]]+Score:[[:space:]]*[0-9]+(\.[0-9]+)?/ {
            for (i = 1; i <= NF; i++) {
                if ($i == "Score:" && (i + 1) <= NF) {
                    val = $(i + 1)
                }
            }
        }
        END { if (val != "") print val }
    ')
    if [ -z "$score" ]; then
        return 1
    fi
    printf '%s' "$score"
}

run_trial() {
    local matrix=$1 variant=$2 cycle=$3 pos=$4 kind=$5
    local -a env_cmd=(env -u GALLIUM_DRIVER -u MESA_LOADER_DRIVER_OVERRIDE
        -u PANFROST_KBASE_GL_DEFAULT
        -u PANFROST_KBASE_SYNC_FD -u PANFROST_KBASE_FAST_BATCH_4K
        -u PANVK_KBASE_MSRTSS -u PANVK_KBASE_WLS_PAD)
    local bin args
    local -a arg_arr

    case "$variant" in
        zink)
            env_cmd+=(GALLIUM_DRIVER=zink MESA_LOADER_DRIVER_OVERRIDE=zink
                      PANFROST_KBASE_GL_DEFAULT=zink)
            ;;
        native-panfrost)
            env_cmd+=(GALLIUM_DRIVER=panfrost MESA_LOADER_DRIVER_OVERRIDE=panfrost
                      PANFROST_KBASE_GL_DEFAULT=panfrost
                      PANFROST_KBASE_SYNC_FD=1 PANFROST_KBASE_FAST_BATCH_4K=1)
            ;;
        panvk-default)
            ;;
        panvk-msrtss1)
            env_cmd+=(PANVK_KBASE_MSRTSS=1)
            ;;
        panvk-wlspad0)
            env_cmd+=(PANVK_KBASE_WLS_PAD=0)
            ;;
        *)
            echo "error: unknown variant: $variant" >&2
            exit 2
            ;;
    esac

    if [ "$kind" = "gl" ]; then
        bin=$GL_BIN
        args=$GL_ARGS
    else
        bin=$VK_BIN
        args=$VK_ARGS
    fi
    # shellcheck disable=SC2206
    arg_arr=($args)

    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] %s %s cycle=%d pos=%d: %s %s %s\n' \
            "$matrix" "$variant" "$cycle" "$pos" "${env_cmd[*]}" "$bin" "$args"
        return 0
    fi

    if ! command -v "$bin" >/dev/null 2>&1; then
        echo "error: benchmark binary not found: $bin" >&2
        exit 1
    fi

    local output score
    if ! output=$("${env_cmd[@]}" "$bin" "${arg_arr[@]}" 2>&1); then
        echo "error: trial $matrix/$variant (cycle=$cycle pos=$pos) failed:" >&2
        printf '%s\n' "$output" >&2
        exit 1
    fi

    if ! score=$(parse_score "$output"); then
        echo "error: could not parse score from $matrix/$variant (cycle=$cycle pos=$pos)" >&2
        printf '%s\n' "$output" >&2
        exit 1
    fi

    printf '%s\t%s\t%d\t%d\t%s\n' "$matrix" "$variant" "$cycle" "$pos" "$score" >> "$SCORES_FILE"
}

run_abba_pair() {
    local matrix=$1 var_a=$2 var_b=$3 kind=$4 c
    for c in $(seq 1 "$REPEATS"); do
        run_trial "$matrix" "$var_a" "$c" 1 "$kind"
        run_trial "$matrix" "$var_b" "$c" 2 "$kind"
        run_trial "$matrix" "$var_b" "$c" 3 "$kind"
        run_trial "$matrix" "$var_a" "$c" 4 "$kind"
    done
}

if [ "$DRY_RUN" -eq 1 ]; then
    echo "pre-check: gpu_freq=$GPU_FREQ_PRE gpu_temp=$GPU_TEMP_PRE soc_temp=$SOC_TEMP_PRE"
fi

if [ "$SUITE" = "all" ] || [ "$SUITE" = "gl" ]; then
    run_abba_pair "gl-zink-vs-panfrost" "zink" "native-panfrost" "gl"
fi

if [ "$SUITE" = "all" ] || [ "$SUITE" = "vk" ]; then
    run_abba_pair "vk-default-vs-msrtss1" "panvk-default" "panvk-msrtss1" "vk"
    run_abba_pair "vk-default-vs-wlspad0" "panvk-default" "panvk-wlspad0" "vk"
fi

if [ "$DRY_RUN" -eq 1 ]; then
    exit 0
fi

python3 - "$SCORES_FILE" "$REPORT_MD" "$REPORT_JSON" \
    "$GPU_FREQ_PRE" "$GPU_TEMP_PRE" "$SOC_TEMP_PRE" "$REPEATS" <<'PY'
import json
import statistics
import sys
from collections import OrderedDict

scores_path, md_path, json_path, gpu_freq, gpu_temp, soc_temp, repeats = sys.argv[1:]

matrices = OrderedDict()
with open(scores_path, "r", encoding="utf-8") as fh:
    for line in fh:
        line = line.strip()
        if not line:
            continue
        matrix, variant, cycle, pos, score_s = line.split("\t")
        score = float(score_s)
        matrices.setdefault(matrix, OrderedDict()).setdefault(variant, []).append(score)

report = {
    "pre_check": {
        "gpu_freq": gpu_freq,
        "gpu_temp": gpu_temp,
        "soc_temp": soc_temp,
        "abba_repeats": int(repeats),
    },
    "matrices": {},
}

md_lines = [
    "# T84 GPU ABBA Benchmark Report",
    "",
    f"- Pre-check: `gpu_freq={gpu_freq}`, `gpu_temp={gpu_temp}`, `soc_temp={soc_temp}`, `repeats={repeats}`",
    "",
    "| Matrix | Baseline | Variant | Base Median | Var Median | Delta % | Var Mean | Samples |",
    "|---|---|---|---:|---:|---:|---:|---|",
]

for matrix, variants in matrices.items():
    names = list(variants.keys())
    base_name = names[0]
    base_vals = variants[base_name]
    base_med = statistics.median(base_vals)
    base_mean = statistics.mean(base_vals)
    m_obj = {
        "baseline": base_name,
        "variants": {
            base_name: {
                "samples": base_vals,
                "median": round(base_med, 3),
                "mean": round(base_mean, 3),
                "min": round(min(base_vals), 3),
                "max": round(max(base_vals), 3),
                "delta_pct": 0.0,
            }
        },
    }
    for var_name in names[1:]:
        vals = variants[var_name]
        med = statistics.median(vals)
        mean = statistics.mean(vals)
        delta_pct = ((med - base_med) / base_med * 100.0) if base_med > 0 else 0.0
        m_obj["variants"][var_name] = {
            "samples": vals,
            "median": round(med, 3),
            "mean": round(mean, 3),
            "min": round(min(vals), 3),
            "max": round(max(vals), 3),
            "delta_pct": round(delta_pct, 2),
        }
        md_lines.append(
            f"| {matrix} | {base_name} | {var_name} | {base_med:.1f} | {med:.1f} | "
            f"{delta_pct:+.2f}% | {mean:.1f} | {vals} |"
        )
    report["matrices"][matrix] = m_obj

md_lines.append("")
md_text = "\n".join(md_lines)
with open(md_path, "w", encoding="utf-8") as fh:
    fh.write(md_text)
with open(json_path, "w", encoding="utf-8") as fh:
    json.dump(report, fh, indent=2)
    fh.write("\n")

print(md_text)
PY
