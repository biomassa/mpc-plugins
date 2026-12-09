#!/bin/sh
# Build and run the tests of the shared code. Usage: sh common/tests/run.sh (from sdk/plugins)
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}/common_tests"
c++ -std=c++17 -O2 -Wall -Wextra -I../../framework -o "$OUT.scale_files" tests/test_scale_files.cpp -lpthread
"$OUT.scale_files"
