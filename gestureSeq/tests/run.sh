#!/bin/sh
# Build and run the unit tests on this machine. Usage: sh tests/run.sh (from the project folder)
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/gestureseq_tests"
c++ -std=c++17 -O2 -Wall -Wextra -I../../framework -o "$OUT" tests/test_plugin.cpp -lpthread
MPC_PLUGIN_FOLDER="$(pwd)" SCALES_DIR="$(pwd)/tests/Scales" "$OUT"
# the recorder engine
c++ -std=c++17 -O2 -Wall -Wextra -I../../framework -o "$OUT.engine" tests/test_engine.cpp -lpthread
MPC_PLUGIN_FOLDER="$(pwd)" "$OUT.engine"
# the SEQ page
c++ -std=c++17 -O2 -Wall -Wextra -I../../framework -o "$OUT.seqpage" tests/test_seqpage.cpp -lpthread
MPC_PLUGIN_FOLDER="$(pwd)" "$OUT.seqpage"
# the light patterns against linnkit's reference grids (skipped when the LinnStrument project is not there)
L="$HOME/Dropbox/musicstuff/Max 9/linnstrument"
c++ -std=c++17 -O2 -Wall -Wextra -o "$OUT.lights" tests/test_lights.cpp
FIXTURES="$L/tests/fixtures" SCL="$L/SCL" "$OUT.lights"

# the built skin against the plugin (common/skin_check.py: film-strip frames, parameter limit, panels)
python3 ../common/skin_check.py .
