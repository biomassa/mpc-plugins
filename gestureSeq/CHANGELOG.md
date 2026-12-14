# Changelog

This file records all notable changes to gestureSeq.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.4.0] - 2026-12-11

### Added

- While the assign panel is open, knob 1 and knob 2 of each Q-Link bank on EXPR and FADERS scroll the PARAM list: knob 1 one row, knob 2 one page (9 rows) per step. While the panel is open, these knobs rest in the middle, and the first slot of each row (X1, Y1, Z1, R1, F1.1-F8.1) uses Min 500 and Max 500. When the panel closes, the real Min and Max come back. A project saved while the panel is open keeps the real values.

### Changed

- The 32 sequences are now called bits, so they are not mixed up with the MPC sequences. The Sequence knob is Bit, the SEQ header shows BIT, and Clear Seq is Clear Bit. MIDI notes 60-91 still select the bits. COPY SEQ, PASTE SEQ and CLEAR SEQ are COPY BIT, PASTE BIT and CLEAR BIT. The status text is 'MPC loop cut the bit'.
- The PARAM list of a plugin track shows only the parameters that the plugin reports as automatable. Display and setup parameters are not in the list (for example the waveform columns W1-W240 of driftLoop). This needs paramBridge 0.4.1 or later. With an older paramBridge, the list shows all parameters, as before.
- LEARN finds only automatable plugin parameters (paramBridge 0.4.1 or later).
- If a plugin has no automatable parameters, the PARAM list shows "no targets" below [none].
- A slot that already has a parameter that is not automatable keeps it. The slot continues to work and shows the name of the parameter.
- Fewer parameters can be automated: 77 (was 1910). Only the controls that change the sound or the playback are in the
  MPC's automation list. The screen parameters (markers, touch areas, buttons, lists and texts), the navigation
  knobs and the knobs that edit the selected note are no longer in the list. All parameters are still saved with the project.
  The list is in the README (Parameters and automation).

## [0.3.0] - 2026-12-07

### Changed

- SEQ page: the Q-Link Seq moves by 1 for each detent. Steps, Zoom and Page move by about 8 for each detent (the MPC
  gives a Q-Link about 128 detents for the full range); push SHIFT to move them by 1.
- The Scale list starts with the built-in 12-EDO, the Mapping list with Linear. A file named 12-edo.scl in the folder
  is not shown a second time.
- The Scale and Mapping knobs select one list entry for each step (1-64), as in the other Scala plugins of
  blackdingus. Before, they scrolled the lists. A value after the last entry selects the last entry.
- The Scale and Mapping cells show the name of the file in use. A double tap on these cells does nothing.

### Added

- New parameters at the end: Scale Name, Mapping Name.

## [0.2.0] - 2026-12-06

### Added

- SEQ page (the first tab): a roll of the edited sequence by scale degree, with SELECT and ERASE, ALL, COPY, PASTE,
  DEL, UNDO, DUP, pages, the Q-Links Note, Deg, Move, PROB, Seq, Steps, Page, Rate, Zoom and Nudge, COPY SEQ,
  PASTE SEQ, CLEAR SEQ, and the REC, DUB, PLAY, STOP and SNAP buttons.
- PROB per note (0-100 %, rolled on each loop pass). The note bar is dimmer at lower PROB.
- Preview (PREVIEW on the SEQ page, default On): a touched note plays once with its gesture.
- Beg Trim (TRIM on the SEQ page, default Off): when Rec stops, the loop starts at the first note of the take.
- MPC Jump (IGNORE JUMPS on the SETUP page): Reset (as before) or Ignore (gestureSeq runs its own loop from MPC Play
  to Stop).
- Status "MPC loop cut the sequence" (MPC Jump Reset) and "Memory full: not pasted".
- New parameters at the end: PROB, Nudge, the SEQ page buttons and display parameters, MPC Jump, Preview, Beg Trim.
- seqSwitch: gestureSeq follows the commands of the seqSwitch plugin (a shared memory area, `/dev/shm/blackdingus-seqbus`). A command acts as a sequence note: while the MPC is stopped it selects the sequence; while the MPC plays it starts the sequence at its Range Start at the time of the command. The sequence notes 60-91 work as before.

### Changed

- Rec while the MPC plays starts at once (was: at the next loop start). The press is step 1, and the live notes held
  at the press are recorded. Rec during Dub also starts at once.
- Dub while the MPC plays starts at once (was: at the next loop start).
- The tabs: SEQ is the first tab; TUNE, EXPR, FADERS and SETUP move one place right. Remove gestureSeq from the track
  and add it again after the update.
- The SETUP config status is on its own line.
- The plugin reports at most 6 display changes to the MPC each 10 ms (was: all changes at once). A burst of reports
  made audible clicks while you scrolled the SEQ page (measured on the MPC One G2: about 70 µs of the MPC's audio
  thread for each report). The screen can show a mix of old and new bars for a moment.
- Input Direct: the input thread waits for the LinnStrument instead of reading it each 1 ms. A message is read as
  soon as it arrives (was: up to 1.6 ms later, once 4.5 ms, measured).

### Fixed

- A note at the very start of step 1 did not play again after the loop end.

## [0.1.0] - 2026-12-06

### Added

- First version, made from scalaMPE 0.2.0 (see the [scalaMPE changelog](../scalaMPE/CHANGELOG.md)). It contains all of scalaMPE: MPE voices, Scala tuning, the pad
  lights, the EXPR and FADERS assignments, and Input Direct. Its own MIDI port is "gestureSeq MIDI Out".
- A recorder with 32 sequences of 1-1024 steps: Rec, Dub, Play, Stop, Undo (8 steps), Snap, Rate, Steps.
- The notes keep their expression (X, Y, Z, release velocity). The fader moves are recorded as lanes.
- Sequence notes: notes 60-91 on MIDI channel 1 of the track select sequences 1-32.
- The project stores the 32 sequences.
- The recorder status line (Seq Status).
- No SEQ page yet: the recorder is used through its parameters.
