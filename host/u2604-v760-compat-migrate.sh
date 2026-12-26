#!/bin/sh
# u2604-v760-compat-migrate.sh — idempotent container.config migration that
# keeps a Droidspaces-Xring-O1 v1.2.0 container working on BOTH v7.4.0 and
# v7.6.0.
#
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# What it fixes (see ../v760-compat-report.md for the audit behind each one):
#   * writes an explicit `unprivileged=0` (v7.6.0 manages the key; v7.4.0
#     keeps it verbatim as an unknown key, so both stay privileged),
#   * repairs literal template placeholders for `uuid=` and `static_nat_ip=`,
#   * normalises `bind_mounts=` to the option-free SRC:DEST form both parsers
#     accept, collapses duplicate SRC:DEST pairs the way v7.6.0's parser does
#     (the later entry wins), and refuses unknown bind options instead of
#     silently changing their meaning,
#   * warns when `enable_pulseaudio=1` is set: v7.6.0 starts the Termux
#     PulseAudio server with --disallow-module-loading, so `pactl load-module`
#     no longer works from inside the container.
#
# Modes:
#   --dry-run                show what would change, write nothing, exit 0
#   --apply                  create a timestamped backup, then rewrite the file
#   --rollback [FILE]        restore the newest (or the given) backup file
#
# The script is safe to run repeatedly: an already-migrated file is left
# byte-for-byte alone and no extra backup is created.

set -eu

PROG=$(basename "$0")

CFG=${U2604_COMPAT_CFG:-/data/local/Droidspaces/Containers/ubuntu2604/container.config}
MODE=""
ROLLBACK_TARGET=""

usage() {
    sed -n '2,34p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

die()   { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
warn()  { printf '%s: warning: %s\n' "$PROG" "$*" >&2; }
say()   { printf '%s: %s\n' "$PROG" "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --dry-run)   MODE=dry; shift ;;
        --apply)     MODE=apply; shift ;;
        --rollback)
            MODE=rollback
            case "${2:-}" in
                ''|-*) shift ;;
                *)     ROLLBACK_TARGET=$2; shift 2 ;;
            esac
            ;;
        --config)    CFG=${2:?}; shift 2 ;;
        -h|--help)   usage ;;
        *)           die "unknown argument: $1 (try --help)" ;;
    esac
done

[ -n "$MODE" ] || die "pick --dry-run, --apply or --rollback (try --help)"

# ---------------------------------------------------------------------------
# Helpers

uuid32() {
    if [ -r /proc/sys/kernel/random/uuid ]; then
        tr -d -- '-\n' < /proc/sys/kernel/random/uuid
    else
        od -An -N16 -tx1 /dev/urandom | tr -d ' \n'
    fi
    printf '\n'
}

stamp() { date -u '+%Y%m%dT%H%M%SZ'; }

backup_path() {
    printf '%s.u2604-v760-compat.bak.%s' "$CFG" "$(stamp)"
}

latest_backup() {
    # shellcheck disable=SC2012  # toybox find has no -printf on Android
    ls -1t "$CFG".u2604-v760-compat.bak.* 2>/dev/null | head -n 1
}

# ---------------------------------------------------------------------------
# transform CONFIG OUT MODE GEN_UUID
# Writes the migrated content to OUT. PLAN lines (one per change) go to stderr.
# Exits non-zero when the config carries something the v7.6.0 parser would
# refuse, in which case OUT is left incomplete and the caller cleans it up.
transform() {
    _t_in=$1
    _t_out=$2
    _t_mode=$3
    _t_uuid=$4
    awk -v mode="$_t_mode" -v gen_uuid="$_t_uuid" '
        function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
        function is_uuid32(s) { return s ~ /^[0-9a-fA-F]{32}$/ }
        function is_ipv4(s) {
            if (s !~ /^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$/) return 0
            n = split(s, o, ".")
            if (n != 4) return 0
            for (i = 1; i <= 4; i++) {
                if (o[i] !~ /^[0-9]+$/) return 0
                if (o[i] + 0 > 255) return 0
            }
            return 1
        }
        function bind_ok_uid(s) {
            if (s !~ /^[0-9]+$/) return 0
            return (s + 0) < 65536
        }
        # validate_bind_flags: 0 ok, 1 unknown option (global BIND_ERR filled; awk
        # passes scalars by value so an out-param would stay empty)
        function validate_bind_flags(flags, src) {
            if (flags == "") return 0
            n = split(flags, f, ":")
            for (i = 1; i <= n; i++) {
                fl = trim(f[i])
                if (fl == "ro" || fl == "rw" || fl == "owner") continue
                if (substr(fl, 1, 6) == "owner=" && bind_ok_uid(substr(fl, 7))) continue
                BIND_ERR = "unknown bind option '"'"'" fl "'"'"' for " src " (v7.6.0 refuses it, v7.4.0 ignored it)"
                return 1
            }
            return 0
        }
        BEGIN {
            seen_unpriv = 0; seen_pulse = 0
            bind_seen = 0; bind_out = ""
            plan_written = 0
        }
        {
            line = $0
            sub(/\r$/, "", line)
            if (line ~ /^[ \t]*#/ || line == "") { print line; next }
            eq = index(line, "=")
            if (eq == 0) { print line; next }
            key = trim(substr(line, 1, eq - 1))
            val = trim(substr(line, eq + 1))

            if (key == "unprivileged") {
                seen_unpriv = 1
                if (val != "0" && val != "1") {
                    printf "PLAN: unprivileged=%s is not a boolean; leaving it untouched\n", val > "/dev/stderr"
                } else if (val == "1") {
                    printf "ERROR: unprivileged=1 on a v1.2.0 privileged rootfs; convert through the app, not this script\n" > "/dev/stderr"
                    bad = 1
                } else {
                    printf "PLAN: keep explicit unprivileged=0 (v7.4.0 preserves it, v7.6.0 manages it)\n" > "/dev/stderr"
                }
                print line
                next
            }
            if (key == "enable_pulseaudio" && val == "1") {
                seen_pulse = 1
            }
            if (key == "uuid") {
                if (is_uuid32(val)) {
                    print line
                } else {
                    printf "PLAN: replace uuid placeholder/invalid value %s with a real 32-hex uuid\n", val > "/dev/stderr"
                    if (mode == "apply") print "uuid=" gen_uuid
                    else print line
                }
                next
            }
            if (key == "static_nat_ip") {
                if (val == "" || is_ipv4(val)) {
                    print line
                } else {
                    printf "PLAN: comment out invalid static_nat_ip=%s (falls back to DHCP)\n", val > "/dev/stderr"
                    print "# " line
                }
                next
            }
            if (key == "bind_mounts") {
                bind_seen = 1
                bind_out = normalize_binds(val)
                if (bad) exit 1
                if (bind_out != val) {
                    printf "PLAN: normalise bind_mounts=%s -> %s\n", val, bind_out > "/dev/stderr"
                } else {
                    printf "PLAN: bind_mounts entries are already v7.4.0/v7.6.0 compatible\n" > "/dev/stderr"
                }
                print "bind_mounts=" bind_out
                next
            }
            print line
        }
        function normalize_binds(raw,   i, n, e, c1, c2, src, dst, flags, pair, order, idx) {
            n = split(raw, entries, ",")
            for (i = 1; i <= n; i++) {
                e = trim(entries[i])
                if (e == "") continue
                c1 = index(e, ":")
                if (c1 == 0) {
                    printf "ERROR: bind entry %s has no SRC:DEST separator\n", e > "/dev/stderr"
                    bad = 1; return raw
                }
                src = trim(substr(e, 1, c1 - 1))
                rest = substr(e, c1 + 1)
                c2 = index(rest, ":")
                if (c2 == 0) { dst = trim(rest); flags = "" }
                else {
                    dst = trim(substr(rest, 1, c2 - 1))
                    flags = substr(rest, c2 + 1)
                }
                if (src == "" || dst == "") {
                    printf "ERROR: bind entry %s has an empty SRC or DEST\n", e > "/dev/stderr"
                    bad = 1; return raw
                }
                BIND_ERR = ""
                if (validate_bind_flags(flags, src)) {
                    printf "ERROR: %s\n", BIND_ERR > "/dev/stderr"
                    bad = 1; return raw
                }
                pair = src ":" dst
                if (pair in order) {
                    # v7.6.0 semantics: the later entry keeps the slot and wins.
                    built[order[pair]] = e
                } else {
                    cnt++
                    order[pair] = cnt
                    built[cnt] = e
                    keys[cnt] = pair
                }
            }
            out = ""
            for (i = 1; i <= cnt; i++) {
                out = (out == "") ? built[i] : out "," built[i]
            }
            return out
        }
        END {
            if (!seen_unpriv) {
                printf "PLAN: add explicit unprivileged=0\n" > "/dev/stderr"
                print "unprivileged=0"
            }
            if (!bind_seen) {
                printf "PLAN: no bind_mounts line found; leaving as is\n" > "/dev/stderr"
            }
            if (seen_pulse) {
                printf "PLAN: enable_pulseaudio=1 kept; v7.6.0 runs the Termux server with --disallow-module-loading, so pactl load-module is refused inside\n" > "/dev/stderr"
            }
            exit (bad ? 1 : 0)
        }
    ' "$_t_in" > "$_t_out"
}

# ---------------------------------------------------------------------------

case "$MODE" in
    rollback)
        target=$ROLLBACK_TARGET
        if [ -z "$target" ]; then
            target=$(latest_backup) || target=""
        fi
        [ -n "$target" ] || die "no .u2604-v760-compat.bak.* backup found next to $CFG"
        [ -f "$target" ] || die "backup not found: $target"
        cp -f "$target" "$CFG"
        say "rolled back $CFG <- $target"
        exit 0
        ;;
esac

[ -f "$CFG" ] || die "container.config not found: $CFG"

tmp=$(mktemp "${CFG}.u2604-v760-compat.XXXXXX") || die "mktemp failed"
trap 'rm -f "$tmp"' EXIT INT TERM

GEN=$(uuid32)
case "$GEN" in
    *[!0-9a-f]*|"") die "could not generate a 32-hex uuid" ;;
esac

set +e
transform "$CFG" "$tmp" "$MODE" "$GEN"
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
    rm -f "$tmp"
    die "refusing to migrate: the config carries a value the v7.6.0 parser would refuse (see PLAN/ERROR lines above)"
fi

if cmp -s "$CFG" "$tmp"; then
    rm -f "$tmp"
    say "$CFG is already v7.4.0/v7.6.0 compatible; no changes needed"
    exit 0
fi

if [ "$MODE" = "dry" ]; then
    if command -v diff >/dev/null 2>&1; then
        diff -u "$CFG" "$tmp" 2>/dev/null || true
    else
        say "diff(1) unavailable; the PLAN lines above describe the change"
    fi
    rm -f "$tmp"
    say "dry-run complete; run with --apply to write the change"
    exit 0
fi

bak=$(backup_path)
cp -f "$CFG" "$bak" || die "could not create backup $bak"
say "backup: $bak"
cat "$tmp" > "$CFG.tmp.$$" && mv -f "$CFG.tmp.$$" "$CFG"
rm -f "$tmp"
say "applied: $CFG migrated for v7.4.0/v7.6.0 compatibility"
