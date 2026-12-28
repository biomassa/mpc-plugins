# Changelog

This file records all notable changes to gestureSeq.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.7.0] - 2026-12-29

### Added

- REL CC 119 on the SETUP page: the release velocity of each note also goes out as CC 119, before the note-off. It is on at
  the start, also in projects from before.
- MPEtoOneTrk on the SETUP page: all voices play one MPE instrument on one track. The targets then go only to the track
  First Track. It is on at the start, also in projects from before: set it off for one track for each voice.
- CV outputs in the PARAM list: on a CV track, PARAM shows CV Out 1 to CV Out 8. The two outputs of a socket are together:
  1 and 5, 2 and 6, 3 and 7, 4 and 8. LEARN still works. A learned parameter that is not a CV output has its own row
  after the outputs.

### Changed

- A CV Out target gets a new value after every audio block, not every 10 ms, for changes of 1 mV or more. Smooth glides it
  in steps of an audio block, over the same time.
- The buttons on the SETUP page are narrower, so that five are in the row.

## [0.6.0] - 2026-12-26

### Added

- Insert effects can be targets: turn TARGET past Prog. Each voice uses the same insert on its own track. If a voice's
  track has a different effect in that insert, the plugin sends nothing for this voice. If no voice track has the
  effect, the row shows "? <effect>".
- LEARN also finds a control that you move on an insert effect of a voice track.
- This needs paramBridge 0.9.0.

## [0.5.1] - 2026-12-22

### Changed

- MATRIX page: one click of a Q-Link changes AMT and VIA AMT by 1.

### Fixed

- With the assign panel open, the Q-Links that scroll the PARAM list could move it in the wrong direction when you
  turned back, and could miss slow clicks. Now one click of knob 1 moves one row, and one click of knob 2 moves one page.
- MATRIX page: the Q-Link that steps the TARGET of a row had the same fault. Now one click is one parameter.
- MATRIX page, with the assign panel open: the four Q-Links of a row had the same fault, and some did not move when
  SOURCE, AMT or VIA AMT was at its first or last value.

## [0.5.0] - 2026-12-21

### Added

- BITS page: the second page of the SEQ key. 32 tiles show the bits: the playing bit is amber, a bit that waits for
  the bar line is blue. Touch a tile to select that bit (as the Bit knob). Q-Link 13 turns Bit.
- BITS page: COPY, PASTE and CLEAR at the top. COPY takes the edited bit (one touch). PASTE and CLEAR are modes: a
  touch switches one on (lit) and the other off, a second touch switches it off. While PASTE is on, a touch on a tile
  puts the copy into that bit. While CLEAR is on, a touch on a tile clears that bit and keeps its Steps. The bit does
  not change. In these modes, a touch on the bit that REC or DUB records into does nothing. The edited bit gets an UNDO step.
- A tile is green for 1 s after a paste and red for 1 s after a clear.
- At a bit switch, DUB stops at the bar line, and an armed REC or DUB starts there.
- MATRIX page (function key 5, after FADERS), a copy of the MPC's own Mod Matrix page: 32 rows on 8 pages of 4 rows.
  Each row has SOURCE, AMT, TARGET, DIR, MIN, MAX, VIA SOURCE, AMT, SHAPER and AMT. See the README (MATRIX).
- Rows 1-24 are the slots X1 to R2 of EXPR and FADERS. A row starts with the source of its slot, and its MIN and MAX
  are the Min and Max of the slot (they stay automatable). Rows 25-32 are free.
- MATRIX sources: Bend X, Slide Y, Press Z, Velocity, Release R, Note and Fader 1-8. Recorded notes and fader lanes
  write the same sources as live play.
- The rows on one target add up from 0. The sum stays in the range of the target. One row with AMT 100 sends the
  same values as the slot did before.
- Assign panel: a search for the PARAM list. Touch the SEARCH field, type on the keyboard, touch DONE. The list
  shows only the parameters whose name contains the text. "no match": no parameter contains the text. The panel
  forgets the text when it closes.
- Assign panel: TARGET and LAYER, shown while the track of voice 1 is a drum track or a keygroup track. TARGET
  selects a pad (A01-H16), a keygroup (KG 1-KG 128) or Prog. LAYER selects the parameters of the pad or keygroup
  (Pad or Keygroup), of Layer 1-8, or of All Layers. A layer target shows as "L2 Level"; an All Layers target
  writes the parameter on all 8 layers. This needs paramBridge 0.8.0 or later.
- New parameters at the end: Bit Cur, Bit Wait, Bit Pick, Bit Flash, Search Open, Kbd X, Kbd Y, Kbd Lit, Kbd Digits,
  Search Text, Search Empty, Search No Match, Target, Target On, Layer, Layer On, and the parameters of the MATRIX
  page (2,057 parameters).

### Changed

- A bit switch by the Bit knob or a tile happens at the next bar line (was: at the loop end). A bit note still
  switches at once.
- The assign panel has the title of its MATRIX row, for example "MOD 1 TARGET" for X1 (was "ASSIGN X1"). "from 0"
  next to the title tells how the rows reach the target.
- Keygroup tracks: with paramBridge 0.8.0 or later, the PARAM list shows the parameters of the keygroup that TARGET
  selects (was "use LEARN").
- With paramBridge 0.8.0 or later, the pad, keygroup, layer and Prog lists show only the parameters that paramBridge
  allows for that track type.
- While the assign panel is open, the first slot of each row (X1, Y1, Z1, R1, F1.1-F8.1) keeps its real Min and Max.
  Its knobs still rest in the middle (500) and scroll the PARAM list. Before, the slot sent the middle of its range.
- The paramBridge writes go out on their own thread. LEARN, POPULATE and the lists no longer stop them (a
  paramBridge call can take up to about 1 s).
- The playhead of the SEQ page moves at most 15 times each second.
- A DUB pass that recorded nothing does not change the bit. Before, each pass also stopped a drag on the SEQ page.
- When the memory is nearly full, the oldest UNDO steps are removed first. The memory figure counts the UNDO steps.
- All texts on the pages are white. The pictures with text use the font Titillium Web.
- Small buttons have a larger touch area (at least 48 px). Their pictures did not change.
- The function keys: SEQ (with BITS), TUNE, EXPR, FADERS, MATRIX, SETUP. SETUP is on function key 6 (was 5).

### Removed

- COPY BIT, PASTE BIT and CLEAR BIT in column 4 of the SEQ page. They are on the BITS page now.

### Fixed

- Fader 6 did nothing. gestureSeq took its CC 6 for a part of a LinnStrument reply.
- A long DUB stopped with "Memory full" although the memory had room.
- When the recorder could not keep up, the notes of a pass could get lost without a message. Now the recording stops
  and the status shows "Memory full: recording stopped".
- A stop of the MPC during REC could read memory that was already free (not seen on the MPC).
- A second gestureSeq instance that was removed and added again got a new name (for example "gestureSeq 3"), so
  the tracks lost its MIDI port "gestureSeq 2 MIDI Out". Now a new instance takes the lowest free number.
- The removal of gestureSeq during SEND or SEND CONFIG held the MPC for up to about 2 s.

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
