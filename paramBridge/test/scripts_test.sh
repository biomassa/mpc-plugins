#!/bin/sh
# Tests install.sh and uninstall.sh without an MPC. A fake "ssh" runs the remote commands on this computer,
# in a temporary folder that stands in for /data/mpc-addins and /run/systemd. A fake systemctl logs its calls.
# MIT licence, see LICENSE in the repository root.
# usage: test/scripts_test.sh
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
fails=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }

mkdir -p "$t/bin" "$t/pkg/build" "$t/root"
cp "$here/install.sh" "$here/uninstall.sh" "$t/pkg/"

# fake remote tools
cat > "$t/bin/systemctl" <<EOF
#!/bin/sh
echo "\$*" >> "$t/systemctl.log"
EOF
cat > "$t/bin/md5sum" <<'EOF'
#!/bin/sh
if command -v md5 >/dev/null 2>&1; then echo "$(md5 -q "$1")  $1"; else exec /usr/bin/md5sum "$@"; fi
EOF
# fake ssh: skips the options and the host, maps the MPC paths into $t/root, runs the command here
cat > "$t/bin/ssh" <<EOF
#!/bin/sh
while [ \$# -gt 0 ]; do case "\$1" in -o) shift 2 ;; root@*) shift; break ;; *) shift ;; esac; done
map() { sed -e "s#/data/mpc-addins#$t/root/data/mpc-addins#g" -e "s#/run/systemd#$t/root/run/systemd#g"; }
cmd=\$(printf '%s' "\$*" | map)
if [ "\$cmd" = "sh -s" ]; then map | sh -s; exit \$?; fi
case "\$cmd" in
    "cat > "*) if [ -n "\${FAKE_CORRUPT:-}" ]; then cat > /dev/null; echo bad > "\${cmd#cat > }"; exit 0; fi ;;
esac
exec sh -c "\$cmd"
EOF
chmod +x "$t/bin/"*
export PATH="$t/bin:$PATH"

D="$t/root/data/mpc-addins/paramBridge"
R="$t/root/run/systemd/system/acvs.service.d/90-mpc-addins.conf"

# 1. fresh install, answer No
echo v1 > "$t/pkg/build/param_bridge.so"; echo c1 > "$t/pkg/build/pbctl"
out=$(echo n | "$t/pkg/install.sh" testmpc 2>&1); rc=$?
check "fresh install exits 0" '[ $rc = 0 ]'
check "fresh install copies the library" '[ "$(cat "$D/param_bridge.so")" = v1 ]'
check "fresh install copies pbctl" '[ "$(cat "$D/pbctl")" = c1 ] && [ -x "$D/pbctl" ]'
check "fresh install keeps no backup" '[ ! -e "$D/param_bridge.so.old" ]'
check "answer No: no restart" '[ ! -e "$t/systemctl.log" ]'

# 2. update with --yes: backup + restart
echo v2 > "$t/pkg/build/param_bridge.so"; echo c2 > "$t/pkg/build/pbctl"
out=$("$t/pkg/install.sh" --yes testmpc 2>&1); rc=$?
check "update exits 0" '[ $rc = 0 ]'
check "update installs the new files" '[ "$(cat "$D/param_bridge.so")" = v2 ] && [ "$(cat "$D/pbctl")" = c2 ]'
check "update keeps the old files" '[ "$(cat "$D/param_bridge.so.old")" = v1 ] && [ "$(cat "$D/pbctl.old")" = c1 ]'
check "--yes restarts the app" 'grep -qx "restart acvs" "$t/systemctl.log"'

# 3. the disabled file gives a note
touch "$D/disabled"
out=$(echo n | "$t/pkg/install.sh" testmpc 2>&1)
check "install tells about the disabled file" 'echo "$out" | grep -q "disabled exists"'
rm -f "$D/disabled"

# 4. rollback (after 3, .old holds v2)
out=$(echo n | "$t/pkg/install.sh" --rollback testmpc 2>&1); rc=$?
check "rollback exits 0" '[ $rc = 0 ]'
check "rollback puts the previous version back" '[ "$(cat "$D/param_bridge.so")" = v2 ] && [ ! -e "$D/param_bridge.so.old" ]'
out=$(echo n | "$t/pkg/install.sh" --rollback testmpc 2>&1); rc=$?
check "rollback without a backup fails" '[ $rc != 0 ] && echo "$out" | grep -q "No previous version"'

# 5. a bad copy is found and nothing is installed
before=$(cat "$D/param_bridge.so")
out=$(echo n | FAKE_CORRUPT=1 "$t/pkg/install.sh" testmpc 2>&1); rc=$?
check "bad copy fails" '[ $rc != 0 ] && echo "$out" | grep -q "is not correct"'
check "bad copy leaves no .new file" '[ ! -e "$D/param_bridge.so.new" ]'
check "bad copy keeps the installed version" '[ "$(cat "$D/param_bridge.so" 2>/dev/null)" = "$before" ]'

# 6. no build output
mkdir -p "$t/empty"; cp "$here/install.sh" "$t/empty/"
out=$("$t/empty/install.sh" testmpc 2>&1); rc=$?
check "missing files fail" '[ $rc != 0 ] && echo "$out" | grep -q "Run ./build.sh first"'

# 7. uninstall, drop-in with paramBridge only
mkdir -p "$(dirname "$R")"; rm -f "$t/systemctl.log"
printf '[Service]\nEnvironment=LD_PRELOAD=/data/mpc-addins/paramBridge/param_bridge.so\n' > "$R"
out=$(echo n | "$t/pkg/uninstall.sh" testmpc 2>&1); rc=$?
check "uninstall exits 0" '[ $rc = 0 ]'
check "uninstall deletes the folder" '[ ! -e "$D" ]'
check "uninstall deletes a paramBridge-only drop-in" '[ ! -e "$R" ]'
check "uninstall reloads systemd, no restart on No" 'grep -qx daemon-reload "$t/systemctl.log" && ! grep -q restart "$t/systemctl.log"'

# 8. drop-in with other add-ins (space list, colon list)
printf '[Service]\nEnvironment=LD_PRELOAD=/data/mpc-addins/other/a.so /data/mpc-addins/paramBridge/param_bridge.so\n' > "$R"
out=$("$t/pkg/uninstall.sh" --yes testmpc 2>&1)
check "space list keeps the other add-in" '[ "$(cat "$R")" = "$(printf "[Service]\nEnvironment=LD_PRELOAD=/data/mpc-addins/other/a.so")" ]'
check "uninstall --yes restarts the app" 'grep -qx "restart acvs" "$t/systemctl.log"'
printf '[Service]\nEnvironment=LD_PRELOAD=/data/mpc-addins/a/a.so:/data/mpc-addins/paramBridge/param_bridge.so:/data/mpc-addins/b/b.so\n' > "$R"
out=$(echo n | "$t/pkg/uninstall.sh" testmpc 2>&1)
check "colon list keeps the others" 'grep -qx "Environment=LD_PRELOAD=/data/mpc-addins/a/a.so:/data/mpc-addins/b/b.so" "$R"'

# 9. a drop-in without paramBridge is not touched
printf '[Service]\nEnvironment=LD_PRELOAD=/data/mpc-addins/other/a.so\n' > "$R"
cp "$R" "$t/r.before"
out=$(echo n | "$t/pkg/uninstall.sh" testmpc 2>&1)
check "other drop-in unchanged" 'cmp -s "$R" "$t/r.before"'
check "missing folder is reported" 'echo "$out" | grep -q "does not exist"'

echo
if [ $fails = 0 ]; then echo "PASSED"; else echo "FAILED ($fails)"; exit 1; fi
