#!/bin/sh
# verify-repo.sh — unified offline quality gate for this repository.
#
# Runs entirely on the PC: no adb, no device access, no network. It inspects
# only files tracked by git, so untracked scratch files and private notes are
# never read, hashed or listed.
#
# CHECKS
#   1. shellcheck -S warning on every tracked shell script
#   2. relative link targets and #fragments in every tracked .md
#   3. trailing whitespace and CRLF in tracked .md / .sh files
#   4. privacy and tracking scan: host home paths, serial-like tokens,
#      handover-document names and mentions, cloud keys, private-key blocks,
#      campaign/referral/share-token parameters, home-relative personal
#      paths, stale hotfix asset names, module.prop versionCode >= 1250,
#      .py compile + .json parse, and a hard FAIL on binary/non-UTF-8
#      tracked files
#   5. structural validation of every tracked .patch
#
# USAGE
#   scripts/verify-repo.sh [--root DIR]
#
# ENV
#   SHELLCHECK=/path/to/shellcheck   override the shellcheck binary
#
# Requires git, python3 and shellcheck. Exit status is 0 only when all five
# checks pass with zero findings.
set -u

PROG=$(basename "$0")
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd) || {
    printf '%s: error: cannot resolve repository root\n' "$PROG" >&2
    exit 1
}
SHELLCHECK_BIN=${SHELLCHECK:-shellcheck}

usage() {
    sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

while [ $# -gt 0 ]; do
    case "$1" in
        --root)
            [ $# -ge 2 ] || { printf '%s: error: --root needs a directory\n' "$PROG" >&2; exit 2; }
            ROOT=$(CDPATH='' cd -- "$2" && pwd) || {
                printf '%s: error: no such directory: %s\n' "$PROG" "$2" >&2
                exit 2
            }
            shift 2
            ;;
        -h|--help)
            usage
            ;;
        *)
            printf '%s: error: unknown argument: %s\n' "$PROG" "$1" >&2
            exit 2
            ;;
    esac
done

if ! command -v git >/dev/null 2>&1; then
    printf '%s: error: git is required\n' "$PROG" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    printf '%s: error: python3 is required\n' "$PROG" >&2
    exit 1
fi
if ! git -C "$ROOT" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    printf '%s: error: %s is not a git work tree\n' "$PROG" "$ROOT" >&2
    exit 1
fi

WORK=$(mktemp -d "${TMPDIR:-/tmp}/verify-repo.XXXXXX") || exit 1
cleanup() {
    rm -rf "$WORK"
}
trap cleanup EXIT HUP INT TERM

FAILED=0
CHECKS=0

begin() {
    CHECKS=$((CHECKS + 1))
    printf '\n[%s/5] %s\n' "$CHECKS" "$1"
}

result() {
    # result STATUS LABEL
    if [ "$1" -eq 0 ]; then
        printf '  PASS  %s\n' "$2"
    else
        printf '  FAIL  %s\n' "$2"
        FAILED=$((FAILED + 1))
    fi
}

# --------------------------------------------------------------------- check 1
check_shellcheck() {
    if ! command -v "$SHELLCHECK_BIN" >/dev/null 2>&1; then
        printf '  shellcheck not found; install it or set SHELLCHECK=/path/to/shellcheck\n'
        return 1
    fi

    git -C "$ROOT" -c core.quotepath=false ls-files > "$WORK/files.txt" || return 1

    cs_scripts=0
    cs_findings=0
    while IFS= read -r f; do
        [ -f "$ROOT/$f" ] || continue
        cs_shell=0
        case "$f" in
            *.sh) cs_shell=1 ;;
        esac
        cs_first=$(sed -n '1p' "$ROOT/$f" 2>/dev/null)
        case "$cs_first" in
            '#!'*'/sh'*|'#!'*'bash'*|'#!'*'mksh'*|'#!'*'ksh'*|'#!'*'dash'*|'#!'*'ash'*)
                cs_shell=1
                ;;
        esac
        [ "$cs_shell" -eq 1 ] || continue
        cs_scripts=$((cs_scripts + 1))
        cs_out=$("$SHELLCHECK_BIN" -S warning -f gcc "$ROOT/$f" 2>&1)
        if [ -n "$cs_out" ]; then
            printf '%s\n' "$cs_out" | sed "s|^$ROOT/||"
            cs_findings=$((cs_findings + 1))
        fi
    done < "$WORK/files.txt"

    printf '  %s shell script(s) checked\n' "$cs_scripts"
    if [ "$cs_scripts" -eq 0 ]; then
        printf '  no shell scripts found\n'
        return 1
    fi
    if [ "$cs_findings" -ne 0 ]; then
        printf '  %s script(s) produced shellcheck findings\n' "$cs_findings"
        return 1
    fi
    return 0
}

# --------------------------------------------------------------------- check 2
check_links() {
    python3 - "$ROOT" <<'PY'
import os
import re
import subprocess
import sys
import urllib.parse

root = sys.argv[1]
files = subprocess.check_output(
    ['git', '-c', 'core.quotepath=false', 'ls-files', '*.md'],
    cwd=root, text=True).splitlines()

FENCE = re.compile(r'(?ms)^[ \t]*```.*?^[ \t]*```[ \t]*$')
INLINE = re.compile(r'`[^`\n]*`')
LINK = re.compile(r'!?\[[^\]]*\]\(\s*([^)\s]+)(?:\s+"[^"]*")?\s*\)')
SCHEME = re.compile(r'^[A-Za-z][A-Za-z0-9+.-]*:')


def mask(text):
    def blank(match):
        return re.sub(r'[^\n]', ' ', match.group(0))
    text = FENCE.sub(blank, text)
    text = INLINE.sub(lambda m: ' ' * len(m.group(0)), text)
    return text


def slug(title):
    title = title.strip().lower().replace('`', '')
    out = []
    for ch in title:
        if ch.isalnum() or ch in '-_':
            out.append(ch)
        elif ch == ' ':
            out.append('-')
    return ''.join(out)


def anchors(path):
    found = set()
    seen = {}
    fence = False
    with open(path, encoding='utf-8', errors='replace') as fh:
        for line in fh:
            if line.lstrip().startswith('```'):
                fence = not fence
                continue
            if fence:
                continue
            m = re.match(r'^(#{1,6})\s+(.*?)\s*$', line)
            if m:
                base = slug(m.group(2))
                n = seen.get(base, 0)
                seen[base] = n + 1
                found.add(base if n == 0 else '%s-%d' % (base, n))
            for am in re.finditer(
                    r'<a\s+[^>]*?(?:id|name)\s*=\s*"([^"]+)"', line, re.I):
                found.add(am.group(1))
    return found


cache = {}
errors = []
checked = 0

for f in files:
    path = os.path.join(root, f)
    if not os.path.isfile(path):
        errors.append('%s: tracked file is missing on disk' % f)
        continue
    with open(path, encoding='utf-8', errors='replace') as fh:
        raw = fh.read()
    text = mask(raw)
    for m in LINK.finditer(text):
        url = m.group(1)
        checked += 1
        line = text.count('\n', 0, m.start()) + 1
        if SCHEME.match(url) or url.startswith('//'):
            continue
        if url.startswith('#'):
            target = path
            frag = url[1:]
        else:
            raw_path, _, frag = url.partition('#')
            raw_path = raw_path.split('?', 1)[0]
            raw_path = urllib.parse.unquote(raw_path)
            if raw_path.startswith('/'):
                errors.append('%s:%d: absolute local link: %s' % (f, line, url))
                continue
            target = os.path.normpath(os.path.join(os.path.dirname(path), raw_path))
            if not os.path.exists(target):
                errors.append('%s:%d: broken link target: %s' % (f, line, url))
                continue
        if not frag:
            continue
        frag = urllib.parse.unquote(frag)
        if frag.lower() == 'top' or not target.endswith('.md'):
            continue
        if target not in cache:
            cache[target] = anchors(target)
        if frag in cache[target]:
            continue
        if frag.lower() in {a.lower() for a in cache[target]}:
            continue
        errors.append('%s:%d: missing anchor #%s in %s'
                      % (f, line, frag, os.path.relpath(target, root)))

print('  %d relative link(s) checked in %d markdown file(s)' % (checked, len(files)))
for err in errors:
    print('  ' + err)
sys.exit(1 if errors else 0)
PY
}

# --------------------------------------------------------------------- check 3
check_whitespace() {
    python3 - "$ROOT" <<'PY'
import subprocess
import sys

root = sys.argv[1]
files = subprocess.check_output(
    ['git', '-c', 'core.quotepath=false', 'ls-files', '*.md', '*.sh'],
    cwd=root, text=True).splitlines()

errors = []
for f in files:
    try:
        with open('%s/%s' % (root, f), 'rb') as fh:
            data = fh.read()
    except OSError as exc:
        errors.append('%s: cannot read (%s)' % (f, exc))
        continue
    if b'\r' in data:
        pos = data.index(b'\r')
        line = data.count(b'\n', 0, pos) + 1
        errors.append('%s:%d: CRLF line ending' % (f, line))
    text = data.decode('utf-8', errors='replace')
    for number, line in enumerate(text.split('\n'), 1):
        stripped = line[:-1] if line.endswith('\r') else line
        if stripped != stripped.rstrip(' \t'):
            errors.append('%s:%d: trailing whitespace' % (f, number))

print('  %d markdown/shell file(s) checked' % len(files))
for err in errors:
    print('  ' + err)
sys.exit(1 if errors else 0)
PY
}

# --------------------------------------------------------------------- check 4
check_privacy() {
    python3 - "$ROOT" <<'PY'
import json
import re
import subprocess
import sys

root = sys.argv[1]
files = subprocess.check_output(
    ['git', '-c', 'core.quotepath=false', 'ls-files'],
    cwd=root, text=True).splitlines()

# Patterns are assembled from fragments so that this gate does not match its
# own source text. Nothing here is a secret; the fragments are literal syntax.
HOME_RE = re.compile(r'/(?:ho' + 'me|Us' + 'ers)/([A-Za-z0-9._-]+)')
WIN_HOME_RE = re.compile(r'[A-Za-z]:\\+Us' + r'ers\\+([A-Za-z0-9._-]+)')
HOME_ALLOW = {'ubuntu', 'user', 'username', 'you', 'example', 'test',
              'runner', 'builder', 'container'}
ADB_SERIAL_RE = re.compile(r'\badb\s+-s\s+([^\s\'"]+)')
ENV_SERIAL_RE = re.compile(r'\bANDROID_SERIAL=([^\s\'"]+)')
SERIAL_PLACEHOLDER = {'<serial>', '<adb-serial>', '<device_serial>',
                      '$serial', '${serial}', 'serial', 'device_serial'}
SERIAL_RE = re.compile(
    r'\b(?=[A-Z0-9]*[A-Z])(?=[A-Z0-9]*[0-9])[A-Z0-9]{10,20}\b')
# Public Xiaomi model numbers, not device serials.
SERIAL_ALLOW = {'25032RP42C', '25053RP5CC', 'SHA256SUMS'}
NUM_LITERAL = re.compile(r'[0-9]+(?:ULL|LL|UL|U|L)')
HEX_LITERAL = re.compile(r'0X[0-9A-F]+')

SECRETS = [
    ('cloud access key id', re.compile(r'AK' + r'IA[0-9A-Z]{16}')),
    ('GitHub token', re.compile(r'gh' + r'p_[A-Za-z0-9]{20,}')),
    ('GitHub fine-grained token',
     re.compile(r'github' + r'_pat_[A-Za-z0-9_]{20,}')),
    ('private key block',
     re.compile(r'-----BEGIN ' + r'[A-Z ]*PRIVATE KEY-----')),
]
TRACKING = [
    ('campaign parameter',
     re.compile(r'ut' + r'm_(?:source|medium|campaign|term|content)=')),
    ('QQ referral', re.compile(r'(?:qq' + r'\.com|[?&]from=qq)')),
]
HANDOVER_NAME = re.compile(
    r'(?:^|/)(?:HAN' + r'DOFF|hand' + r'off|交接)', re.I)
HANDOVER_BODY = re.compile(r'HAN' + r'DOFF')
TILDE_DOCS = re.compile(r'~/' + '文' + '档')
COOLAPK_TOKEN = re.compile(r'coolapk\.com/[^\s)>`]*\?s=')
STALE_HOTFIX = re.compile(r'u2604-hot' + r'fix-v1\.2\.0-to-v1\.2\.1')
HANDOVER_LINK = re.compile(
    r'\]\([^)]*(?:HAN' + r'DOFF|hand' + r'off)[^)]*\)', re.I)

errors = []
scanned = 0

for f in files:
    if HANDOVER_NAME.search(f):
        errors.append('%s: handover document must not be tracked' % f)

for f in files:
    try:
        with open('%s/%s' % (root, f), encoding='utf-8') as fh:
            text = fh.read()
    except OSError as exc:
        errors.append('%s: unreadable (%s)' % (f, exc))
        continue
    except UnicodeDecodeError:
        errors.append('%s: binary or non-UTF-8 tracked file' % f)
        continue
    if '\0' in text:
        errors.append('%s: NUL byte in tracked text file' % f)
        continue
    scanned += 1
    lines = text.split('\n')
    if f.endswith('.py'):
        try:
            compile(text, f, 'exec')
        except SyntaxError as exc:
            errors.append('%s:%s: python syntax error: %s' % (f, exc.lineno, exc.msg))
    elif f.endswith('.json'):
        try:
            json.loads(text)
        except ValueError as exc:
            errors.append('%s: invalid JSON: %s' % (f, exc))
    elif f.endswith('module.prop'):
        props = dict(l.split('=', 1) for l in lines if '=' in l and not l.startswith('#'))
        try:
            vc = int(props.get('versionCode', '0').strip())
            if f.endswith('u2604_mali_host/module.prop'):
                if vc < 1250:
                    errors.append('%s: versionCode must be >= 1250' % f)
            elif vc < 1:
                errors.append('%s: versionCode must be >= 1' % f)
        except ValueError:
            errors.append('%s: versionCode is not an integer' % f)
    for number, line in enumerate(lines, 1):
        for m in HOME_RE.finditer(line):
            if m.group(1) not in HOME_ALLOW:
                errors.append('%s:%d: host home path' % (f, number))
        for m in WIN_HOME_RE.finditer(line):
            if m.group(1) not in HOME_ALLOW:
                errors.append('%s:%d: host home path' % (f, number))
        for rx in (ADB_SERIAL_RE, ENV_SERIAL_RE):
            m = rx.search(line)
            if m and m.group(1).lower() not in SERIAL_PLACEHOLDER \
                    and not m.group(1).startswith(('<', '$', '%')):
                errors.append('%s:%d: device serial argument' % (f, number))
        for m in SERIAL_RE.finditer(line):
            token = m.group(0)
            if token in SERIAL_ALLOW or NUM_LITERAL.fullmatch(token) \
                    or HEX_LITERAL.fullmatch(token):
                continue
            errors.append('%s:%d: serial-like token' % (f, number))
        for label, rx in SECRETS:
            if rx.search(line):
                errors.append('%s:%d: %s' % (f, number, label))
        for label, rx in TRACKING:
            if rx.search(line):
                errors.append('%s:%d: %s' % (f, number, label))
        if TILDE_DOCS.search(line):
            errors.append('%s:%d: personal home-relative path' % (f, number))
        if COOLAPK_TOKEN.search(line):
            errors.append('%s:%d: Coolapk share token (?s=)' % (f, number))
        if STALE_HOTFIX.search(line):
            errors.append('%s:%d: reference to a non-existent hotfix asset' % (f, number))
        if HANDOVER_BODY.search(line):
            errors.append('%s:%d: handover document mention' % (f, number))
        if HANDOVER_LINK.search(line):
            errors.append('%s:%d: link to a handover document' % (f, number))

print('  %d tracked file(s) scanned, %d text file(s) read' % (len(files), scanned))
for err in errors:
    print('  ' + err)
sys.exit(1 if errors else 0)
PY
}

# --------------------------------------------------------------------- check 5
check_patches() {
    python3 - "$ROOT" <<'PY'
import re
import subprocess
import sys

root = sys.argv[1]
patches = subprocess.check_output(
    ['git', '-c', 'core.quotepath=false', 'ls-files', '*.patch'],
    cwd=root, text=True).splitlines()

HUNK = re.compile(r'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@')
META = re.compile(
    r'^(?:index |new file mode |deleted file mode |old mode |new mode |'
    r'similarity index |dissimilarity index |rename from |rename to |'
    r'Binary files )')

errors = []
total_hunks = 0

for patch in patches:
    path = '%s/%s' % (root, patch)
    with open(path, 'rb') as fh:
        data = fh.read()
    if b'\r' in data:
        errors.append('%s: CRLF line ending' % patch)
        continue
    try:
        lines = data.decode('utf-8').split('\n')
    except UnicodeDecodeError:
        errors.append('%s: not valid UTF-8' % patch)
        continue
    if lines and lines[-1] == '':
        lines.pop()

    files = 0
    hunks = 0
    in_diff = False
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith('diff --git '):
            files += 1
            in_diff = True
            i += 1
            continue
        if META.match(line):
            i += 1
            continue
        if line.startswith('--- ') and i + 1 < len(lines) \
                and lines[i + 1].startswith('+++ '):
            old = line[4:].split('\t', 1)[0]
            new = lines[i + 1][4:].split('\t', 1)[0]
            if not in_diff:
                files += 1
            in_diff = False
            if old != '/dev/null' and new != '/dev/null':
                old_name = old[2:] if old.startswith('a/') else old
                new_name = new[2:] if new.startswith('b/') else new
                if old_name != new_name:
                    errors.append('%s:%d: ---/+++ paths differ'
                                  % (patch, i + 1))
            i += 2
            continue
        m = HUNK.match(line)
        if m:
            hunks += 1
            total_hunks += 1
            old_count = int(m.group(2)) if m.group(2) is not None else 1
            new_count = int(m.group(4)) if m.group(4) is not None else 1
            i += 1
            seen_old = 0
            seen_new = 0
            while i < len(lines) and (seen_old < old_count or seen_new < new_count):
                body = lines[i]
                if body.startswith('\\'):
                    i += 1
                    continue
                if body.startswith(' '):
                    seen_old += 1
                    seen_new += 1
                elif body.startswith('-'):
                    seen_old += 1
                elif body.startswith('+'):
                    seen_new += 1
                else:
                    errors.append('%s:%d: unexpected line inside hunk'
                                  % (patch, i + 1))
                    break
                i += 1
            if seen_old != old_count or seen_new != new_count:
                errors.append(
                    '%s:%d: hunk counts say -%d +%d, body has -%d +%d'
                    % (patch, i, old_count, new_count, seen_old, seen_new))
            continue
        if line.startswith('\\'):
            i += 1
            continue
        if line.startswith('#') or line.strip() == '':
            i += 1
            continue
        errors.append('%s:%d: unexpected line outside a hunk' % (patch, i + 1))
        i += 1

    if files == 0:
        errors.append('%s: no file sections' % patch)

print('  %d patch(es), %d hunk(s) checked' % (len(patches), total_hunks))
for err in errors:
    print('  ' + err)
sys.exit(1 if errors else 0)
PY
}

# ----------------------------------------------------------------------- main
printf '== %s — offline repository gate\n' "$PROG"
printf '   repository: . (tracked files only)\n'

begin "shellcheck -S warning on every tracked shell script"
check_shellcheck
result $? "shellcheck"

begin "relative links and anchors in tracked markdown"
check_links
result $? "markdown links"

begin "trailing whitespace and CRLF in tracked .md/.sh"
check_whitespace
result $? "whitespace / CRLF"

begin "privacy and tracking scan"
check_privacy
result $? "privacy scan"

begin "structural validation of tracked .patch files"
check_patches
result $? "patch structure"

printf '\n== SUMMARY: %s check(s), %s failure(s)\n' "$CHECKS" "$FAILED"
if [ "$FAILED" -ne 0 ]; then
    printf 'RESULT: FAIL\n'
    exit 1
fi
printf 'RESULT: PASS\n'
exit 0
