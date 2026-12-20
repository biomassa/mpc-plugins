#!/bin/sh
# Build and run the unit tests on this machine. Usage: sh tests/run.sh (from the project folder)
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/driftmod_tests"
c++ -std=c++17 -O2 -Wall -Wextra -I../../framework -Isrc -o "$OUT" tests/test_engine.cpp -lpthread
"$OUT"
# the MATRIX maths against the MPC's own matrix, measured (tests/mpc_matrix/*.csv)
c++ -std=c++17 -O2 -Wall -Wextra -Isrc -o "${OUT}_matrix" tests/test_matrix.cpp
"${OUT}_matrix"
c++ -std=c++17 -O1 -w -I../../framework -Isrc -o "${OUT}_plugin" tests/test_plugin.cpp -lpthread
"${OUT}_plugin"

# the built skin against the plugin (common/skin_check.py: film-strip frames, parameter limit, panels)
python3 ../common/skin_check.py .
python3 tests/check_panel_cover.py
