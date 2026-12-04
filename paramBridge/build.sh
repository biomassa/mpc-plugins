#!/bin/sh
# Builds paramBridge (param_bridge.so), pbctl and the test v1test for the MPC (aarch64, glibc 2.34 symbol versions).
# MIT licence, see LICENSE in the repository root.
# Needs the MPC Plugin SDK: this folder must be in <sdk>/plugins/, and <sdk>/.sdk-tools must be set up.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
zig="$here/../../.sdk-tools/zigenv/bin/python3 -m ziglang"
out="$here/build"
mkdir -p "$out"
T="-target aarch64-linux-gnu.2.34"
# no debug symbols and no local paths in the binaries
S="-s -ffile-prefix-map=$here=paramBridge"
python3 "$here/tools/gen_table.py" > /dev/null
$zig cc $T $S -O2 -Wall -Wextra -Werror -std=gnu11 -fPIC -shared -fvisibility=hidden -o "$out/param_bridge.so" "$here/src/param_bridge.c" -lpthread -ldl -lm
$zig cc $T $S -O2 -Wall -Wextra -Werror -std=gnu11 -o "$out/pbctl" "$here/src/pbctl.c"
$zig c++ $T $S -O1 -Wall -Wextra -std=c++17 -o "$out/v1test" "$here/test/v1test.cpp" -ldl
echo "built: $out/param_bridge.so $out/pbctl $out/v1test"
