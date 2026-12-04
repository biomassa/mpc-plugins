#!/bin/sh
# Removes paramBridge from the MPC over SSH.
# MIT licence, see LICENSE in the repository root.
#
# usage: ./uninstall.sh [--yes] [address]
#   address  the MPC's network name or IP address (default: mpc-one.local)
#   --yes    restart the MPC app without a question
#
# It deletes the folder /data/mpc-addins/paramBridge (also the backup of the previous version).
# If the start setting /run/systemd/system/acvs.service.d/90-mpc-addins.conf loads paramBridge, it removes
# paramBridge from that setting. Other add-ins in the setting stay.
set -eu

dir=/data/mpc-addins/paramBridge
dropin=/run/systemd/system/acvs.service.d/90-mpc-addins.conf
host=mpc-one.local
yes=0

for a in "$@"; do
    case "$a" in
        --yes) yes=1 ;;
        -h|--help) sed -n '2p;4,11p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "Unknown option: $a" >&2; exit 2 ;;
        *) host=$a ;;
    esac
done

run() { ssh -o ConnectTimeout=10 "root@$host" "$@"; }

echo "Connecting to $host ..."
run true || { echo "Cannot connect to root@$host. Is developer mode on, and is the address correct?" >&2; exit 1; }

run sh -s <<EOF
set -e
if [ -d $dir ]; then
    rm -rf $dir
    echo "Deleted $dir."
else
    echo "$dir does not exist."
fi
f=$dropin
if [ -f "\$f" ] && grep -q '/paramBridge/' "\$f"; then
    line=\$(grep '^Environment=LD_PRELOAD=' "\$f" | head -n 1)
    list=\$(echo "\${line#Environment=LD_PRELOAD=}" | tr -d '"')
    case "\$list" in *:*) sep=: ;; *) sep=' ' ;; esac
    rest=\$(echo "\$list" | tr ': ' '\n\n' | grep -v '/paramBridge/' | grep -v '^\$' | tr '\n' "\$sep")
    rest=\${rest%"\$sep"}
    if [ -z "\$rest" ]; then
        rm -f "\$f"
        echo "Deleted the start setting \$f (it loaded only paramBridge)."
    else
        grep -v '^Environment=LD_PRELOAD=' "\$f" > "\$f.new"
        echo "Environment=LD_PRELOAD=\$rest" >> "\$f.new"
        mv -f "\$f.new" "\$f"
        echo "Removed paramBridge from the start setting \$f. The other add-ins stay."
    fi
    systemctl daemon-reload
fi
EOF

if [ "$yes" = 1 ]; then
    answer=y
else
    printf 'Restart the MPC app now? Unsaved work is lost. [y/N] '
    read -r answer || answer=n
fi
case "$answer" in
    y|Y|yes|YES)
        run "systemctl restart acvs"
        echo "The MPC app restarts. paramBridge is removed." ;;
    *)
        echo "paramBridge stays loaded until the MPC app restarts."
        echo "To restart it later: ssh root@$host systemctl restart acvs" ;;
esac
