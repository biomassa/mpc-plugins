# mpc-plugins

Plugins for Akai MPC standalone hardware, made with the official [MPC Plugin SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk). The manufacturer name of the plugins is blackdingus.

> This software was developed with the assistance of a LLM.
>
> **The plugins are in a VERY EARLY DEVELOPMENT STAGE.** Expect bugs, missing features and changes that break saved projects. A plugin bug can freeze the MPC: save your work often.

## Plugins

| Plugin | Type | Description |
|---|---|---|
| [Scala Retuner](Scala%20Retuner/) | Instrument (silent) | Retunes the notes of its track to a Scala scale. Keygroup and OPx-4 tracks play the retuned notes. |
| [scalaSeq](scalaSeq/) | Instrument (silent) | A monophonic pitch and gate sequencer for Scala tunings, with lanes, chance operations, parameter lanes and locks (with paramBridge). It plays MIDI on keygroup and OPx-4 tracks. |
| [scalaMPE](scalaMPE/) | Instrument (silent) | Plays a LinnStrument in MPE mode on the MPC, in a Scala tuning, with 1-4 voices on their own tracks. With paramBridge, the finger expression (X, Y, Z) and 8 faders move parameters of the voice tracks. |
| [gestureSeq](gestureSeq/) | Instrument (silent) | Records a LinnStrument in MPE mode with all its expression and loops it in 32 bits, in a Scala tuning. Contains all of scalaMPE. |
| [percSeq](percSeq/) | Instrument (silent) | A 16-row step sequencer for drum tracks and chopped samples. Each row has its own playhead, rate and length. Chance operations with a sound pool, FLAM, sample reverse, parameter lanes and locks (with paramBridge). It plays MIDI on a drum track. |
| [scalaCV](scalaCV/) | Instrument (silent) | Changes the notes and pitch bend of scalaSeq, percSeq or Scala Retuner into pitch, gate and velocity on the CV outputs of the MPC. Needs paramBridge and a CV track. |
| [seqSwitch](seqSwitch/) | Instrument (silent) | Switches all scalaSeq, percSeq, gestureSeq, driftLoop and driftMod instances to the same bit (1-32) from one place, at once or at the next bar line. |
| [driftLoop](driftLoop/) | Instrument | A free-running looper with 4 voices that do not follow the tempo, for live performance. Loops of WAV files from any drive or recorded live (LOOP with overdub, or a ROLLING buffer), start and length on the waveform, voices moved in a pan / level field, envelopes for level and pan, a gesture recorder on the pads, time-stretch (Bungee), MOD (2 LFOs, 2 drawn envelopes and 2 MSEGs per voice), pad colours, and effects per voice: a resonator from Mutable Instruments Rings, filter, drive, crush, SRR, AM, Beads granular (Mutable Instruments) and a tape delay. |
| [driftLoop In](driftLoopIn/) | Effect | Live input for driftLoop. Put it on an audio track that carries the live sound; driftLoop records from it on its REC page. |
| [driftMod](driftMod/) | Instrument (silent) | 4 LFOs, 4 drawn envelopes and 8 MSEGs (multi-segment modulators), started by pads or notes, that move MPC parameters (drum, keygroup, plugin, CV outputs). Needs paramBridge. |
| [gestureTwister](gestureTwister/) | Instrument (silent) | A gesture looper for the DJ TechTools Midi Fighter Twister. Hold a knob to record its turns; the gesture plays as a loop and moves one MPC parameter (plugin, drum pad, drum program, keygroup, CV output). Needs paramBridge. |
| [tempoDrift](tempoDrift/) | Effect | Changes the MPC tempo (marks, a drawn curve, a drift with the shapes of driftMod, or a macro). The audio goes through it unchanged. Needs paramBridge. |

The user guides (features and basic use) are in the root of this repository: [docs-percSeq.md](docs-percSeq.md), [docs-scalaSeq.md](docs-scalaSeq.md), [docs-Scala Retuner.md](docs-Scala%20Retuner.md) and [docs-driftLoop.md](docs-driftLoop.md).

Each plugin folder has:

- `README.md`: the details (parameters, setup, build and test).
- `CHANGELOG.md` and `knownIssues.md`.

The plugins send their MIDI through their own ALSA port, for example "percSeq MIDI Out". This is not part of the official SDK host contract.

Code that more than one plugin uses is in `common/`.

## paramBridge

paramBridge is an add-in for the MPC app. It lets a plugin set and read MPC parameters directly. It works on pad parameters of drum tracks, program parameters, keygroup parameters, the parameters of plugins (VST plugins and the MPC's own plugins) and the parameters of insert effects. You do not need MIDI Learn.

These plugins use paramBridge: percSeq, scalaSeq, scalaMPE, gestureSeq, scalaCV, driftMod, gestureTwister and tempoDrift. Each plugin README tells what paramBridge adds and what does not work without it.

Save your project before you install, update or remove paramBridge: the MPC app restarts.

### Requirements

- MPC One G2 with MPC OS 3.11.0.12. On a different MPC OS build, paramBridge does not start. paramBridge 0.5.0 and older work only on MPC OS 3.10.1.12.
- Other Gen 2 models (MPC Live III, MPC XL, MPC Key 37 G2) are not tested.
- Developer mode on the MPC (it starts the SSH server). A computer with `ssh` (macOS, Linux, or Windows with WSL).

### Install

1. Download `paramBridge-<version>.zip` from the [releases page](https://github.com/biomassa/mpc-plugins/releases) and unzip it.
2. On the MPC, turn on developer mode: Preferences → Info, tap the version value 3 times, the serial number value 2 times, the firmware version 1 time. This starts the SSH server of the MPC.
3. Save your project on the MPC.
4. On your computer, in the paramBridge folder, run `./install.sh`. If the MPC has a different network name, add its name or IP address: `./install.sh 192.168.1.50`.
5. The script asks if it can restart the MPC app. Unsaved work is lost.

The script copies `param_bridge.so` and `pbctl` to `/data/mpc-addins/paramBridge` on the MPC. The plugins load paramBridge from this folder when they start. You do not need other settings.

To go back to the previously installed version: `./install.sh --rollback`.

### Turn it off or remove it

- To turn it off: create the file `/data/mpc-addins/paramBridge/disabled`. Then restart the MPC app.
- To remove it: run `./uninstall.sh` (or `./uninstall.sh <address>`). It deletes `/data/mpc-addins/paramBridge` and asks if it can restart the MPC app.

The plugins continue to work without paramBridge. Only the functions that set MPC parameters stop.

Details (commands, safety, the API for plugins): [paramBridge/README.md](paramBridge/README.md).

## Tools

Test tools for the MPC. They are not for music.

| Tool | Description |
|---|---|
| [tools/cc_monitor](tools/cc_monitor/) | CC Monitor, a silent plugin. It shows the last CC, a CC count and the last note that the MPC gives to a plugin on its track. |
| `tools/midi_probe` | A program that logs each event of an ALSA port with its time. |
| `tools/midi_send` | A program that sends a CC and a note through an ALSA port at a fixed interval. |
| `touchProbe` | A silent plugin that measures touch on the MPC screen. |

## Requirements

- An Akai MPC with MPC OS 3.10.1 or later. The plugins that use paramBridge (see [paramBridge](#parambridge)) need MPC OS 3.11.0.12. The plugins run only on standalone hardware, not in MPC desktop software.
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.
- To build: a clone of the MPC Plugin SDK and Python 3. The SDK installs its toolchain (Zig) at the first build.

## Build

This repository is the `plugins/` folder of an SDK clone. The SDK ignores this folder.

1. Clone the SDK:

   ```sh
   git clone https://github.com/inmusic-software/mpc-plugin-builder-sdk.git sdk
   ```

2. Get this repository into `sdk/plugins`. The folder already exists in the SDK clone, so use `git init` and `git pull`, not `git clone`:

   ```sh
   cd sdk/plugins
   git init -b main
   git remote add origin git@github.com:biomassa/mpc-plugins.git
   git pull origin main
   cd ..
   ```

3. Build a plugin from the SDK root. The build makes the native, 32-bit ARM and 64-bit ARM libraries:

   ```sh
   python3 tools/build.py "plugins/Scala Retuner"
   ```

The output is in `plugins/<Name>/build/blackdingus - VST - <Name>/`. Copy this folder into a `VST2 Plugins` folder on the internal storage of the MPC, then restart the MPC. On the MPC One G2 the SD card cannot load plugins (it is mounted `noexec`).

## License

MIT. See [LICENSE](LICENSE).
