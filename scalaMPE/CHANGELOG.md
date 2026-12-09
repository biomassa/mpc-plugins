# Changelog

This file records all notable changes to scalaMPE.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.3.0] - 2026-12-07

### Changed

- The Scale list starts with the built-in 12-EDO, the Mapping list with Linear. A file named 12-edo.scl in the folder
  is not shown a second time.
- The Scale and Mapping knobs select one list entry for each step (1-64), as in the other Scala plugins of
  blackdingus. Before, they scrolled the lists. A value after the last entry selects the last entry.
- The Scale and Mapping cells show the name of the file in use. A double tap on these cells does nothing.

### Added

- New parameters at the end: Scale Name, Mapping Name.

## [0.2.1] - 2026-12-06

### Changed

- Input Direct: the input thread waits for the LinnStrument instead of reading it each 1 ms. A message is read as
  soon as it arrives (gestureSeq with the 1 ms poll, measured: up to 1.6 ms later, once 4.5 ms).

## [0.2.0] - 2026-12-05

### Added

- Input (SETUP bank 2): Direct (default) or Track. Direct reads the LinnStrument through scalaMPE's own ALSA sequencer input; from its track scalaMPE then uses only the MPC's All Notes Off. Track reads the LinnStrument from the track's MIDI input, as in 0.1.0.
- Release velocity (Input Direct): the note-offs to the voice tracks carry the LinnStrument's release velocity.
- R, a new expression source on EXPR (row 4, slots R1 and R2): the release velocity, written at note-off and kept until the next note-off on that voice.
- Status "Direct: no LinnStrument" when Input is Direct and the LinnStrument is not connected.
- A change of Input releases the held notes.

### Changed

- EXPR has four rows (X, Y, Z, R) with less space between them.
- Projects from 0.1.0 load with Input Direct. Set Input to Track to keep the 0.1.0 behaviour.

## [0.1.0] - 2026-12-01

### Added

- First version. A silent instrument for a LinnStrument in MPE mode (one MIDI channel for each note).
- 1-4 voices (default 3). Voice n plays on output channel n of the port "scalaMPE MIDI Out". A free voice that stopped first gets a new note; when all voices are in use, the oldest note stops.
- Scala tuning (.scl, .kbm) from the shared folder `/storage/Scales`, with a built-in 12-EDO scale if the folder is missing. The project stores the scale and the mapping.
- X in pads: one pad is one scale step, so a slide ends on the pitch of the target pad. The bend stops at the bend range of the target.
- Y (CC 74) and Z (channel pressure) go to the channel of the voice; the faders (CC 1-8 on channel 1) go to all voice channels.
- With paramBridge: EXPR (X1, X2, Y1, Y2, Z1, Z2) and FADERS (F1.1 to F8.2) slots move the same parameter on all voice tracks, with Min and Max, at most 100 writes per second per target. Assign panel with PARAM list, LEARN, UNLINK and POPULATE. Targets on built-in MPC synths show as "Param <number>".
- TUNE page with finger-scrolled SCALE and MAPPING lists.
- Smooth (Off, 1-50 ms, default 20 ms): the paramBridge targets glide to each new value.
- SETUP page: Voices, First Track, Velocity, Smooth, Bend Up / Down, Curve (moved from TUNE), SEND CONFIG (the LinnStrument global settings), FADERS (the right split as CC faders), the status lines.
- LinnStrument pad lights on TUNE (from the Max patch linn.lights.js): patterns root, ji, kite, factors, steps, consonance, harmonics; Primes, Harm, Subharm, Bottom-Left, Row Offset; SEND (MIDI setup, bend range, row layout, lights) and DEFAULT. Tested against linnkit's reference grids (81 grids, all pads and colours equal).
- CC OUT page (third FADERS sub-page): the CC number each fader sends (F1 CC .. F8 CC: Off, 0-119; default 1-8).
