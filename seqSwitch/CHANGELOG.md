# Changelog

This file records all notable changes to seqSwitch.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.3.0] - 2026-12-21

### Changed

- NEXT BAR: seqSwitch counts the beats itself and puts the bar line on the counted beats. The MPC changes the song
  position that it gives to plugins when the tempo changes (for example from tempoDrift). Before, a tempo change moved
  the bar line, so a switch could come early or late. The followers of this release (scalaSeq 3.4.0, percSeq 2.3.0,
  gestureSeq 0.5.0, driftLoop 0.8.0, driftMod 0.3.0) count the beats in the same way.
- The text TIMING and the text on the buttons are white (were grey).
- The text on the buttons uses the font Titillium Web (the font of the MPC labels).
- The plugin tells the MPC its version 0.3.0 (0.2.0 told 0.1.0).

### Fixed

- NEXT BAR at the end of a looping MPC sequence: when no audio block reached the loop end, the switch did not occur,
  and seqSwitch and the seqs waited for ever. Measured on the MPC One G2: at 122.5 BPM with a 20-beat loop, the last
  block ends 7 samples before the loop end. Now the switch occurs at the loop start.
- A new seqSwitch, or a loaded project, showed the bit of the last command since the MPC started, also a command
  from another project. The seqs did not switch, so the screen and the seqs showed different bits. Now seqSwitch
  shows its saved bit.
- The buttons showed a switch also when the command did not get to the seqs (no shared memory). Now the buttons
  change only when the command is sent.
- When the MPC app stopped while it wrote a command, the shared memory stayed locked until the MPC restarted. Then no
  switch worked. Now seqSwitch and the seqs release such a lock when they open the shared memory.
- When you removed seqSwitch while it waited for the shared memory, the MPC could wait up to 2 s.
- The TIMING text did not show on the MPC. A label with no valid parameter draws nothing (SDK UI reference, 6.3).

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
