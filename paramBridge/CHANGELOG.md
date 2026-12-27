# Changelog

All notable changes to paramBridge are in this file. The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.9.0] - 2026-12-26

### Added

- Insert effects of tracks, returns, submixes and outputs. API version 10: `insert_info`, `insert_param_name`,
  `insert_param_automatable`, `track_count_all`, `track_any`. An insert target holds the insert and the name of the
  effect: paramBridge reads and writes only while this effect is in this insert.
- `inserts` shows all loaded insert effects. `params`, `get`, `set` and `ramp` accept the targets `ins1` to `ins4`.
- LEARN (`watch`) also watches the insert effects.

## [0.8.0] - 2026-12-21

### Added

- API version 7: `seq_tempo_set(idx, bpm)` sets the stored tempo of any sequence (0-127), also of a sequence that is
  not current, without an undo step. The MPC limits the value to 20-999 BPM. The change runs on the MPC's main
  thread. It gives 1 (in the queue) or 0 (refused: not a number, no such sequence).
- API version 8: `track_name(track, out, out_len, &uid)` gives the name of a normal track and a session id. The
  session id stays the same while the MPC app runs, also when the track gets another number after you delete a
  track before it. It is not kept across a project load. It gives 0 (ok) or -1 (no such track).
- API version 9: the `param_flags()` bits `PB_PF_PAD_OK`, `PB_PF_KEYGROUP_OK`, `PB_PF_PROG_DRUM_OK` and
  `PB_PF_PROG_KEYGROUP_OK` tell where an id may be read and written.
- `pb_version()` in `param_bridge_api.h` gives the version text of the loaded library, for example "0.8.0" (NULL
  for older libraries). The library exports `paramBridge_version()`.
- `tracks`: each line shows the track name, for example `TRACK n=1 type=drum name="Drum 001"`.

### Changed

- On drum and keygroup tracks, paramBridge reads and writes only the ids of its safe lists: the ids that the MPC's
  own Q-Link menus offer for the track type, and ids that a write test showed safe. It refuses all other ids
  (`ERR not a safe parameter for this track type`; the API calls fail or are dropped). Measured on MPC OS 3.11.0.12:
  one read of id 1008 ("DrumFX 9") on a drum pad crashed the MPC app. Plugin parameters and other track types are as
  before.
- Keygroup tracks, program target: 34 ids store a value but do nothing on a keygroup program (for example Filter
  Cutoff). paramBridge now reads and writes the id that the MPC's own screen, Q-Links and automation use. One value
  applies to all keygroups of the program (measured).
- Track Mute and Solo (program ids 256 and 257) switch only at 1.0: paramBridge sends 1.0 for 0.5 and more, else 0.
- `pb_load()` asks for API 9 first, then for each older version down to 3.
- One LEARN at a time: while one thread uses `watch_begin` / `watch_poll`, another thread's calls give -1 (it can
  try again). A LEARN snapshot that is not used for 2 s is free again.
- While `watch` or `latency` runs, paramBridge continues to send the queued `set()` changes and to move the ramps.
- `set()` and `get()` check the target: pad 0-127, plugin (256, with an existing parameter index) or
  program (257, a known MPC id).
- A client that does not read its answer for 1 s loses the rest of the answer. Before, it could stop paramBridge.
- The tempo log writes the first tempo change and then every 1000th (was every change).
- If paramBridge does not find the MPC's command factory, it searches again after 5 s (was at each call).
- Long loops (lists, `watch`, `latency`) stop with `ERR the project changed` when the project or the track changes.
- `set()` and `tempo_set()` give 0 when paramBridge's own thread did not start.
- An API call that comes back into paramBridge on a thread that already works in paramBridge fails at once (before,
  it could hang).
- Fewer system calls for each queued change: one track look-up for each track and batch.

### Fixed

- A NaN value got past the value checks and went to the MPC's setter. Now it is refused.

## [0.7.0] - 2026-12-16

### Added

- API version 6: `param_flags(id)` tells what kind of MPC parameter an id is: `PB_PF_LISTED` (in
  `param_table_entry`), `PB_PF_INSTRUMENT` (a parameter of a drum pad or a keygroup, the 8 layers included),
  `PB_PF_LAYER` ("Layer 1 ..." to "Layer 8 ..."). It gives -1 for an unknown id.

### Changed

- `pb_load()` asks for API 6, then for each older version down to 3.

## [0.6.0] - 2026-12-15

### Changed

- paramBridge works on MPC OS 3.11.0.12 only (was 3.10.1.12). On any other build, it does not start. Only the
  addresses of the two tempo functions changed; the other offsets and the parameter registry are the same as in
  3.10.1.12 (read from the 3.11.0 update image).

## [0.5.0] - 2026-12-12

### Added

- API version 5: `seq_current()` gives the index (0-127) of the MPC's current sequence, or -1. `seq_tempo(idx, &bpm)` reads the stored tempo of any sequence; it gives 0 (ok) or -1.
- `seq`: shows the current sequence and its tempo, for example `OK seq=3 tempo=114.133`.

### Changed

- `pb_load()` asks for API 5, then 4, then 3.

## [0.4.1] - 2026-12-12

### Added

- API version 4: `plug_param_automatable(track, index)` gives 1 if the VST plugin reports the parameter as automatable, 0 if not, -1 if not known.
- API version 4: `tempo_get(&bpm)` reads the running tempo. It gives 0 (ok) or -1 (not found).
- API version 4: `tempo_set(bpm)` sets the tempo of the current sequence without an undo step, as `tempo <bpm> direct` does. It puts the value in a queue and does not block. Only the latest value waits. It gives 1 (in the queue) or 0 (the value is not a number).
- `params <track> plug`: each line has `automatable=1` or `automatable=0`.

### Changed

- `watch` (LEARN) ignores VST plugin parameters that are not automatable.
- `pb_load()` in `param_bridge_api.h` asks for API 4. If the installed paramBridge is older, it uses API 3.

## [0.4.0] - 2026-12-11

### Added

- `tempo`: shows the running tempo, for example `OK bpm=90.000`.
- `tempo <bpm>`: sets the tempo with an undo step, as the tempo Q-Link does. Reply: `OK queued bpm=100.370`.
- `tempo <bpm> direct`: sets the tempo of the current sequence without an undo step. Reply: `OK queued bpm=100.370 direct`. The project saves this tempo.
- The MPC limits the tempo to 20 to 999 BPM. Fractions, for example 100.37, work.
- The change runs on the MPC's main thread, through the same queue as the tempo Q-Link.

## [0.3.7] - 2026-12-05

### Fixed

- 0.3.6 regression: `TRACKS` listed no tracks, and plugins could not assign parameters (LEARN, POPULATE). Cause (measured): the track list had a stale slot after its end that repeats its last track. 0.3.6 rejected the list because of the repeat and took an array of the master tracks only. paramBridge now counts a run of track pointers up to its first repeated track. A stale slot after the list does not start a new search. The test host `v1test` has this case: it failed with 0.3.6 and passes with 0.3.7.

## [0.3.6] - 2026-12-05

### Fixed

- After an MPC app restart, paramBridge used a wrong track list. `TRACKS` showed 2 tracks, both with the plugin of the selected track, and paramBridge did not search again. Cause (measured): at app start, before the MPC restored the project, the longest array of tracks was an array that holds the selected track twice. paramBridge now takes the longest array that starts a memory block, holds each track only once and holds the master output track. The test host `v1test` has this case: it failed with 0.3.5 and passes with 0.3.6.

### Changed

- If paramBridge finds no track list, it searches again after 5 s or more (a search takes about 1 s). Until then a command answers at once with no tracks. The log shows "no track list found yet" one time.

## [0.3.5] - 2026-12-04

### Added

- `install.sh` and `uninstall.sh`: install, update, roll back and remove paramBridge on the MPC over SSH. They ask before they restart the MPC app.

### Changed

- `build.sh` builds only paramBridge, `pbctl` and `v1test`. The binaries have no debug symbols.
- Licence: MIT.
- README: install with the scripts or a release zip. `WATCH`, `LATENCY`, `PARAMBRIDGE_DISABLE` and the API for plugin developers are documented.

## [0.3.4] - 2026-11-29

### Added

- The parameter table is now the full MPC registry: 1156 parameters (was 260), read from the running app (`test/regdump.c`, `data/registry_runtime_3.10.1.12.tsv`). Names and display texts work for all of them, for example the layer and CV parameters.
- API version 3: `param_name(id, ...)` gives the name and display range of any parameter id. API version 2 clients still load. `param_table_count` and `param_table_entry` keep the old 259 parameters, so the lists of the sequencers do not change.
- WATCH (LEARN): keygroup tracks: keygroups 1-16 with their 372 keygroup parameters (incl. layers 1-8); keygroup and CV tracks: all program parameters.

### Changed

- WATCH ignores a value that paramBridge wrote in the last second (queued sets, ramps, `SET`), and a value that changes in the first 0.3 s after `watch_begin` (such a value stays ignored).

## [0.3.3] - 2026-11-29

### Fixed

- No VST plugin was found after the MPC app had run for some time: `TRACKS` showed `N4juce17VSTPluginInstanceE`, display texts were `?`, and `PARAMS <track> plug` gave "parameter names need a VST plugin". Cause (measured): the app had 28875 memory mappings, 28222 of them in `/dev/shm`, and paramBridge kept only the first 8192, so the VST libraries were not in its list. paramBridge now does not keep `/dev/shm` mappings (they hold no code and no objects). The limit stays 8192 entries (the MPC locks all memory; each entry is 184 bytes). The test host `v1test` now makes 9000 `/dev/shm` mappings first: it failed with 0.3.2 and passes with 0.3.3.

## [0.3.2] - 2026-11-28

### Fixed

- A VST plugin loaded after paramBridge's last full track scan was not found: `TRACKS` showed `N4juce17VSTPluginInstanceE`, and `PARAMS <track> plug` gave no names. paramBridge now reads the memory maps again when a plugin's code is not in the known maps (at most once per second).

## [0.3.1] - 2026-11-28

### Changed

- `TRACKS` and the API's `track_info` show a built-in plugin by its display name ("OPx-4", "Solina"), not its class name ("Fm6Synth", "XpandSolina"). paramBridge reads the name from the plugin object (a text at offset 0x150, measured on MPC OS 3.10.1.12). If that text cannot be read, it shows the class name as before.

## [0.3.0] - 2026-11-28

### Added

- Move-to-assign: the command `WATCH` and the API functions `watch_begin`, `watch_poll` and `watch_end` (API version 2). They find the parameter that you move on the MPC.

## [0.2.0] - 2026-11-28

### Added

- The in-process API for plugins: `src/param_bridge_api.h`. A plugin loads paramBridge with `pb_load()` (`dlopen`).
- `set()` puts a change in a queue for paramBridge's own thread and does not block.

### Changed

- paramBridge uses no hooks in the MPC app.
- paramBridge uses no CPU time when it is idle.

## [0.1.0] - 2026-11-28

### Added

- `param_bridge.so`: an `LD_PRELOAD` library for the MPC app (MPC OS 3.10.1.12, Gen 2 only). It serves text commands on `/run/paramBridge.sock`.
- Commands `HELLO`, `TRACKS`, `PARAMS`, `GET`, `SET`, `RAMP` and `STOP`.
- `TRACKS` lists the normal tracks only. It does not list the master tracks (submixes, returns, outputs).
- Targets: pads `A01` to `H16`, program level `prog`, and plugin parameters `plug` (VST and built-in plugins).
- Parameters by id or by name. The names come from the MPC's own parameter table (260 ids) or from the VST plugin.
- Values from 0 to 1, or a screen number with the suffix `d`.
- Ramps in milliseconds with the curves `lin`, `exp` and `log`, updated every 10 ms, at most 16 at the same time.
- `pbctl`: a command-line tool for the MPC.
- A build ID check: on another MPC build the library does nothing.
- A switch-off file: `/data/mpc-addins/paramBridge/disabled`.
