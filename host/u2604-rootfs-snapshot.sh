#!/bin/sh
# u2604-rootfs-snapshot.sh — versioned, checksum-verified snapshots of the
# sparse ext4 rootfs.img that backs the ubuntu2604 Droidspaces container.
#
# Runs ON THE ANDROID HOST as root. It never calls adb, never flashes a
# partition and never writes outside IMG, SNAP_ROOT and its own temp files.
#
# SUBCOMMANDS
#   create   [--tag NAME] [--mode fast|zstd] [--dry-run]
#   list
#   verify   SNAP_ID|latest|--all [--dry-run]
#   rollback SNAP_ID|latest [--dry-run]
#
# SAFETY
#   * refuses to touch the image while it is attached to a loop device or
#     mounted (a running container would be corrupted)
#   * checks free space before copying or decompressing
#   * writes <payload>.sha256 and re-reads it before a snapshot is accepted
#   * rollback keeps the current image as rollback-backup-<utc> first
#
# ENV
#   CTR=ubuntu2604
#   IMG=/data/local/Droidspaces/Containers/$CTR/rootfs.img
#   SNAP_ROOT=/data/local/Droidspaces/Snapshots/$CTR
#   DS / BB / ZSTD / GZIP override tool paths
#
# fast mode uses cp --reflink=auto with a sparse fallback; zstd mode uses
# zstd -T0 and falls back to gzip when zstd is unavailable.
set -eu

PROG=$(basename "$0")

CTR=${CTR:-ubuntu2604}
IMG=${IMG:-/data/local/Droidspaces/Containers/$CTR/rootfs.img}
SNAP_ROOT=${SNAP_ROOT:-/data/local/Droidspaces/Snapshots/$CTR}
DS=${DS:-/data/local/Droidspaces/bin/droidspaces}
BB=${BB:-/data/local/Droidspaces/bin/busybox}
ZSTD=${ZSTD:-zstd}
GZIP=${GZIP:-gzip}

CMD=""
TAG=""
MODE=${MODE:-fast}
TARGET=""
ALL=0
DRY=0

# headroom in KiB kept free on top of the estimate
HEADROOM_KB=262144
# restore temp + safety backup: two full copies, plus 10 %
ROLLBACK_NUM=22
ROLLBACK_DEN=10

TMP_RESTORE=""
LOCK_DIR=""

usage() {
    sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

die() {
    printf '%s: error: %s\n' "$PROG" "$*" >&2
    exit 1
}

warn() {
    printf '%s: warning: %s\n' "$PROG" "$*" >&2
}

say() {
    printf '== %s\n' "$*"
}

cleanup() {
    if [ -n "$TMP_RESTORE" ]; then
        rm -f "$TMP_RESTORE" 2>/dev/null || true
    fi
    if [ -n "$LOCK_DIR" ]; then
        rmdir "$LOCK_DIR" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'exit 130' HUP INT TERM

# --------------------------------------------------------------- small helpers
meta_get() {
    # meta_get FILE KEY
    sed -n "s/^$2=//p" "$1" 2>/dev/null | sed -n '1p'
}

file_size() {
    if stat -c %s "$1" >/dev/null 2>&1; then
        stat -c %s "$1"
    else
        ls -ln "$1" | awk '{print $5}'
    fi
}

disk_kb() {
    du -k "$1" 2>/dev/null | awk 'NR==1 {print $1}'
}

free_kb() {
    fk_kb=$(df -Pk "$1" 2>/dev/null | awk 'END {print $4}')
    if [ -z "$fk_kb" ]; then
        fk_kb=$(df -k "$1" 2>/dev/null | awk 'END {print $4}')
    fi
    printf '%s\n' "$fk_kb"
}

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    elif [ -x "$BB" ]; then
        "$BB" sha256sum "$1" | awk '{print $1}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    else
        die "no sha256 tool (sha256sum / busybox / shasum)"
    fi
}

find_payload() {
    # find_payload DIR -> payload basename on stdout
    for fp in "$1"/rootfs.img "$1"/rootfs.img.zst "$1"/rootfs.img.gz; do
        if [ -f "$fp" ]; then
            printf '%s\n' "${fp##*/}"
            return 0
        fi
    done
    return 1
}

existing_parent() {
    ep_dir=$1
    while [ ! -d "$ep_dir" ]; do
        ep_dir=$(dirname "$ep_dir")
    done
    printf '%s\n' "$ep_dir"
}

sanitize_tag() {
    # keep the tag filesystem-safe; tr -c turns everything else into '-'
    printf '%s' "$1" | tr -c 'A-Za-z0-9._-' '-' | sed 's/-\{2,\}/-/g; s/^-//; s/-$//'
}

copy_fast() {
    # copy_fast SRC DST — reflink first, sparse-preserving fallbacks after
    if cp --reflink=auto --sparse=always "$1" "$2" 2>/dev/null; then
        return 0
    fi
    rm -f "$2"
    if cp --sparse=always "$1" "$2" 2>/dev/null; then
        return 0
    fi
    rm -f "$2"
    if dd if="$1" of="$2" bs=1M conv=sparse 2>/dev/null; then
        return 0
    fi
    rm -f "$2"
    warn "no sparse-aware copy tool; plain cp may materialise holes"
    cp "$1" "$2"
}

# ------------------------------------------------------------ safety preflight
# show_reports_running NAME SHOW_TEXT
# Detects whether container NAME is listed as running by `droidspaces show`.
# Both the v7.4.0 and v7.6.0 CLI print a box-drawn table (name + PID) with no
# "RUNNING" word on each row, and v7.6.0 also supports `--json show`
# ({"total":..,"running":[{"name":"..","pid":..}]}) plus the info line
# "Container: NAME (RUNNING)". A plain grep for running/started/up therefore
# produced a false negative on every running table row.
show_reports_running() {
    _srr_name=$1
    _srr_text=$2
    _srr_clean=$(printf '%s\n' "$_srr_text" | tr -d '\r')

    # JSON output (`show --json`): only a `"name":"NAME"` entry decides;
    # an empty "running":[] array or a name mentioned elsewhere must not.
    if printf '%s\n' "$_srr_clean" | grep -q '"running"[[:space:]]*:'; then
        if printf '%s\n' "$_srr_clean" \
            | grep -Eq '"name"[[:space:]]*:[[:space:]]*"'"$_srr_name"'"([^A-Za-z0-9._-]|$)'; then
            return 0
        fi
        return 1
    fi

    # Human table (v7.4.0 and v7.6.0): │ NAME │ PID │ (or ASCII pipes).
    if printf '%s\n' "$_srr_clean" \
        | grep -Eq "(^|[^A-Za-z0-9._-])${_srr_name}[[:space:]]*[│|][[:space:]]*[0-9]+"; then
        return 0
    fi

    # info-style line: Container: NAME (RUNNING).
    if printf '%s\n' "$_srr_clean" \
        | grep -Eq "(^|[^A-Za-z0-9._-])${_srr_name}([^A-Za-z0-9._-]|$).*\(RUNNING\)([^A-Za-z]|$)"; then
        return 0
    fi
    return 1
}

check_stopped() {
    [ -f "$IMG" ] || die "image not found: $IMG"

    if command -v losetup >/dev/null 2>&1; then
        if losetup -j "$IMG" 2>/dev/null | grep -q .; then
            die "image is attached to a loop device; stop the container first"
        fi
        if losetup -a 2>/dev/null | grep -Fq "$IMG"; then
            die "image is attached to a loop device; stop the container first"
        fi
    fi

    if grep -Fq "$IMG" /proc/mounts 2>/dev/null; then
        die "image is mounted; stop the container first"
    fi

    if [ -x "$DS" ]; then
        ds_out=$("$DS" show 2>/dev/null || true)
        if [ -n "$ds_out" ]; then
            if show_reports_running "$CTR" "$ds_out"; then
                die "droidspaces reports $CTR as running; stop it first"
            fi
        fi
    fi
}

check_space() {
    # check_space NEED_KB DIR
    cs_dir=$(existing_parent "$2")
    cs_avail=$(free_kb "$cs_dir")
    [ -n "$cs_avail" ] || die "cannot determine free space for $cs_dir"
    if [ "$cs_avail" -lt "$1" ]; then
        die "insufficient space on $cs_dir: need $1 KiB, have $cs_avail KiB"
    fi
}

acquire_lock() {
    mkdir -p "$SNAP_ROOT"
    LOCK_DIR=$SNAP_ROOT/.snapshot.lock
    if ! mkdir "$LOCK_DIR" 2>/dev/null; then
        LOCK_DIR=""
        die "another snapshot operation holds $SNAP_ROOT/.snapshot.lock (remove it if stale)"
    fi
}

# ------------------------------------------------------------- id / resolution
next_id() {
    ni_base=$(date -u +%Y%m%dT%H%M%SZ)
    if [ -n "$TAG" ]; then
        ni_base="$ni_base-$TAG"
    fi
    ni_id=$ni_base
    ni_n=2
    while [ -e "$SNAP_ROOT/$ni_id" ]; do
        ni_id="$ni_base-$ni_n"
        ni_n=$((ni_n + 1))
    done
    printf '%s\n' "$ni_id"
}

resolve_snapshot() {
    # resolve_snapshot ID|latest -> resolved basename on stdout
    rs_id=$1
    if [ "$rs_id" = "latest" ]; then
        rs_last=""
        for rs_d in "$SNAP_ROOT"/*; do
            [ -d "$rs_d" ] || continue
            case "${rs_d##*/}" in
                rollback-backup-*) continue ;;
            esac
            rs_last=$rs_d
        done
        [ -n "$rs_last" ] || die "no snapshots in $SNAP_ROOT"
        printf '%s\n' "${rs_last##*/}"
        return 0
    fi
    if [ -d "$SNAP_ROOT/$rs_id" ]; then
        printf '%s\n' "$rs_id"
        return 0
    fi
    rs_hits=0
    rs_match=""
    for rs_d in "$SNAP_ROOT"/*; do
        [ -d "$rs_d" ] || continue
        rs_b=${rs_d##*/}
        case "$rs_b" in
            "$rs_id"*)
                rs_hits=$((rs_hits + 1))
                rs_match=$rs_b
                ;;
        esac
    done
    if [ "$rs_hits" -eq 1 ]; then
        printf '%s\n' "$rs_match"
        return 0
    fi
    if [ "$rs_hits" -gt 1 ]; then
        die "snapshot prefix '$rs_id' is ambiguous ($rs_hits matches)"
    fi
    die "snapshot not found: $rs_id"
}

# ------------------------------------------------------------------- integrity
verify_snapshot() {
    # verify_snapshot DIR -> 0 when payload, sidecar and compressor all check out
    vs_dir=$1
    vs_name=${vs_dir##*/}
    vs_payload=$(meta_get "$vs_dir/meta.env" PAYLOAD)
    if [ -z "$vs_payload" ]; then
        vs_payload=$(find_payload "$vs_dir") || vs_payload=""
    fi
    if [ -z "$vs_payload" ] || [ ! -f "$vs_dir/$vs_payload" ]; then
        printf '  FAIL %s: payload missing\n' "$vs_name"
        return 1
    fi
    if [ ! -f "$vs_dir/$vs_payload.sha256" ]; then
        printf '  FAIL %s: %s.sha256 missing\n' "$vs_name" "$vs_payload"
        return 1
    fi
    vs_want=$(awk 'NR==1 {print $1}' "$vs_dir/$vs_payload.sha256")
    vs_want_name=$(awk 'NR==1 {print $2}' "$vs_dir/$vs_payload.sha256")
    if [ -n "$vs_want_name" ] && [ "$vs_want_name" != "$vs_payload" ]; then
        printf '  FAIL %s: sidecar names %s, payload is %s\n' \
            "$vs_name" "$vs_want_name" "$vs_payload"
        return 1
    fi
    if [ "$DRY" = "1" ]; then
        printf '  would verify %s (%s, %s)\n' "$vs_name" "$vs_payload" "$vs_want"
        return 0
    fi
    printf '  verifying %s (%s)\n' "$vs_name" "$vs_payload"
    vs_got=$(sha256_file "$vs_dir/$vs_payload")
    if [ "$vs_got" != "$vs_want" ]; then
        printf '  FAIL %s: checksum mismatch\n' "$vs_name"
        return 1
    fi
    case "$vs_payload" in
        *.zst)
            if command -v "$ZSTD" >/dev/null 2>&1; then
                "$ZSTD" -t -q "$vs_dir/$vs_payload" || {
                    printf '  FAIL %s: zstd stream is corrupt\n' "$vs_name"
                    return 1
                }
            else
                warn "$ZSTD not found; skipped zstd stream test for $vs_name"
            fi
            ;;
        *.gz)
            if command -v "$GZIP" >/dev/null 2>&1; then
                "$GZIP" -t "$vs_dir/$vs_payload" || {
                    printf '  FAIL %s: gzip stream is corrupt\n' "$vs_name"
                    return 1
                }
            else
                warn "$GZIP not found; skipped gzip stream test for $vs_name"
            fi
            ;;
    esac
    printf '  OK   %s (%s)\n' "$vs_name" "$vs_payload"
    return 0
}

write_sidecar() {
    # write_sidecar PAYLOAD_PATH PAYLOAD_NAME
    ws_hash=$(sha256_file "$1")
    [ -n "$ws_hash" ] || die "sha256 produced no output for $1"
    printf '%s  %s\n' "$ws_hash" "$2" > "$1.sha256.tmp"
    mv -f "$1.sha256.tmp" "$1.sha256"
    printf '%s\n' "$ws_hash"
}

# -------------------------------------------------------------------- commands
cmd_create() {
    if [ -n "$TAG" ]; then
        TAG=$(sanitize_tag "$TAG")
        [ -n "$TAG" ] || die "--tag became empty after sanitising"
    fi
    check_stopped

    cc_kb=$(disk_kb "$IMG")
    [ -n "$cc_kb" ] && [ "$cc_kb" -gt 0 ] || die "cannot size $IMG"
    cc_need=$((cc_kb * 11 / 10 + HEADROOM_KB))
    check_space "$cc_need" "$SNAP_ROOT"

    cc_id=$(next_id)
    cc_payload=rootfs.img
    if [ "$MODE" = "zstd" ]; then
        cc_payload=rootfs.img.zst
    fi

    say "snapshot plan"
    printf '   image      : %s (%s KiB on disk)\n' "$IMG" "$cc_kb"
    printf '   snapshot   : %s/%s\n' "$SNAP_ROOT" "$cc_id"
    printf '   mode       : %s (%s)\n' "$MODE" "$cc_payload"
    printf '   space need : %s KiB (estimate + headroom)\n' "$cc_need"

    if [ "$DRY" = "1" ]; then
        say "dry-run: nothing written"
        return 0
    fi

    acquire_lock
    mkdir -p "$SNAP_ROOT/$cc_id"
    cc_dir=$SNAP_ROOT/$cc_id
    cc_partial=$cc_dir/.payload.partial
    rm -f "$cc_partial"

    # The hash of the *uncompressed* image is what a rollback must reproduce.
    # In fast mode the payload is byte-identical, so hash it once below.
    cc_image_hash=""
    if [ "$MODE" = "zstd" ]; then
        cc_image_hash=$(sha256_file "$IMG")
        [ -n "$cc_image_hash" ] || die "sha256 of source image failed"
    fi

    if [ "$MODE" = "zstd" ]; then
        if command -v "$ZSTD" >/dev/null 2>&1; then
            say "compressing with zstd -T0"
            if ! "$ZSTD" -T0 -q -f -o "$cc_partial" "$IMG"; then
                warn "zstd failed; falling back to gzip"
                rm -f "$cc_partial"
                cc_payload=rootfs.img.gz
                command -v "$GZIP" >/dev/null 2>&1 || die "neither zstd nor gzip works"
                "$GZIP" -6 -c "$IMG" > "$cc_partial" || die "gzip failed"
            fi
        else
            warn "$ZSTD not found; falling back to gzip"
            cc_payload=rootfs.img.gz
            command -v "$GZIP" >/dev/null 2>&1 || die "neither zstd nor gzip available"
            "$GZIP" -6 -c "$IMG" > "$cc_partial" || die "gzip failed"
        fi
    else
        say "copying with cp --reflink=auto (sparse fallback)"
        copy_fast "$IMG" "$cc_partial" || die "copy failed"
    fi

    chmod 600 "$cc_partial" 2>/dev/null || true
    mv -f "$cc_partial" "$cc_dir/$cc_payload" || die "cannot finalise payload"

    say "writing and verifying sidecar"
    cc_hash=$(write_sidecar "$cc_dir/$cc_payload" "$cc_payload")
    cc_check=$(sha256_file "$cc_dir/$cc_payload")
    if [ "$cc_hash" != "$cc_check" ]; then
        rm -rf "$cc_dir"
        die "sidecar verification failed; incomplete snapshot removed"
    fi
    if [ -z "$cc_image_hash" ]; then
        cc_image_hash=$cc_hash
    fi

    cc_apparent=$(file_size "$cc_dir/$cc_payload")
    cc_disk=$(disk_kb "$cc_dir/$cc_payload")
    {
        printf 'ID=%s\n' "$cc_id"
        printf 'CREATED_UTC=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        printf 'ROLE=snapshot\n'
        printf 'SOURCE_IMAGE=%s\n' "$IMG"
        printf 'SOURCE_SHA256=%s\n' "$cc_image_hash"
        printf 'IMAGE_SHA256=%s\n' "$cc_image_hash"
        printf 'MODE=%s\n' "$MODE"
        printf 'PAYLOAD=%s\n' "$cc_payload"
        printf 'PAYLOAD_SHA256=%s\n' "$cc_hash"
        printf 'APPARENT_BYTES=%s\n' "$cc_apparent"
        printf 'DISK_KIB=%s\n' "$cc_disk"
    } > "$cc_dir/meta.env.tmp"
    mv -f "$cc_dir/meta.env.tmp" "$cc_dir/meta.env"
    sync

    say "snapshot created"
    printf '   id      : %s\n' "$cc_id"
    printf '   payload : %s (%s KiB on disk)\n' "$cc_payload" "$cc_disk"
    printf '   sha256  : %s\n' "$cc_hash"
}

cmd_list() {
    if [ ! -d "$SNAP_ROOT" ]; then
        say "no snapshot directory yet: $SNAP_ROOT"
        return 0
    fi
    printf '%-30s %-5s %-16s %-12s %s\n' \
        "SNAPSHOT" "MODE" "PAYLOAD" "DISK_KIB" "STATUS"
    cl_found=0
    for cl_d in "$SNAP_ROOT"/*; do
        [ -d "$cl_d" ] || continue
        cl_found=1
        cl_id=${cl_d##*/}
        cl_mode=$(meta_get "$cl_d/meta.env" MODE)
        cl_payload=$(meta_get "$cl_d/meta.env" PAYLOAD)
        if [ -z "$cl_payload" ]; then
            cl_payload=$(find_payload "$cl_d") || cl_payload=""
        fi
        [ -n "$cl_mode" ] || cl_mode="?"
        if [ -z "$cl_payload" ] || [ ! -f "$cl_d/$cl_payload" ]; then
            cl_disk="-"
            cl_state="MISSING"
        else
            cl_disk=$(disk_kb "$cl_d/$cl_payload")
            if [ -f "$cl_d/$cl_payload.sha256" ]; then
                cl_state="OK"
            else
                cl_state="NO-SHA"
            fi
        fi
        printf '%-30s %-5s %-16s %-12s %s\n' \
            "$cl_id" "$cl_mode" "${cl_payload:-?}" "${cl_disk:-?}" "$cl_state"
    done
    if [ "$cl_found" = "0" ]; then
        say "no snapshots in $SNAP_ROOT"
    fi
}

cmd_verify() {
    cv_fail=0
    cv_total=0
    if [ "$ALL" = "1" ]; then
        [ -d "$SNAP_ROOT" ] || die "no snapshot directory: $SNAP_ROOT"
        for cv_d in "$SNAP_ROOT"/*; do
            [ -d "$cv_d" ] || continue
            cv_total=$((cv_total + 1))
            verify_snapshot "$cv_d" || cv_fail=$((cv_fail + 1))
        done
        [ "$cv_total" -gt 0 ] || die "no snapshots in $SNAP_ROOT"
    else
        [ -n "$TARGET" ] || die "verify needs SNAP_ID|latest or --all"
        cv_id=$(resolve_snapshot "$TARGET")
        cv_total=1
        verify_snapshot "$SNAP_ROOT/$cv_id" || cv_fail=$((cv_fail + 1))
    fi
    if [ "$cv_fail" -ne 0 ]; then
        printf 'verify: %s of %s snapshot(s) FAILED\n' "$cv_fail" "$cv_total" >&2
        return 1
    fi
    printf 'verify: %s snapshot(s) OK\n' "$cv_total"
    return 0
}

cmd_rollback() {
    [ -n "$TARGET" ] || die "rollback needs SNAP_ID|latest"
    rb_id=$(resolve_snapshot "$TARGET")
    rb_dir=$SNAP_ROOT/$rb_id
    rb_payload=$(meta_get "$rb_dir/meta.env" PAYLOAD)
    if [ -z "$rb_payload" ]; then
        rb_payload=$(find_payload "$rb_dir") || rb_payload=""
    fi
    [ -n "$rb_payload" ] || die "snapshot $rb_id has no payload"

    say "rollback source"
    printf '   snapshot : %s\n' "$rb_id"
    printf '   payload  : %s\n' "$rb_payload"
    verify_snapshot "$rb_dir" || die "refusing to roll back from an unverified snapshot"

    check_stopped

    rb_kb=$(disk_kb "$IMG")
    [ -n "$rb_kb" ] && [ "$rb_kb" -gt 0 ] || die "cannot size $IMG"
    rb_need=$((rb_kb * ROLLBACK_NUM / ROLLBACK_DEN + HEADROOM_KB))
    check_space "$rb_need" "$SNAP_ROOT"

    rb_stamp=$(date -u +%Y%m%dT%H%M%SZ)
    rb_backup="rollback-backup-$rb_stamp"
    rb_n=2
    while [ -e "$SNAP_ROOT/$rb_backup" ]; do
        rb_backup="rollback-backup-$rb_stamp-$rb_n"
        rb_n=$((rb_n + 1))
    done

    printf '   backup   : %s\n' "$rb_backup"
    printf '   space    : %s KiB needed (backup + restore temp)\n' "$rb_need"

    if [ "$DRY" = "1" ]; then
        say "dry-run: nothing written"
        return 0
    fi

    acquire_lock
    mkdir -p "$SNAP_ROOT/$rb_backup" || die "cannot create backup directory"
    rb_bdir=$SNAP_ROOT/$rb_backup

    say "preserving current image as $rb_backup"
    if ! copy_fast "$IMG" "$rb_bdir/rootfs.img"; then
        rm -rf "$rb_bdir"
        die "safety backup failed; rollback aborted"
    fi
    chmod 600 "$rb_bdir/rootfs.img" 2>/dev/null || true
    rb_bhash=$(write_sidecar "$rb_bdir/rootfs.img" "rootfs.img")
    {
        printf 'ID=%s\n' "$rb_backup"
        printf 'CREATED_UTC=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        printf 'ROLE=pre-rollback\n'
        printf 'SOURCE_IMAGE=%s\n' "$IMG"
        printf 'MODE=fast\n'
        printf 'PAYLOAD=rootfs.img\n'
        printf 'PAYLOAD_SHA256=%s\n' "$rb_bhash"
        printf 'IMAGE_SHA256=%s\n' "$rb_bhash"
        printf 'RESTORED_FROM=%s\n' "$rb_id"
    } > "$rb_bdir/meta.env.tmp"
    mv -f "$rb_bdir/meta.env.tmp" "$rb_bdir/meta.env"

    say "restoring $rb_payload"
    TMP_RESTORE=$IMG.restore.$$
    rm -f "$TMP_RESTORE"
    case "$rb_payload" in
        *.zst)
            command -v "$ZSTD" >/dev/null 2>&1 || die "$ZSTD not found; cannot decompress snapshot"
            "$ZSTD" -d -q -c "$rb_dir/$rb_payload" > "$TMP_RESTORE" || die "zstd decompression failed"
            ;;
        *.gz)
            command -v "$GZIP" >/dev/null 2>&1 || die "$GZIP not found; cannot decompress snapshot"
            "$GZIP" -d -c "$rb_dir/$rb_payload" > "$TMP_RESTORE" || die "gzip decompression failed"
            ;;
        *)
            copy_fast "$rb_dir/$rb_payload" "$TMP_RESTORE" || die "restore copy failed"
            ;;
    esac

    rb_want=$(meta_get "$rb_dir/meta.env" IMAGE_SHA256)
    if [ -z "$rb_want" ]; then
        case "$rb_payload" in
            rootfs.img) rb_want=$(awk 'NR==1 {print $1}' "$rb_dir/$rb_payload.sha256") ;;
            *) die "snapshot $rb_id has no IMAGE_SHA256; cannot verify a decompressed restore" ;;
        esac
    fi
    rb_got=$(sha256_file "$TMP_RESTORE")
    if [ "$rb_want" != "$rb_got" ]; then
        rm -f "$TMP_RESTORE"
        TMP_RESTORE=""
        die "restored image checksum mismatch; original image untouched"
    fi

    chmod 600 "$TMP_RESTORE" 2>/dev/null || true
    mv -f "$TMP_RESTORE" "$IMG" || die "cannot replace $IMG"
    TMP_RESTORE=""
    chcon u:object_r:vold_data_file:s0 "$IMG" 2>/dev/null || true
    sync

    say "rollback complete"
    printf '   image    : %s\n' "$IMG"
    printf '   from     : %s\n' "$rb_id"
    printf '   backup   : %s\n' "$rb_backup"
    printf '   sha256   : %s\n' "$rb_got"
}

# ---------------------------------------------------------------------- driver
while [ $# -gt 0 ]; do
    case "$1" in
        create|list|verify|rollback)
            [ -z "$CMD" ] || die "only one subcommand is allowed"
            CMD=$1
            shift
            ;;
        --dry-run)
            DRY=1
            shift
            ;;
        --all)
            ALL=1
            shift
            ;;
        --mode)
            [ $# -ge 2 ] || die "--mode needs an argument"
            MODE=$2
            shift 2
            ;;
        --mode=*)
            MODE=${1#*=}
            shift
            ;;
        --tag)
            [ $# -ge 2 ] || die "--tag needs an argument"
            TAG=$2
            shift 2
            ;;
        --tag=*)
            TAG=${1#*=}
            shift
            ;;
        -h|--help)
            usage
            ;;
        -*)
            die "unknown option: $1 (try --help)"
            ;;
        *)
            [ -z "$TARGET" ] || die "unexpected argument: $1"
            TARGET=$1
            shift
            ;;
    esac
done

[ -n "$CMD" ] || usage

case "$MODE" in
    fast|zstd) ;;
    *) die "unsupported --mode '$MODE' (fast|zstd)" ;;
esac

case "$CMD" in
    create) cmd_create ;;
    list) cmd_list ;;
    verify) cmd_verify ;;
    rollback) cmd_rollback ;;
esac
