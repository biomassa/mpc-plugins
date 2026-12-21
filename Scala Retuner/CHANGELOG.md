# Changelog

This file records all notable changes to Scala Retuner.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.5.0] - 2026-12-21

### Changed

- The Root knob shows the MPC note names: 60 = C3 (was C4), as in scalaCV.
- ROLL page: the roll stops when it shows no notes and no note sounds. It starts again one step after the next note.
  Before, the worker woke each sixteenth note, also with no notes and on any page.
- Trace 1-8 (parameters 43-50) are no longer written. They stay 0. No part of the screen used them.
- The MIDI output has its own thread with real-time priority, as in the seqs. A scale file read or a screen update no
  longer delays the MIDI.
- The control names and the LAST NOTE text are white (were grey).
- The plugin tells the MPC its version 1.5.0 (1.4.0 told 1.2.4).

### Fixed

- After a change of the tuning (Scale, Mapping, Root, Root Tune or In Bend) while a note sounded, a bend wheel move
  used the new tuning for that note. The pitch could then be one or more semitones wrong. Now each note keeps the
  tuning of its note-on.
- After CC 121 (Reset All Controllers), the plugin did not send the next pitch bend when it was 0. Now it sends the
  next pitch bend on each channel.
- A pitch bend that did not fit into the full message queue was kept as sent.
- A full message queue dropped messages with no sign, also note-offs, so notes could hang. The queue is now larger
  (4096 messages). After a drop, the plugin sends All Notes Off (CC 123) on each channel that played.
- With two or more Scala Retuners, a reloaded instance got a new number in its port name (for example "Scala Retuner
  3 MIDI Out" in place of "Scala Retuner 2 MIDI Out"). The target tracks then lost their input port. Now an instance
  takes the lowest free number.
- The LAST NOTE text on the ROLL page did not show on the MPC. A label with no valid parameter draws nothing (SDK UI
  reference, 6.3).
- A scale file read no longer makes the MPC screen wait.

## [1.4.0] - 2026-12-12

### Changed

- Fewer parameters can be automated: 11 (was 262). Only the controls that change the sound or the playback are in the
  MPC's automation list. The screen parameters (markers, touch areas, buttons, lists and texts) are no longer in the
  list. All parameters are still saved with the project.
  The list is in the README (Parameters and automation).

## [1.3.0] - 2026-12-07

### Changed

- The scales and mappings come from the shared folder `/storage/Scales` on the MPC, as in scalaMPE and gestureSeq.
  The plugin has no scale files of its own now.
- The Scale list starts with the built-in 12-EDO, the Mapping list with Linear. A file named 12-edo.scl in the folder
  is not shown a second time.
- The Scale and Mapping knobs select one list entry for each step (1-64). A value after the last entry selects the
  last entry.
- RETUNE page: the SCALE list (7 rows) and the MAPPING list (2 rows) are in column 4. Touch a row to select it. Drag
  to scroll. The text "Scala Retuner" is removed from the page.
- The Scale and Mapping cells show the name of the file in use. A double tap on these cells does nothing.

### Added

- New parameters at the end: Scale Name, Mapping Name, Scale Row 1-7, Scale Sel 1-7, Scale Touch X, Scale Touch Y,
  Scale Bar X0-X9 / Y0-Y9, Mapping Row 1-2, Mapping Sel 1-2, Mapping Touch X, Mapping Touch Y, Mapping Bar X0-X9 / Y0-Y9.

### Removed

- `Content/Scales` (12-edo.scl, 22edo.scl, 31-edo.scl, ji_7.scl, 31edo.kbm). The package has these files in the
  folder `Scales`.

## [1.2.4] - 2026-12-06

### Changed

- The ROLL page and the other display parameters: at most 6 display changes go to the MPC each 10 ms (was: each
  change at once). In gestureSeq, a burst of display changes made audible clicks (measured on the MPC One G2).

## [1.2.3] - 2026-11-21

### Removed

- The Q-Link action change of 1.2.2. It was not based on the SDK documentation, and it changed nothing on the MPC. The cause of the wrong Q-Link assignments is not known yet.

## [1.2.2] - 2026-11-21

### Fixed

- Touching a control did not select its Q-Link bank, so the Q-Links changed other parameters than the touched one. The fine knob step (1.3.1 / 1.2.1) wrapped each control's handle in DisableCoarseIncrement, and the MPC did not find the Q-Link bank of a wrapped handle. The Q-Link action now uses the plain parameter.

## [1.2.1] - 2026-11-21

### Changed

- Knobs, faders and the data wheel move by the fine step without Shift. Before, the normal step was too coarse. Shift gives no finer step.

## [1.2.0] - 2026-11-21

### Added

- The ROLL page: a scrolling piano roll in the pitch classes of the scale.
  - One horizontal line for each scale degree in one period, with the degree number at the left. Degree 0 is the brighter bottom line. Up to 31 lines.
  - 16 columns of note markers, one color for each of the first 8 output channels. The markers scroll to the left by one column each sixteenth note, at the tempo of the MPC. When the sequencer is stopped, they scroll at the last tempo (120 bpm if none).
  - The newest column (at the right) follows the notes and the bend wheel at once. A note that is shorter than one step also gets a marker.
  - The top row shows the last note as scale degree, period number and cents (for example `7\22`, `Oct +0`, `381.8c`).
  - Q-Links 1-4 control Scale, Mapping, Root and In Bend.
- Display parameters 11-197: Grid X, Grid 1-31, Trace 1-8, Last Deg, Last Oct, Last Cents, Col X 1-16 and 128 roll cells (C1 V1 to C16 V8). The plugin writes them. If you change them, the plugin writes them again.
- `skin/make_skin.py` makes the skin in `skins/`: the RETUNE page from `ui.json` and the ROLL page.
- CPU, measured on the MPC One G2 with a dense pattern: the ROLL page adds about 35% of one CPU core (about 4% of all 8 cores) while it is on the screen. Other pages add nothing measurable. The plugin itself uses less than 0.01% CPU.

### Changed

- The skin is hand-written now (`skins/`). After a change to `ui.json` or to the parameters, run `skin/make_skin.py` before the build.
- The worker thread sends display updates at most each 10 ms, and only for the values that changed.

## [1.1.0] - 2026-11-20

### Added

- The In Bend parameter (0-24 scale steps, default 2). The bend wheel moves the pitch in scale steps. Wheel fully up gives the pitch of the key that is In Bend steps higher. Wheel fully down gives the pitch of the key that is In Bend steps lower. Values between are interpolated in cents. 0 disables the wheel.
- Pitch bend forwarding. The plugin adds the wheel bend to the retuning bend of each note. It sends the result on all channels that played a note, also during the release.
- All CCs go to all output channels in use.
- Channel aftertouch goes to all output channels in use. Polyphonic aftertouch goes to the channel of its note.
- Sustain (CC64). A note that you release while the pedal is down keeps its channel until the pedal is up. New notes do not use that channel. Keygroup tracks do not release on pedal up: see [knownIssues.md](knownIssues.md).
- All Notes Off (CC120, CC123) releases all notes. The plugin also forwards it.
- `knownIssues.md`.

### Changed

- Version 1.1.0 is tested on the MPC One G2 (MPC 3.10.1), with a keygroup with a sine sample and 22edo. All wheel positions are within 0.1 cents. CC1, CC11 and channel aftertouch arrive 1:1.

## [1.0.0] - 2026-11-20

### Added

- A silent instrument plugin. It retunes the notes of its track to a Scala scale (.scl) and an optional keyboard mapping (.kbm).
- For each note, the plugin sends the nearest 12-TET note and a pitch bend through its own ALSA MIDI port, "Scala Retuner MIDI Out". Each note gets its own MIDI channel.
- Parameters: Velocity, Scale, Mapping, Root, Root Tune, Bend Up, Bend Down, Curve, First Ch, Voices.
- Curve: Symmetric for keygroups, OPx-4 for OPx-4.
- Scales: 12-edo, 22edo, 31-edo, ji_7, 31edo.kbm.
- Tested on the MPC One G2 (MPC 3.10.1), 22edo, keys 50-82. A keygroup with a sine sample is within 0.3 cents. OPx-4 is within 3.3 cents.
