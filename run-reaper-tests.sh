#!/usr/bin/env bash
# Runs src/reablink_test.lua in a throwaway REAPER.
# Example: ./run-reaper-tests.sh build/windows/Debug/reaper_reablink-x64.dll --filter '<Lua pattern>'
# The other options are in common/reaper-tests/run-reaper-tests.sh.
set -euo pipefail

folder="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "$folder/common/reaper-tests/run-reaper-tests.sh" --script "$folder/src/reablink_test.lua" "$@"
