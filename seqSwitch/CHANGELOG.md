# Changelog

This file records all notable changes to seqSwitch.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.2.0] - 2026-12-12

### Changed

- The 32 sequences are now called bits: the Sequence knob is Bit. The status line counts plugins, for example FOLLOWING 3 PLUGINS.
- Fewer parameters can be automated: 2 (was 5). Only the controls that change the sound or the playback are in the
  MPC's automation list. The screen parameters (markers, touch areas, buttons, lists and texts) are no longer in the
  list. All parameters are still saved with the project.
  The list is in the README (Parameters and automation).

## [0.1.0] - 2026-12-06

### Added

- First version. One page, SWITCH: Timing (AT ONCE, NEXT BAR) and the FOLLOWING text in the header, 32 sequence buttons (8 × 4) under it.
- A touch on a sequence button sends a command to all seqs through a shared memory area (`/dev/shm/blackdingus-seqbus`, code in `common/seq_bus.h`).
- Amber button: the sequence that plays. Blue button: the sequence that waits for the next bar line.
- A touch on the amber button while a switch waits cancels the switch. A touch on another sequence replaces the waiting one, at the same bar line. When the MPC stops, a waiting switch happens at once.
- FOLLOWING shows the number of seqs that were active in the last second.
- More than one seqSwitch: the last command wins, and each seqSwitch shows the commands of the others.
- Parameters: Following, Sequence, Timing, Playing, Waiting.
