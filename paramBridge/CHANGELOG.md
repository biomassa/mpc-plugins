# Changelog

All notable changes to paramBridge are in this file. The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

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
