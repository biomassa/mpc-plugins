# paramBridge

paramBridge lets you set and read MPC parameters directly, without MIDI Learn. It works on drum, keygroup and plugin tracks, including VST plugins and the MPC's own plugins.

paramBridge is an add-in for the MPC app. The plugins driftMod, gestureSeq, gestureTwister, percSeq, scalaCV, scalaMPE, scalaSeq and tempoDrift use it. You can also use it from a computer over SSH with the command-line tool `pbctl`.

Save your project before you install, update or remove paramBridge: the MPC app restarts.

## Requirements

- Akai MPC One G2 (Gen 2, aarch64). Other Gen 2 models (MPC Live III, MPC XL, MPC Key 37 G2) are not tested.
- MPC OS 3.11.0.12. On any other build, paramBridge does not start (it compares the app's build ID). paramBridge 0.5.0 and older work only on MPC OS 3.10.1.12.
- Developer mode on the MPC (it starts the SSH server). A computer with `ssh` (macOS, Linux, or Windows with WSL).

## Files

| File | What it is |
|---|---|
| `param_bridge.so` | The library. The plugins load it into the MPC app. |
| `pbctl` | The command-line tool. You run it on the MPC over SSH. |
| `install.sh`, `uninstall.sh` | Install, update, roll back and remove paramBridge from a computer. |
| `data/registry_runtime_3.10.1.12.tsv` | The parameter ids, names and ranges, read from the running MPC app. `tools/gen_table.py` makes `src/param_table.h` from it. |
| `data/param_ids_3.10.1.12.tsv` | The first parameter table (ids, names and ranges, read from the MPC app file). |
| `data/listed_ids_3.10.1.12.txt` | The 259 ids that `param_table_count` and `param_table_entry` list (the file has 260 entries: id 1175 is in it two times). |
| `data/kg_ids_3.10.1.12.txt` | The per-keygroup parameter ids that WATCH reads on keygroup tracks. |
| `data/registry_runtime_3.11.0.12.tsv` | The parameter ids, names and ranges, read from the running MPC app 3.11.0.12 (1164 parameters, the same as in 3.10.1.12). |
| `data/safe_pad.txt`, `data/safe_keygroup.txt`, `data/safe_prog_drum.txt`, `data/safe_prog_keygroup.txt` | The safe lists: the ids that paramBridge reads and writes on a drum pad, a keygroup, the program of a drum track and the program of a keygroup track. `tools/gen_table.py` puts them into `src/param_table.h`. |
| `data/kg_hidden.txt` | Keygroup tracks, program target: the registry ids that do nothing on a keygroup program, and the ids that paramBridge uses in their place. |
| `data/mpc_menus_3.11.0.12.txt` | The MPC's Q-Link "+" menus, read on the screen of MPC OS 3.11.0.12. |

## Install

1. Download `paramBridge-<version>.zip` from the [releases page](https://github.com/biomassa/mpc-plugins/releases) and unzip it. Or build the files (see [Build](#build)).
2. On the MPC, turn on developer mode: Preferences → Info, tap the version value 3 times, the serial number value 2 times, the firmware version 1 time. This starts the SSH server of the MPC.
3. Save your project on the MPC.
4. On your computer, in the paramBridge folder, run `./install.sh`. If the MPC has a different network name, add its name or IP address: `./install.sh 192.168.1.50`.
5. The script asks if it can restart the MPC app. Unsaved work is lost. To restart without the question, use `./install.sh --yes`.
6. Check: `ssh root@mpc-one.local /data/mpc-addins/paramBridge/pbctl hello`

The script copies `param_bridge.so` and `pbctl` to `/data/mpc-addins/paramBridge` on the MPC. It checks each copy before it replaces the installed version. The plugins load paramBridge from this folder when they start. You do not need other settings.

To go back to the previously installed version: `./install.sh --rollback`. The script keeps one previous version.

### Use pbctl without a plugin

paramBridge runs only when the MPC app has loaded it. A plugin that uses paramBridge loads it. If no such plugin is in the project, you can load paramBridge when the MPC app starts:

1. Add the loader setting (it is in `/run`, so a reboot removes it):
   `ssh root@mpc-one.local 'mkdir -p /run/systemd/system/acvs.service.d && printf "[Service]\nEnvironment=LD_PRELOAD=/data/mpc-addins/paramBridge/param_bridge.so\n" > /run/systemd/system/acvs.service.d/90-mpc-addins.conf && systemctl daemon-reload'`
2. Restart the MPC app: `ssh root@mpc-one.local systemctl restart acvs`. Unsaved work is lost.

## Turn it off or remove it

- **Turn it off:** create the file `/data/mpc-addins/paramBridge/disabled`, then restart the MPC app. paramBridge then does nothing. Delete the file to turn it on again.
- **Turn it off for one start:** start the MPC app with the environment variable `PARAMBRIDGE_DISABLE=1`.
- **Remove it:** run `./uninstall.sh` (or `./uninstall.sh <address>`). It deletes `/data/mpc-addins/paramBridge` and removes paramBridge from the loader setting in `/run`. Other add-ins in the loader setting stay. Then it asks if it can restart the MPC app.

If you delete only the loader setting, a plugin can still load paramBridge. To stop it, use the `disabled` file or `./uninstall.sh`.

The plugins continue to work without paramBridge. Only the functions that set MPC parameters stop.

## Commands

Run `pbctl` on the MPC: `/data/mpc-addins/paramBridge/pbctl <command> ...`. You can also send the same lines to the socket `/run/paramBridge.sock`.

| Command | What it does |
|---|---|
| `hello` | Shows the version and the number of tracks in the app's track list (normal and master tracks). |
| `tracks` | Lists the normal tracks: number, type, plugin name, track name. Master tracks (submixes, returns, outputs) are not listed. |
| `inserts` | Lists the loaded insert effects of the tracks, returns, submixes and outputs. |
| `params [word]` | Lists the MPC parameter ids. A word filters by name. |
| `params <track> plug [word]` | Lists the parameters of the plugin on a track. |
| `params <track> ins1 [word]` | Lists the parameters of an insert effect (`ins1` to `ins4`). |
| `get <track> <target> <param>` | Reads a value. |
| `set <track> <target> <param> <value>` | Sets a value. |
| `ramp <track> <target> <param> <value> <ms> [lin\|exp\|log]` | Moves a value to a new value over a time. |
| `stop [<track> <target> <param>]` | Stops one ramp, or all ramps. |
| `tempo [<bpm> [direct]]` | Shows the running tempo, or sets it (20 to 999 BPM). Without `direct`, the change has an undo step, as the tempo Q-Link. With `direct`, it sets the tempo of the current sequence without an undo step. |
| `seq` | Shows the current sequence and its tempo, for example `OK seq=3 tempo=114.133`. |
| `watch [seconds]` | Waits until a parameter on a normal track or of an insert effect changes (default 10 s, at most 120 s). Then it shows the track, the target, the id and the new value. Use it to find the id of a parameter: start `watch`, then move the parameter on the MPC. |
| `latency <track> <target> <param> <value> [repeats]` | A measurement command. It sets the value and reads it every 0.1 ms until the new value shows (at most 1 s). It shows the time in microseconds. With repeats (1 to 50), it goes between the old and the new value and shows the minimum, median and maximum. At the end, it sets the old value again. |

While `watch` or `latency` runs, paramBridge does not answer other commands. It continues to send the queued changes of the plugins and to move the ramps.

### Safe lists (drum and keygroup tracks)

On drum and keygroup tracks, paramBridge reads and writes only the ids of its safe lists (`data/safe_*.txt`): the ids that the MPC's own Q-Link menus offer for the track type, and ids that a write test showed safe. Other ids give `ERR not a safe parameter for this track type`. The MPC does not check the id against the program type: one read of id 1008 ("DrumFX 9") on a drum pad crashed the MPC app (measured). Plugin parameters and the other track types have no such list.

On a keygroup track, 34 program-level ids (for example Filter Cutoff) store a value but do nothing. For these, paramBridge reads and writes the id that the MPC's own screen, Q-Links and automation use. One value applies to all keygroups of the program.

### Words

- **track**: the track number, from 1, as on the screen. Normal tracks come first. Submixes, returns and outputs come after them: use `inserts` to find the number.
- **target**:
  - `A01` to `H16`: a pad (bank and pad number).
  - `prog`: the program level.
  - `plug`: the plugin on a plugin track.
  - `ins1` to `ins4`: an insert effect of the track.
  - A number from 0 to 257.
- **param**:
  - On pads and `prog`: an id number, or a name from the id table, for example `Tuning` or `"Filter Cutoff"`.
  - On `plug`: the plugin's parameter index, or its name.
  - Upper and lower case do not matter.
  - If a name has spaces, put it in quotes.
- **value**:
  - A number from 0 to 1.
  - Or a screen number with `d`, for example `24d` for Tuning +24. `d` works only for ids that have a range in the table.
- **ms**: a duration in milliseconds, for example `2000` or `2000ms`.
- **curve**:
  - `lin`: steady (the default).
  - `exp`: starts slowly.
  - `log`: starts quickly.

### Replies

- `OK ...` with `key=value` words, for example `OK value=0.250000 display=32`.
- `ERR <reason>`, for example `ERR unknown parameter`.
- Lists end with `END count=N`.

### Examples

```
pbctl tracks
pbctl get 1 A01 Tuning
pbctl set 1 A01 Tuning 24d
pbctl set 1 A01 "Filter Cutoff" 0.25
pbctl ramp 1 A01 "Filter Cutoff" 1 4000 exp
pbctl params 2 plug "Max Steps"
pbctl set 2 plug "Max Steps" 0.238095
pbctl stop
pbctl watch 30
pbctl latency 1 A01 Tuning 0.6 20
pbctl tempo
pbctl tempo 100.37
pbctl tempo 100.37 direct
```

## How ramps work

- A ramp sends a new value every 10 ms.
- At most 16 ramps can run at the same time.
- A new `set` or `ramp` on the same target replaces the running ramp. The new one starts from the current value.
- All ramps stop when you load a project or the track list changes.
- A ramp also stops when its track gets a different program or plugin.

## Logs

paramBridge writes its messages to the log of the MPC app. Each line starts with `[paramBridge]`:
`ssh root@mpc-one.local journalctl -u acvs | grep paramBridge`

## For plugin developers

A plugin loads paramBridge with `pb_load()` from [`src/param_bridge_api.h`](src/param_bridge_api.h). Copy the header into your plugin.

- `pb_load()` opens `/data/mpc-addins/paramBridge/param_bridge.so` and returns the API, or NULL. If it returns NULL (paramBridge is not installed, is turned off, or the MPC build is not supported), your plugin must work without it.
- The library stays loaded until the MPC app stops.
- Never call an API function from the audio thread.
- `pb_load()` asks for the newest API version of the header first, then for each older version down to 3. Check `version` before you call a newer function.
- `pb_version()` gives the version text of the loaded library (paramBridge 0.8.0 and later), or NULL.
- `set()` and `tempo_set()` do not block: they put the change in a queue. Call them from a worker thread of your plugin.
- The other functions can block for up to about 1 s: at the first call and after a project change (paramBridge searches for the track list).
- If paramBridge finds no track list (for example while the MPC app starts), it does not search again for 5 s. In this time the functions return at once with no tracks.
- Addressing: track = the normal track number, from 1. inst = pad 0 to 127, 256 = the plugin, 257 = the program. id = the MPC parameter id; plugin parameters use 4096 + index. Values are from 0 to 1.
- API versions:
  - Version 2: `set`, `get`, the track functions, the plugin parameter names, the parameter table, `display`, and move-to-assign (`watch_begin`, `watch_poll`, `watch_end`).
  - Version 3 (paramBridge 0.3.4): `param_name()` gives the name and display range of any MPC parameter id. Check `version >= 3` before you call it.
  - Version 4 (paramBridge 0.4.1): `plug_param_automatable()`, `tempo_get()` and `tempo_set()`. Check `version >= 4` before you call them.
  - Version 5 (paramBridge 0.5.0): `seq_current()` and `seq_tempo()`.
  - Version 6 (paramBridge 0.7.0): `param_flags()` (`PB_PF_LISTED`, `PB_PF_INSTRUMENT`, `PB_PF_LAYER`).
  - Version 7 (paramBridge 0.8.0): `seq_tempo_set()`.
  - Version 8 (paramBridge 0.8.0): `track_name()`.
  - Version 9 (paramBridge 0.8.0): the safe-list bits of `param_flags()` (`PB_PF_PAD_OK`, `PB_PF_KEYGROUP_OK`, `PB_PF_PROG_DRUM_OK`, `PB_PF_PROG_KEYGROUP_OK`). On drum and keygroup tracks, `get()` gives -1 and `set()` changes nothing for an id without the bit.
  - Version 10 (paramBridge 0.9.0): insert effects (`insert_info()`, `insert_param_name()`, `insert_param_automatable()`) and the tracks after the normal ones (`track_count_all()`, `track_any()`).
  - paramBridge 0.3.4 and later accept clients of version 2 and 3.
  - paramBridge 0.4.1 and later accept clients of version 2, 3 and 4. A client of version 4 gets no API from an older paramBridge, unless it uses `pb_load()`: it then gets API 3.
  - paramBridge 0.5.0 and later accept clients of version 2 to 5.
  - paramBridge 0.7.0 accepts clients of version 2 to 6. paramBridge 0.8.0 accepts clients of version 2 to 9. paramBridge 0.9.0 accepts clients of version 2 to 10.
- One LEARN at a time: while one thread uses `watch_begin` / `watch_poll`, the calls of another thread give -1. Try again later. A snapshot that its thread does not poll for 2 s is free again.
- An API call that comes back into paramBridge on a thread that already works in paramBridge fails at once.

## How it works (short)

paramBridge finds the MPC app's list of tracks in memory. For each track it takes the program object. Every program has the MPC's own automation interface: one function sets (pad or program, parameter id, value 0 to 1) and one function reads. paramBridge calls these functions, the same ones that MIDI Learn and automation use.

Plugin parameters use the target number 256 and the id 4096 + the plugin's parameter index. For VST plugins, paramBridge also asks the plugin for parameter names and display text.

The start of `src/param_bridge.c` has the details and the offsets.

## Build

Put this folder in `plugins/` of a clone of the [MPC Plugin SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk), then run `./build.sh`. It uses the SDK's Zig toolchain and makes `build/param_bridge.so`, `build/pbctl` and `build/v1test`.

## Test

- `test/scripts_test.sh` tests `install.sh` and `uninstall.sh` on your computer. It does not need an MPC.
- The library reads these environment variables for the tests: `PARAMBRIDGE_EXE` (arm in this program in place of `/usr/bin/MPC`; the build ID check is then skipped), `PARAMBRIDGE_SOCK` (another socket path, only with `PARAMBRIDGE_EXE`), `PARAMBRIDGE_TEMPO_FN` and `PARAMBRIDGE_PROPSET_FN` (the address of a test tempo setter and a test property setter; the code check of the MPC's function is then skipped). They are in the release build. Only root can set them for the MPC app. Do not set them on the MPC.
- `test/v1test.cpp` tests the library on the MPC, outside the MPC app. The usage is at the start of the file. Give the installed library (`/data/mpc-addins/paramBridge/param_bridge.so`) as the library argument: percSeq loads paramBridge from that path, and a library at another path is a second copy.

## Licence

MIT, see [LICENSE](../LICENSE). The VST interface description is the SDK's clean-room header (`framework/mpc_vst2_abi.h`, MIT).
