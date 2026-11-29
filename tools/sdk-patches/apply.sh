#!/bin/sh
# Applies the local SDK patches that the plugins in this repo need (made against mpc-plugin-builder-sdk a5949cf).
# Usage: sh tools/sdk-patches/apply.sh [path to the SDK clone, default: two folders up from this repo]
# A patch that is already in the SDK is skipped. Run it again after an SDK update.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SDK="${1:-$HERE/../../..}"
SDK="$(cd "$SDK" && pwd)"
[ -f "$SDK/tools/build.py" ] || { echo "no SDK at $SDK (tools/build.py missing)"; exit 1; }
for p in "$HERE"/*.patch; do
    n=$(basename "$p")
    if git -C "$SDK" apply --check -R "$p" 2>/dev/null; then echo "already applied: $n"
    elif git -C "$SDK" apply --check "$p" 2>/dev/null; then git -C "$SDK" apply "$p"; echo "applied: $n"
    else echo "does not apply (the SDK changed): $n - apply it by hand"; exit 1
    fi
done
