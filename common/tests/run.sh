#!/bin/sh
# Build and run the tests of the shared code. Usage: sh common/tests/run.sh (from sdk/plugins)
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/common_tests"
c++ -std=c++17 -O2 -Wall -Wextra -I../../framework -o "$OUT.scale_files" tests/test_scale_files.cpp -lpthread
"$OUT.scale_files"
c++ -std=c++17 -O2 -Wall -Wextra -o "$OUT.search_kbd" tests/test_search_kbd.cpp
"$OUT.search_kbd"
c++ -std=c++17 -O2 -Wall -Wextra -o "$OUT.seq_bus" tests/test_seq_bus.cpp
"$OUT.seq_bus"
c++ -std=c++17 -O2 -Wall -Wextra -o "$OUT.instance_slot" tests/test_instance_slot.cpp
"$OUT.instance_slot"
c++ -std=c++17 -O2 -Wall -Wextra -o "$OUT.track_keys" tests/test_track_keys.cpp
"$OUT.track_keys"
c++ -std=c++17 -O2 -Wall -Wextra -o "$OUT.rel_knob" tests/test_rel_knob.cpp
"$OUT.rel_knob"
