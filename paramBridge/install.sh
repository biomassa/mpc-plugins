#!/bin/sh
# Installs paramBridge on the MPC over SSH, or puts the previous version back.
# MIT licence, see LICENSE in the repository root.
#
# usage: ./install.sh [--yes] [--rollback] [address]
#   address     the MPC's network name or IP address (default: mpc-one.local)
#   --yes       restart the MPC app without a question
#   --rollback  put back the previous version (param_bridge.so.old and pbctl.old on the MPC)
#
# The MPC needs developer mode (it starts the SSH server). The script logs in as root.
# It reads param_bridge.so and pbctl from build/ next to this script, or from the folder of this script.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
dir=/data/mpc-addins/paramBridge
host=mpc-one.local
yes=0
rollback=0

for a in "$@"; do
    case "$a" in
        --yes) yes=1 ;;
        --rollback) rollback=1 ;;
        -h|--help) sed -n '2p;4,11p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "Unknown option: $a" >&2; exit 2 ;;
        *) host=$a ;;
    esac
done

run() { ssh -o ConnectTimeout=10 "root@$host" "$@"; }

md5_local() {
    if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -d' ' -f1; else md5 -q "$1"; fi
}

ask_restart() {
    if [ "$yes" = 1 ]; then
        answer=y
    else
        printf 'Restart the MPC app now? Unsaved work is lost. [y/N] '
        read -r answer || answer=n
    fi
    case "$answer" in
        y|Y|yes|YES)
            run "systemctl restart acvs"
            echo "The MPC app restarts." ;;
        *)
            echo "The change becomes active when the MPC app restarts."
            echo "To restart it later: ssh root@$host systemctl restart acvs" ;;
    esac
}

echo "Connecting to $host ..."
run true || { echo "Cannot connect to root@$host. Is developer mode on, and is the address correct?" >&2; exit 1; }

if [ "$rollback" = 1 ]; then
    run "test -f $dir/param_bridge.so.old && test -f $dir/pbctl.old" || {
        echo "No previous version on the MPC ($dir/param_bridge.so.old, $dir/pbctl.old)." >&2
        exit 1
    }
    run "mv -f $dir/param_bridge.so.old $dir/param_bridge.so && mv -f $dir/pbctl.old $dir/pbctl"
    echo "The previous version of paramBridge is back."
    ask_restart
    exit 0
fi

src=
for d in "$here/build" "$here"; do
    if [ -f "$d/param_bridge.so" ] && [ -f "$d/pbctl" ]; then src=$d; break; fi
done
[ -n "$src" ] || { echo "param_bridge.so and pbctl not found in $here/build or $here. Run ./build.sh first." >&2; exit 1; }

run "mkdir -p $dir"

# Copy both files as .new and check them first. The installed version stays until both copies are correct.
for f in param_bridge.so pbctl; do
    run "cat > $dir/$f.new" < "$src/$f"
    want=$(md5_local "$src/$f")
    got=$(run "md5sum $dir/$f.new" | cut -d' ' -f1)
    if [ "$want" != "$got" ]; then
        run "rm -f $dir/param_bridge.so.new $dir/pbctl.new"
        echo "The copy of $f is not correct (md5 $got, expected $want). The installed version did not change." >&2
        exit 1
    fi
done

if run "test -f $dir/param_bridge.so"; then
    run "mv -f $dir/param_bridge.so $dir/param_bridge.so.old; if [ -f $dir/pbctl ]; then mv -f $dir/pbctl $dir/pbctl.old; fi"
    echo "The installed version is kept as param_bridge.so.old and pbctl.old (./install.sh --rollback puts it back)."
fi
run "chmod 755 $dir/param_bridge.so.new $dir/pbctl.new && mv -f $dir/param_bridge.so.new $dir/param_bridge.so && mv -f $dir/pbctl.new $dir/pbctl"
echo "paramBridge is installed in $dir."

if run "test -f $dir/disabled"; then
    echo "Note: the file $dir/disabled exists. paramBridge stays off until you delete it."
fi

ask_restart
