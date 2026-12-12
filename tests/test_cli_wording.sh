#!/bin/bash
# One wording per command-line error in every mode. The same error classes
# run through conn, cdc, metrics and all; each case must exit 255, print
# exactly one line "svlens <mode>: error: <message>" (nothing on stdout) and
# create nothing: it runs in an empty directory that must stay empty, and the
# fixture files it names must stay as they were.
#
# Usage (from the repo root): tests/test_cli_wording.sh <svlens binary>
set -euo pipefail

BIN="$1"
if [ ! -x "$BIN" ]; then
    echo "FAIL: missing binary: $BIN" >&2
    exit 1
fi
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"

SV="$(pwd)/tests/cdc/basic/02_missing_sync.sv"
TOP=missing_sync
[ -f "$SV" ] || { echo "FAIL: run from the repo root ($SV not found)" >&2; exit 1; }

# Root reads a mode-000 file and writes into a mode-555 directory, so the
# "Permission denied" cases only run for other users.
ROOT=0
[ "$(id -u)" -ne 0 ] || ROOT=1

W="$(mktemp -d "${TMPDIR:-/tmp}/svlens_cli_wording.XXXXXX")"
trap 'chmod -R u+rwX "$W" 2>/dev/null; rm -rf "$W"' EXIT
F="$W/fixtures"
NOPE="$F/does_not_exist"
unset SVLENS_WORDING_UNDEFINED
make_fixtures() {
    [ ! -d "$F" ] || chmod -R u+rwX "$F"
    rm -rf "$F"
    mkdir -p "$F/adir" "$F/ro"
    printf 'x\n' >"$F/plain"
    printf 'module bad(;\n' >"$F/bad.sv"
    printf 'x\n' >"$F/locked"
    ln -s loop_b "$F/loop_a"
    ln -s loop_a "$F/loop_b"
    ln -s nowhere "$F/dangling"
    # filelists with a problem inside
    printf -- '-I\n' >"$F/noval.f"
    printf '%s\n-F missing_inner.f\n' "$SV" >"$F/outer.f"
    printf -- '${SVLENS_WORDING_UNDEFINED}/a.sv\n' >"$F/env.f"
    chmod 000 "$F/locked"
    chmod 555 "$F/ro"
}
make_fixtures
fixtures_before="$(cd "$F" && find . | sort)"

CASES=0
FAILED=0

# expect <mode> <message> <svlens <mode> args...>
expect() {
    local mode="$1" message="$2"
    shift 2
    CASES=$((CASES + 1))
    local run="$W/run$CASES"
    mkdir "$run"
    set +e
    (cd "$run" && "$BIN" "$mode" "$@") >"$run.out" 2>"$run.err"
    local rc=$?
    set -e
    local want="svlens $mode: error: $message"
    local problems=()
    [ "$rc" -eq 255 ] || problems+=("exit $rc, expected 255")
    [ "$(cat "$run.err")" = "$want" ] || problems+=("stderr is not the one expected line")
    [ ! -s "$run.out" ] || problems+=("stdout is not empty")
    [ -z "$(ls -A "$run")" ] || problems+=("created: $(cd "$run" && find . -mindepth 1 | sort | tr '\n' ' ')")
    [ "$(cd "$F" && find . | sort)" = "$fixtures_before" ] || problems+=("changed the fixtures under $F")
    if [ "${#problems[@]}" -gt 0 ]; then
        FAILED=$((FAILED + 1))
        {
            echo "FAIL: svlens $mode $*"
            printf '  %s\n' "${problems[@]}"
            echo "  expected: $want"
            sed 's/^/  stderr:   /' "$run.err"
        } >&2
        make_fixtures
    fi
    rm -rf "$run" "$run.out" "$run.err"
}

# --- every mode, same arguments ---------------------------------------------
for mode in conn cdc metrics all; do
    # repeated single-value option, named as typed
    expect "$mode" "-o given more than once" --top "$TOP" "$SV" -o out -o out2
    expect "$mode" "--output given more than once" --top "$TOP" "$SV" --output out --output out2
    expect "$mode" "--output given more than once" --top "$TOP" "$SV" -o out --output out2
    expect "$mode" "-o given more than once" --top "$TOP" "$SV" --output=out -o out2
    expect "$mode" "--top given more than once" --top "$TOP" "$SV" -o out --top "$TOP"
    # a slang option (forwarded) given twice, named without the "=value" it
    # was given with
    expect "$mode" "--timescale given more than once" --top "$TOP" "$SV" -o out --timescale 1ns/1ps --timescale 1ps/1ps
    expect "$mode" "--timescale given more than once" --top "$TOP" "$SV" -o out --timescale=1ns/1ps --timescale=1ps/1ps
    expect "$mode" "--std given more than once" --top "$TOP" "$SV" -o out --std=1800-2017 --std=1800-2023

    # missing value: at the end of the command line, or followed by an option;
    # given again without a value, it is the missing value that is reported
    expect "$mode" "-o requires a value" --top "$TOP" "$SV" -o
    expect "$mode" "--output requires a value" --top "$TOP" "$SV" --output
    expect "$mode" "--top requires a value" "$SV" -o out --top
    expect "$mode" "--top requires a value" --top -o out "$SV"
    expect "$mode" "-o requires a value" --top "$TOP" "$SV" -o out -o
    # a slang option (forwarded) without its value
    expect "$mode" "-I requires a value" --top "$TOP" "$SV" -o out -I
    expect "$mode" "--timescale requires a value" --top "$TOP" "$SV" -o out --timescale

    # empty value
    expect "$mode" "--top requires a non-empty value" --top= "$SV" -o out
    expect "$mode" "--top requires a non-empty value" --top "" "$SV" -o out
    expect "$mode" "-o requires a non-empty value" --top "$TOP" "$SV" -o ""
    expect "$mode" "--output requires a non-empty value" --top "$TOP" "$SV" --output=
    expect "$mode" "-U requires a non-empty value" --top "$TOP" "$SV" -o out -U=
    # ... and a slang option given "" as the next argument (an unset "$INC")
    for option in -I -y -v -U --std --timescale --libext --suppress-warnings; do
        expect "$mode" "$option requires a non-empty value" --top "$TOP" "$SV" -o out "$option" ""
    done

    # unknown option (slang's own options are checked when compiling), and a
    # flag given a value
    expect "$mode" "unknown option '--bogus-option' (see 'svlens help $mode')" --top "$TOP" "$SV" -o out --bogus-option
    expect "$mode" "unknown option '--bogus-option' (see 'svlens help $mode')" --top "$TOP" "$SV" -o out --bogus-option=1
    expect "$mode" "--quiet does not take a value" --top "$TOP" "$SV" -o out --quiet=1

    # -f/-F: the filelist is an input file named by its option
    expect "$mode" "-f '$NOPE': cannot open file" --top "$TOP" -o out -f "$NOPE"
    expect "$mode" "-F '$F/adir': cannot open file: Is a directory" --top "$TOP" -o out -F "$F/adir"
    expect "$mode" "-f '$F/loop_a': cannot open file: Too many levels of symbolic links" --top "$TOP" -o out -f "$F/loop_a"
    [ "$ROOT" -eq 1 ] ||
        expect "$mode" "-f '$F/locked': cannot open file: Permission denied" --top "$TOP" -o out -f "$F/locked"
    expect "$mode" "-f requires a non-empty value" --top "$TOP" -o out -f ""
    expect "$mode" "-F requires a non-empty value" --top "$TOP" -o out -F ""
    expect "$mode" "-f requires a value" --top "$TOP" "$SV" -o out -f
    expect "$mode" "-F requires a value" --top "$TOP" "$SV" -F -o out
    # ... even when the mode takes the option after it and a source follows
    expect "$mode" "-F requires a value" --top "$TOP" -F -o out "$SV"
    expect "$mode" "-f requires a value" --top "$TOP" -o out -f -q "$SV"
    # ... and its content: "<option> '<path>': line <n>: <reason>"
    expect "$mode" "-f '$F/noval.f': line 1: -I requires a value" --top "$TOP" -o out -f "$F/noval.f"
    expect "$mode" "-f '$F/env.f': line 1: undefined environment variable 'SVLENS_WORDING_UNDEFINED'" \
        --top "$TOP" -o out -f "$F/env.f"
    expect "$mode" "-F '$F/missing_inner.f': cannot open file (referenced from $F/outer.f:2, resolved to '$F/missing_inner.f')" \
        --top "$TOP" -o out -f "$F/outer.f"

    # -o that cannot be a directory or cannot be created: checked before
    # compiling (bad.sv does not parse), and nothing is written
    for out in "$F/plain" "$F/plain/" "$F/plain/sub" "$F/plain/sub/deeper"; do
        expect "$mode" "cannot create output directory (-o) '$out': Not a directory" --top "$TOP" "$SV" -o "$out"
        expect "$mode" "cannot create output directory (-o) '$out': Not a directory" --top bad "$F/bad.sv" -o "$out"
    done
    for out in "$F/dangling" "$F/dangling/sub"; do
        expect "$mode" "cannot create output directory (-o) '$out': File exists" --top bad "$F/bad.sv" -o "$out"
    done
    if [ "$ROOT" -eq 0 ]; then
        for out in "$F/ro/sub" "$F/ro/sub/deeper"; do
            expect "$mode" "cannot create output directory (-o) '$out': Permission denied" --top bad "$F/bad.sv" -o "$out"
        done
    fi

    # missing --top
    expect "$mode" "--top <module> is required (see 'svlens help $mode')" "$SV" -o out
done

# --- a repeated mode-specific option ------------------------------------------
expect conn "--format given more than once" --top "$TOP" "$SV" -o out --format json --format md
expect cdc "--format given more than once" --top "$TOP" "$SV" -o out --format json --format md
expect metrics "--topk given more than once" --top "$TOP" "$SV" -o out --topk 1 --topk 2
expect all "--metrics-topk given more than once" --top "$TOP" "$SV" -o out --metrics-topk 1 --metrics-topk 2
expect all "--cdc-format given more than once" --top "$TOP" "$SV" -o out --cdc-format=json --cdc-format md
expect metrics "--topk requires a non-empty value" --top "$TOP" "$SV" -o out --topk=
expect all "--metrics-topk requires a non-empty value" --top "$TOP" "$SV" -o out --metrics-topk=
expect metrics "--format requires a value" --top "$TOP" "$SV" --format -o out
expect all "--conn-format requires a value" --top "$TOP" "$SV" --conn-format -o out
expect conn "--format requires a value" --top "$TOP" "$SV" -o out --format json --format
expect all "--conn-format requires a value" --top "$TOP" "$SV" -o out --conn-format json --conn-format

# --- the command line's syntax before any value, in every mode and in all ---------
# A bad value, then the option again or an option without its value.
expect conn "--depth given more than once" --top "$TOP" "$SV" -o out --depth x --depth 1
expect all "--conn-depth given more than once" --top "$TOP" "$SV" -o out --conn-depth x --conn-depth 1
expect conn "--format requires a value" --top "$TOP" "$SV" -o out --depth x --format
expect all "--conn-format requires a value" --top "$TOP" "$SV" -o out --conn-depth x --conn-format
expect cdc "--sync-stages given more than once" --top "$TOP" "$SV" -o out --sync-stages x --sync-stages 2
expect all "--cdc-sync-stages given more than once" --top "$TOP" "$SV" -o out --cdc-sync-stages x --cdc-sync-stages 2
expect cdc "--format requires a value" --top "$TOP" "$SV" -o out --sync-stages x --format
expect all "--cdc-format requires a value" --top "$TOP" "$SV" -o out --cdc-sync-stages x --cdc-format
expect metrics "--topk given more than once" --top "$TOP" "$SV" -o out --topk 0 --topk 1
expect all "--metrics-topk given more than once" --top "$TOP" "$SV" -o out --metrics-topk 0 --metrics-topk 1
expect metrics "--roots requires a value" --top "$TOP" "$SV" -o out --topk 0 --roots
expect all "--metrics-roots requires a value" --top "$TOP" "$SV" -o out --metrics-topk 0 --metrics-roots
# A value read with the command line comes before a missing --top; --top
# comes before the other values.
expect conn "--depth requires an integer >= -1, got 'x'" "$SV" -o out --depth x
expect all "--conn-depth requires an integer >= -1, got 'x'" "$SV" -o out --conn-depth x
expect cdc "--sync-stages requires an integer >= 2, got 'x'" "$SV" -o out --sync-stages x
expect all "--cdc-sync-stages requires an integer >= 2, got 'x'" "$SV" -o out --cdc-sync-stages x
expect metrics "--topk requires an integer >= 1, got '0'" "$SV" -o out --topk 0
expect all "--metrics-topk requires an integer >= 1, got '0'" "$SV" -o out --metrics-topk 0
expect cdc "--sync-stages requires an integer >= 2, got '1'" "$SV" -o out --sync-stages 1
# A whole number above the maximum is out of range, in every mode.
expect conn "--depth '99999999999' is out of range (maximum 2147483647)" "$SV" -o out --depth 99999999999
expect cdc "--sync-stages '99999999999' is out of range (maximum 2147483647)" "$SV" -o out --sync-stages 99999999999
expect metrics "--topk '99999999999' is out of range (maximum 2147483647)" "$SV" -o out --topk 99999999999
expect all "--metrics-max-for-unroll '99999999999' is out of range (maximum 2147483647)" \
    "$SV" -o out --metrics-max-for-unroll 99999999999
# A value outside an option's fixed set, worded the same in every mode.
expect conn "invalid --format 'bogus' (expected json, md, csv, table, dot, html, or all)" \
    --top "$TOP" "$SV" -o out --format bogus
expect cdc "invalid --format 'bogus' (expected md, json, html, sdc, waiver, or all)" \
    --top "$TOP" "$SV" -o out --format bogus
expect metrics "invalid --format 'bogus' (expected json, md, or all)" --top "$TOP" "$SV" -o out --format bogus
expect conn "invalid --fail-on 'bogus' (expected error, warn, info, or none)" \
    --top "$TOP" "$SV" -o out --fail-on bogus
expect metrics "invalid --roots 'bogus' (expected outputs, ffd, or all)" --top "$TOP" "$SV" -o out --roots bogus
expect cdc "--top <module> is required (see 'svlens help cdc')" "$SV" -o out --format bogus
expect all "--top <module> is required (see 'svlens help all')" "$SV" -o out --cdc-format bogus

# --- 'svlens all' checks every analysis's options before any input file -------
expect all "invalid --cdc-format 'bogus' (expected md, json, html, sdc, waiver, or all)" \
    --top "$TOP" "$SV" -o out --conn-waiver "$NOPE" --cdc-format bogus
expect all "invalid --metrics-roots 'bogus' (expected outputs, ffd, or all)" \
    --top "$TOP" "$SV" -o out --conn-waiver "$NOPE" --metrics-roots bogus
expect all "--metrics-topk requires an integer >= 1, got '0'" \
    --top "$TOP" "$SV" -o out --cdc-sdc "$NOPE" --metrics-topk 0
expect all "cannot create output directory (-o) '$F/plain/sub': Not a directory" \
    --top "$TOP" "$SV" -o "$F/plain/sub" --conn-waiver "$NOPE" --metrics-baseline "$NOPE"
# ... and then the files in the order conn, cdc, metrics
expect all "--conn-waiver '$NOPE': cannot open file" \
    --top "$TOP" "$SV" -o out --metrics-baseline "$F/adir" --cdc-sdc "$F/adir" --conn-waiver "$NOPE"

# --- a mode-specific flag given a value, and an unknown prefixed option ---------
expect conn "--check-synth does not take a value" --top "$TOP" "$SV" -o out --check-synth=1
expect cdc "--strict does not take a value" --top "$TOP" "$SV" -o out --strict=yes
expect metrics "--emit-cones does not take a value" --top "$TOP" "$SV" -o out --emit-cones=1
expect all "--conn-check-synth does not take a value" --top "$TOP" "$SV" -o out --conn-check-synth=1
expect all "--cdc-strict does not take a value" --top "$TOP" "$SV" -o out --cdc-strict=yes
expect all "--metrics-emit-cones does not take a value" --top "$TOP" "$SV" -o out --metrics-emit-cones=1
expect all "unknown option '--conn-bogus' (svlens conn has no option '--bogus'; see 'svlens help conn')" \
    --top "$TOP" "$SV" -o out --conn-bogus

# --- every input-file option of every mode --------------------------------------
# input_file <mode> <option as typed>
input_file() {
    local mode="$1" option="$2"
    expect "$mode" "$option '$NOPE': cannot open file" --top "$TOP" "$SV" -o out "$option" "$NOPE"
    expect "$mode" "$option '$F/adir': cannot open file: Is a directory" --top "$TOP" "$SV" -o out "$option" "$F/adir"
    expect "$mode" "$option '$F/loop_a': cannot open file: Too many levels of symbolic links" \
        --top "$TOP" "$SV" -o out "$option" "$F/loop_a"
    [ "$ROOT" -eq 1 ] ||
        expect "$mode" "$option '$F/locked': cannot open file: Permission denied" --top "$TOP" "$SV" -o out "$option" "$F/locked"
    expect "$mode" "$option requires a non-empty value" --top "$TOP" "$SV" -o out "$option="
    expect "$mode" "$option requires a non-empty value" --top "$TOP" "$SV" -o out "$option" ""
    expect "$mode" "$option requires a value" --top "$TOP" "$SV" -o out "$option"
    # after '=' the value is the value, whatever it starts with
    expect "$mode" "$option '-w': cannot open file" --top "$TOP" "$SV" -o out "$option=-w"
    # a path is shown as typed, even when it holds option-like text
    expect "$mode" "$option '$F/x --expect y': cannot open file" --top "$TOP" "$SV" -o out "$option" "$F/x --expect y"
    # input files are checked before slang's options, as in every mode
    expect "$mode" "$option '$NOPE': cannot open file" --top "$TOP" "$SV" -o out --bogus-option "$option" "$NOPE"
}
for option in --waiver --expect --convention --user-rules --diff; do
    input_file conn "$option"
    input_file all "--conn-${option#--}"
done
for option in --sdc --waiver --clock-yaml; do
    input_file cdc "$option"
    input_file all "--cdc-${option#--}"
done
# cdc's own --cdc-config keeps its name in 'svlens all'
input_file cdc --cdc-config
input_file all --cdc-config
input_file metrics --baseline
input_file all --metrics-baseline

if [ "$FAILED" -gt 0 ]; then
    echo "FAIL: $FAILED of $CASES cases" >&2
    exit 1
fi
echo "PASS: $CASES cases: every mode words each command-line error the same way"
