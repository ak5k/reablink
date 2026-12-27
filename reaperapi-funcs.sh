#!/usr/bin/env bash
# Lists the REAPER API functions that the sources use, as entries for src/main.cpp.
# Usage: reaperapi-funcs.sh <path to reaper_plugin_functions.h> <source directory>
set -euo pipefail

header="$1"
sources="$2"

used="$(mktemp)"
trap 'rm -f "$used"' EXIT

find "$sources" -name '*.cpp' ! -name '*_test.cpp' ! -name main.cpp ! -path '*/testing/*' \
    -exec grep -ohE '\b[A-Za-z_][A-Za-z0-9_]*\(' {} + | tr -d '(' | LC_ALL=C sort -u >"$used"

grep -oE 'REAPERAPI_WANT_[A-Za-z0-9_]+' "$header" | sed 's/^REAPERAPI_WANT_//' | LC_ALL=C sort -u |
    LC_ALL=C comm -12 - "$used" | sed 's/.*/        REQUIRED_API(&),/'
