#!/bin/sh
# Shared helpers for the T22 powersave PC-side test suite.
# Pure POSIX sh; no adb, no device access, no network.

# shellcheck shell=sh

PS_STAGE=${PS_STAGE:-$(cd "$(dirname "$0")/.." && pwd)}
PASS=0
FAIL=0
FAILED_NAMES=""

ok() {
    PASS=$((PASS + 1))
    printf '  ok  %s\n' "$1"
}

not_ok() {
    FAIL=$((FAIL + 1))
    FAILED_NAMES="$FAILED_NAMES $1"
    printf '  FAIL %s\n' "$1"
}

assert_eq() {
    _ae_desc=$1
    _ae_want=$2
    _ae_got=$3
    if [ "$_ae_want" = "$_ae_got" ]; then
        ok "$_ae_desc"
    else
        not_ok "$_ae_desc (want=[$_ae_want] got=[$_ae_got])"
    fi
}

assert_ne() {
    _an_desc=$1
    _an_a=$2
    _an_b=$3
    if [ "$_an_a" != "$_an_b" ]; then
        ok "$_an_desc"
    else
        not_ok "$_an_desc (both=[$_an_a])"
    fi
}

assert_file_has() {
    _af_desc=$1
    _af_file=$2
    _af_pat=$3
    if grep -q "$_af_pat" "$_af_file" 2>/dev/null; then
        ok "$_af_desc"
    else
        not_ok "$_af_desc (pattern [$_af_pat] not found in $_af_file)"
    fi
}

assert_file_not_has() {
    _af_desc=$1
    _af_file=$2
    _af_pat=$3
    if grep -q "$_af_pat" "$_af_file" 2>/dev/null; then
        not_ok "$_af_desc (pattern [$_af_pat] unexpectedly found in $_af_file)"
    else
        ok "$_af_desc"
    fi
}

assert_exists() {
    if [ -e "$2" ]; then
        ok "$1"
    else
        not_ok "$1 (missing $2)"
    fi
}

assert_not_exists() {
    if [ -e "$2" ]; then
        not_ok "$1 (unexpectedly present: $2)"
    else
        ok "$1"
    fi
}

# wait_until <tries> <cmd ...>: run <cmd> every 20 ms up to <tries> times.
wait_until() {
    _wu_tries=$1
    shift
    _wu_i=0
    while [ "$_wu_i" -lt "$_wu_tries" ]; do
        if "$@"; then
            return 0
        fi
        sleep 0.02
        _wu_i=$((_wu_i + 1))
    done
    return 1
}

finish_suite() {
    _fs_name=$1
    printf '%s: pass=%d fail=%d\n' "$_fs_name" "$PASS" "$FAIL"
    if [ "$FAIL" -gt 0 ]; then
        printf '%s failed assertions:%s\n' "$_fs_name" "$FAILED_NAMES"
        return 1
    fi
    return 0
}

state_value() {
    _sv_k=$1
    _sv_f=$2
    [ -r "$_sv_f" ] || return 1
    while IFS='=' read -r _sv_key _sv_val; do
        [ "$_sv_key" = "$_sv_k" ] && printf '%s\n' "$_sv_val"
    done < "$_sv_f"
}
