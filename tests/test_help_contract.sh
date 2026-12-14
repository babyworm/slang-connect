#!/bin/bash
set -euo pipefail

SVLENS_BINARY="$1"

if [ ! -x "$SVLENS_BINARY" ]; then
    echo "FAIL: missing binary: $SVLENS_BINARY" >&2
    exit 1
fi

require_token() {
    local haystack="$1"
    local token="$2"
    local label="$3"
    if ! grep -Fq -- "$token" <<<"$haystack"; then
        echo "FAIL: missing '$token' in $label" >&2
        exit 1
    fi
}

ROOT_HELP="$($SVLENS_BINARY --help)"
require_token "$ROOT_HELP" "svlens help [conn|cdc|metrics|all]" "root help"
require_token "$ROOT_HELP" "Quick start:" "root help"
require_token "$ROOT_HELP" "Docs:" "root help"
# root-18: the docs pointer must work for an installed binary, not only in a checkout.
require_token "$ROOT_HELP" "share/doc/svlens" "root help"
require_token "$ROOT_HELP" "https://github.com/babyworm/svlens/tree/main/docs" "root help"
require_token "$ROOT_HELP" "Product boundary:" "root help"

CONN_HELP="$($SVLENS_BINARY help conn)"
for token in "Required:" "Common:" "Outputs:" "Examples:" "Exit Codes:" "Limitations:" "Notes:" "Docs:"; do
    require_token "$CONN_HELP" "$token" "conn help"
done
require_token "$CONN_HELP" "docs/schema/connect_report.md" "conn help"

CDC_HELP="$($SVLENS_BINARY help cdc)"
for token in "Required:" "Common:" "Outputs:" "Examples:" "Exit Codes:" "Limitations:" "Notes:" "Docs:"; do
    require_token "$CDC_HELP" "$token" "cdc help"
done
require_token "$CDC_HELP" "docs/schema/cdc_report.md" "cdc help"
require_token "$CDC_HELP" "--sgdc <file>" "cdc help"

METRICS_HELP="$($SVLENS_BINARY help metrics)"
for token in "Required:" "Common:" "Metrics-specific:" "Outputs:" "Examples:" "Exit Codes:" "Limitations:" "Notes:" "Docs:"; do
    require_token "$METRICS_HELP" "$token" "metrics help"
done
require_token "$METRICS_HELP" "docs/schema/metrics_report.md" "metrics help"
require_token "$METRICS_HELP" "svlens metrics v0.5.1" "metrics help"
# Both baseline warnings that cli-help.md and the schema describe.
require_token "$METRICS_HELP" "by another svlens version is compared with a warning" "metrics help"
require_token "$METRICS_HELP" "not record those options" "metrics help"

ALL_HELP="$($SVLENS_BINARY all --help)"
for token in "Required:" "Common:" "Outputs:" "Examples:" "Exit Codes:" "Limitations:" "Notes:" "Docs:"; do
    require_token "$ALL_HELP" "$token" "all help"
done
require_token "$ALL_HELP" "svlens all v0.5.1" "all help"
require_token "$ALL_HELP" "metrics_report.json" "all help"

# Backward compat: 'both' still works as alias
BOTH_ALIAS="$($SVLENS_BINARY help both)"
require_token "$BOTH_ALIAS" "svlens all v0.5.1" "both alias"
require_token "$BOTH_ALIAS" "Exit Codes:" "both alias"

# root-15: one usage form per mode, identical in root help and the mode's help;
# all mode shows the --metrics-* prefix.
for mode in conn cdc metrics all; do
    line="$(grep -E "^  svlens $mode \[OPTIONS\]" <<<"$ROOT_HELP")"
    [ -n "$line" ] || { echo "FAIL: root help has no usage line for $mode" >&2; exit 1; }
    require_token "$line" "{-f <filelist> | <SV_FILES...>}" "root usage for $mode"
    require_token "$("$SVLENS_BINARY" help "$mode")" "$line" "svlens help $mode usage"
done
require_token "$ROOT_HELP" "[--metrics-* ...]" "root help all usage"

# root-13 / all-12: the all help states the exit and output contract.
for token in "255     Error" "1-254" "--metrics-fail-on-regression" "svlens_summary.json" "conn/" "cdc/" \
    "metrics/metrics_report.json" "Output root (default: ./svlens_reports)" "--cdc-config" "--metrics-<option>"; do
    require_token "$ALL_HELP" "$token" "all help"
done
if grep -Fq "capped at 255" <<<"$ALL_HELP"; then
    echo "FAIL: all help still says 'capped at 255'" >&2
    exit 1
fi
# 'help both' is the same page as 'help all'.
if [ "$BOTH_ALIAS" != "$("$SVLENS_BINARY" help all)" ]; then
    echo "FAIL: 'svlens help both' differs from 'svlens help all'" >&2
    exit 1
fi

# gap-11: uniform subcommand help pages.
for mode in conn cdc metrics all; do
    page="$("$SVLENS_BINARY" help "$mode")"
    require_token "$(head -1 <<<"$page")" "svlens $mode v0.5.1 -- " "svlens help $mode header"
    require_token "$page" "-h, --help" "svlens help $mode"
    if grep -q "Severity::\|—" <<<"$page"; then
        echo "FAIL: svlens help $mode shows an internal name or an em dash" >&2
        exit 1
    fi
done

# root-16: usage printed because of an error goes to stderr, never stdout.
TMP_HELP="$(mktemp -d)"
trap 'rm -rf "$TMP_HELP"' EXIT
for args in "bogus" "help bogus" ""; do
    set +e
    # shellcheck disable=SC2086
    "$SVLENS_BINARY" $args >"$TMP_HELP/out" 2>"$TMP_HELP/err"
    rc=$?
    set -e
    [ "$rc" -eq 255 ] || { echo "FAIL: 'svlens $args' exit $rc, want 255" >&2; exit 1; }
    [ ! -s "$TMP_HELP/out" ] || { echo "FAIL: 'svlens $args' wrote usage to stdout" >&2; exit 1; }
    require_token "$(cat "$TMP_HELP/err")" "svlens: error: " "'svlens $args' stderr"
    require_token "$(cat "$TMP_HELP/err")" "Usage:" "'svlens $args' stderr"
done
# L4: worded like any other value outside a fixed set (cli-help.md, Error messages).
for case in "bogus|unknown mode" "help bogus|unknown help topic"; do
    args="${case%%|*}"
    # shellcheck disable=SC2086
    first="$("$SVLENS_BINARY" $args 2>&1 >/dev/null | head -1 || true)"
    [ "$first" = "svlens: error: ${case#*|} 'bogus' (expected conn, cdc, metrics, or all)" ] ||
        { echo "FAIL: 'svlens $args' wording: $first" >&2; exit 1; }
done
# Each mode answers a bare invocation the same way: one error line naming its help.
for mode in conn cdc metrics all; do
    set +e
    "$SVLENS_BINARY" "$mode" >"$TMP_HELP/out" 2>"$TMP_HELP/err"
    rc=$?
    set -e
    [ "$rc" -eq 255 ] || { echo "FAIL: 'svlens $mode' exit $rc, want 255" >&2; exit 1; }
    [ ! -s "$TMP_HELP/out" ] || { echo "FAIL: 'svlens $mode' printed to stdout" >&2; exit 1; }
    [ "$(cat "$TMP_HELP/err")" = "svlens $mode: error: no input given (see 'svlens help $mode')" ] ||
        { echo "FAIL: 'svlens $mode' stderr: $(cat "$TMP_HELP/err")" >&2; exit 1; }
done

echo "PASS: help contract"
