#!/bin/sh
# Build and run the tests on this machine. Usage: sh tests/run.sh (from the project folder)
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}"
# Bungee (Stretch mode): C++20, its include folders and defines (as plugin.json "build"), and the objects that
# tools/build.py compiled for the native build (run the build first)
B=third_party/bungee
BDEF='-DBUNGEE_VISIBILITY= -DBUNGEE_SELF_TEST=0 -Deigen_assert=BUNGEE_ASSERT1 -DEIGEN_DONT_PARALLELIZE=1 -DEIGEN_MPL2_ONLY'
OBJS=$(cat build/obj/native/objects.txt)
rm -f "$OUT/driftloop_plugin_tests"   # a compile error must not run an old binary   # written by tools/build.py (the folder may hold old objects)
c++ -std=c++20 -O2 -Wall -Wextra -I../../framework -I$B -I$B/submodules/eigen -I$B/submodules/pffft -isystem third_party/mutable-instruments $BDEF -o "$OUT/driftloop_plugin_tests" tests/test_plugin.cpp $OBJS -lpthread 2>&1 | grep -v "was built for newer" || true
MPC_SCALES_DIR="$(pwd)/tests/Scales" MPC_PLUGIN_FOLDER="$(pwd)" "$OUT/driftloop_plugin_tests"
# list scrolling needs more files than rows: a folder with 15 copies of a test sample
L="$OUT/driftloop_list_test"
rm -rf "$L" && mkdir -p "$L/Content/Samples"
cp plugin.json "$L/"
for i in 01 02 03 04 05 06 07 08 09 10 11 12 13 14 15; do cp Content/Samples/test3-clicks.wav "$L/Content/Samples/s$i.wav"; done
DL_LIST_TEST=1 MPC_SCALES_DIR="$(pwd)/tests/Scales" MPC_PLUGIN_FOLDER="$L" "$OUT/driftloop_plugin_tests"

# the built skin against the plugin (common/skin_check.py: film-strip frames, parameter limit, panels); a DEST line
# (Pick Slot) and the sample list open the list panel (List Open)
python3 ../common/skin_check.py . --opens "Pick Slot:List Open" --opens "List Open:List Open"
