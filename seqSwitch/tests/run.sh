#!/bin/sh
# Build and run the unit tests on this machine. Usage: sh tests/run.sh (from the project folder)
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/seqswitch_tests"
c++ -std=c++17 -O2 -Wall -Wextra -I../../framework -Isrc -o "$OUT" tests/test_seqswitch.cpp -lpthread
"$OUT"

# the built skin against the plugin (common/skin_check.py: film-strip frames, parameter limit, panels)
python3 ../common/skin_check.py .
