# Changelog

This file records all notable changes to driftMod.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.5.0] - 2026-12-29

### Added

- CV outputs in the PARAM list: on a CV track, PARAM shows CV Out 1 to CV Out 8. The two outputs of a socket are together:
  1 and 5, 2 and 6, 3 and 7, 4 and 8. LEARN still works. A learned parameter that is not a CV output has its own row
  after the outputs.

### Changed

- A CV Out target gets a new value after every audio block (about 340 times a second), not every 10 ms, and for changes
  of 1 mV or more. LFOs, envelopes and MSEGs move the CV outputs in smaller steps. Other targets do not change.

## [0.4.0] - 2026-12-26

### Added

- Insert effects can be targets. Pick a track, then turn TARGET past Prog: Insert 1 to Insert 4 with the name of the
  effect. Empty inserts are skipped. PARAM shows the parameters that can be automated, also for the MPC's own effects.
- Returns, submixes and outputs are in the TRACK list, after the tracks, if they have an insert effect.
- LEARN also finds a control that you move on an insert effect.
- If a different effect is in the insert, the plugin sends nothing and shows "? <effect>". The target works again when
  the effect is back in that insert.
- This needs paramBridge 0.9.0.

## [0.3.2] - 2026-12-22

### Fixed

- MATRIX page: the Q-Link that steps the TARGET of a row could step in the wrong direction when you turned back, and
  could miss slow clicks. Now one click is one step.
- A fast turn of a Q-Link could lose clicks on controls with steps (for example SHAPE, SYNC and SOURCE).
- The TRACK list did not scroll past the picked track. Now it stays where you put it. It shows the picked track when the
  panel opens and when you pick another track.
- A touch on a knob or a fader of the LFO, ENV and MSEG pages, or on a cell of the MATRIX page, did not move the Q-Link
  frame to its row.

## [0.3.1] - 2026-12-22

### Fixed

- A Q-Link on the LFO, ENV and MSEG pages and on the MATRIX rows counted the clicks of a turn two times. A turn up and
  the same turn down did not come back to the start value. driftMod now counts each click one time, as the MPC sends it.

## [0.3.0] - 2026-12-21

### Added

- MATRIX page (function key 5, in the place of OVERVIEW): 32 rows on 8 pages of 4 rows, as the Mod Matrix page of the
  MPC (Track Edit). Each row has SOURCE, AMT, TARGET, DIR, MIN, MAX, VIA SOURCE, AMT (of VIA), SHAPER and AMT (of
  SHAPER). The buttons 1-8 at the top select the page.
- SOURCE and VIA SOURCE: None, MSEG 1-8, ENV 1-4, LFO 1-4. SHAPER: Linear, Square, Cubic, Inv Square, Inv Cubic,
  Square Root, Cube Root, Sine, Double Sine, Quantize 0025, Quantize 0050, Quantize 0075, Quantize 2550, Quantize 5075.
- One touch on SOURCE, VIA SOURCE or SHAPER opens a list at the left of the page: the groups MSEGS, ENVELOPES and
  LFOS, a tick at the current choice, a back arrow in a group. Touch a choice to pick it. A touch outside the list
  closes it.
- One touch on TARGET opens the TARGET panel of the row ("MOD n TARGET").
- MIN and MAX: drag the number up (more) or down (less). DIR: a touch switches between unipolar (arrow) and bipolar
  (+/-). The AMT knobs: drag, or touch two times quickly (or push Enter) for the knob pop-up.
- The page numbers 1-8 and a strip at the left of each row show which rows are used (a SOURCE or a TARGET): orange =
  used, green = empty.
- MATRIX Q-Links: each shown row is a bank (the top row is bank 1): SOURCE, AMT, TARGET, VIA AMT. The TARGET knob
  moves the row's target to the next or the previous parameter of its PARAM list.
- The maths of a row are as measured on the Mod Matrix of the MPC: first SHAPER and its AMT, then DIR, then MIN and
  MAX, then AMT and VIA SOURCE with its AMT.
- Row list on the LFO, ENV and MSEG pages, below the controls: the heading MATRIX, + ADD and the rows whose SOURCE is
  the shown modulator ("MOD n", the target and AMT). 2 rows show at a time: drag the list to see the others. Touch a
  row to open its TARGET panel.
- + ADD opens the TARGET panel for a new row. driftMod makes the row when you pick a parameter: the first free row,
  with the shown modulator as SOURCE. If all 32 rows are used, the panel shows "MATRIX full (32 rows)".
- TARGET panel: a CENTRE knob (shown while the row has a target), and the text "around CENTRE" next to the title.
- While the TARGET panel is open, knobs 1-4 of a Q-Link bank move TRACK, PARAM, TARGET and LAYER. On the LFO, ENV and
  MSEG pages this is each bank of the page; on the MATRIX page it is the row's bank.
- Search in the PARAM list: touch the SEARCH field right of the PARAM heading. A keyboard opens (letters, 123 / ABC
  for the digits, DEL, SPACE, CLEAR). The PARAM list shows only the parameters whose name contains the text (any
  case). DONE closes the keyboard and keeps the text. X closes the panel and clears the text. "no match": no
  parameter name contains the text.
- LAYER knob under the TRACK list (drum and keygroup tracks, while TARGET is a pad or a keygroup): Pad or Keygroup,
  Layer 1-8, All Layers. The PARAM list follows LAYER. All Layers writes the parameter on all 8 layers. This needs
  paramBridge 0.7.0 or later.
- Keygroup tracks: TARGET selects Prog or KG 1-128, and the PARAM list shows the parameters (paramBridge 0.7.0 or
  later). Before, keygroup tracks needed LEARN.
- With paramBridge 0.8.0 or later, a target follows its track when you add, delete or move tracks, and when you rename
  the track. If no track has the name of the target's track, the target shows "? " and the name (for example
  "? Drum 001") and driftMod sends nothing to it. The target works again when a track with that name comes back.
- The TRACK list shows the new track numbers by itself when the track list of the project changes.
- BITS page: a bit tile flashes for 1 s after a paste (green) or a clear (red).

### Changed

- ONE in the place of 1-SHOT (MODE on the ENV and MSEG pages).
- The LFOs, envelopes and MSEGs move the targets through the MATRIX rows (they were 2 slots per modulator). A
  modulator gives its rows 0-100 %: a BIPOLAR modulator gives 0 % at -100 %, 50 % at its centre line and 100 % at
  +100 %. The DIR of the row decides if the row moves the target in one direction (unipolar) or in two directions
  (bipolar).
- The rows on one target add their results to the CENTRE of the target. The sum stays in the range of the target.
- BITS page: PASTE and CLEAR are modes. A touch on PASTE or CLEAR switches the mode on (lit) and the other mode off. A
  second touch switches it off. While PASTE is on, a touch on a bit button puts the copy into that bit. While CLEAR is
  on, a touch on a bit button sets that bit to the default settings. The bit does not become the playing bit. A
  paste or clear of the playing bit changes its settings at once. Before, PASTE and CLEAR needed two touches within
  3 s and changed only the playing bit.
- The TRACK list shows 4 rows. The LAYER knob is under it.
- driftMod sends the values to paramBridge on its own thread. The targets continue to move while POPULATE or a long
  PARAM list is made.
- driftMod sends a new value only when it changes by 1/1000 of the target's range or more. 0 % and 100 % always go out.
- With paramBridge 0.8.0 or later, the PARAM lists of drum pads, keygroups and programs show only the parameters that
  paramBridge permits for that kind of target. With an older paramBridge, the lists are as before.
- While a finger is on the MSEG editor or on the envelope shape (ENV page), the curve is not shown. The marks and the
  points follow the finger. The curve comes back when you lift the finger. Before, a drag made the MPC screen slow.
- The Q-Links of the ENV, LFO and MSEG pages and of the MATRIX rows step a choice by one value for each turn step. They
  always work in both directions.
- 209 parameters can be automated (was 241): the AMOUNT 1 and AMOUNT 2 parameters are removed.
- The texts in the pictures use the Titillium Web font. The grey texts are now white.
- Small buttons react to a touch in an area of 48 px or more around them.

### Removed

- The SLOT fields on the LFO, ENV and MSEG pages: ASSIGN, AMOUNT 1 and AMOUNT 2, and the CENTRE faders. The row
  list and the MATRIX page replace them. The CENTRE knob is in the TARGET panel.
- The OVERVIEW page. The MATRIX page is in its place.

### Fixed

- When the queue of paramBridge was full, a value could be lost, for example the last value of an envelope. The
  target then kept a wrong value. driftMod now sends the value again.
- With RESET on, a tempo change while the MPC played (for example from tempoDrift) could start an LFO again at PHASE
  although the loop of the MPC did not go back.
- A seqSwitch command for the next bar line did not occur when that bar line was the end of the MPC's loop: driftMod
  waited while the loop played.
- A seqSwitch command for the next bar line could come early or late while the tempo changed.

## [0.2.0] - 2026-12-14

### Added

- MSEG page (function key 3): 8 MSEGs (multi-segment modulators). An MSEG is an envelope whose shape is a curve of up
  to 16 marks. Each mark has a value and a shape (JUMP, LIN, EXP, LOG) that tells how the value arrives at the mark.
- MSEG page: the buttons 1-8, BIPOLAR / UNIPOLAR, CLEAR, EDIT, DELETE and SNAP (OFF, 1/4, 1/8, 1/16, 1/32) at the top;
  the editor (touch to add or select a mark, drag to move it); row A TIME, MODE, SYNC, SUS or GATE, VEL, RUN, or with
  EDIT on VALUE, SHAPE, POSITION and MARK of the selected mark; row B the 2 slots with AMOUNT 1 and 2.
- VALUE moves 0.1 % for each Q-Link click, 1 % when you turn fast. UNIPOLAR: 0 % to 100 % from the left end of the
  knob. BIPOLAR: -100 % to +100 % from the centre. POSITION moves the mark 0.1 % of the pass for each click, 1 % fast,
  and stops on each SNAP grid line.
- BITS page (after MSEG): 32 bits. A bit holds all LFO, envelope and MSEG settings, the envelope shapes and the MSEG
  marks. The targets, the centres and the pad notes are the same in all bits. The playing bit is amber; a bit that
  waits for the bar line is blue. A switch keeps the modulators running: only the settings change.
- driftMod follows seqSwitch: a seqSwitch command switches the bit together with the seqs (the same bit number).
- A bit button or the BIT knob (Q-Link 13) switches at the next bar line, and at once while the MPC is
  stopped. BIT can be automated.
- COPY copies the playing bit. PASTE puts the copy into the playing bit; CLEAR sets it to the default
  settings. Touch PASTE or CLEAR two times within 3 s. All driftMod instances use the same copy.
- RUN FREE / PLAY for each LFO (LFO page, top, left of RESET). PLAY: the LFO runs only while the MPC plays. While the
  MPC is stopped, it gives 0 (the target is at its centre). The repeating shapes wait at PHASE and start there on
  Play; the random, noise and chaos shapes continue on Play.
- RUN FREE / PLAY for envelopes and MSEGs in LOOP mode. PLAY: the envelope loops only while the MPC plays. While the MPC
  is stopped, it gives 0.
- GATE PAD / LATCH / ALWAYS for envelopes and MSEGs in LOOP mode, in the place of SUS POINT. PAD: the envelope loops
  while you hold the pad (as before). LATCH: a hit starts the loop, the next hit stops it. ALWAYS: the envelope loops
  without a pad.

### Changed

- 4 LFOs, 4 drawn envelopes and 8 MSEGs (were 8 LFOs and 8 envelopes). The LFO and ENV pages have the buttons 1-4.
- Pads 1-8 start MSEGs 1-8, pads 9-12 envelopes 1-4, pads 13-16 open LFOs 1-4. The SETUP notes and LEARN go in this
  order: M1-M8, E1-E4, L1-L4. Pads 1-8 are lime while their MSEG runs.
- OVERVIEW: M1-M8 on the left, E1-E4 and L1-L4 on the right.
- AMOUNT 100 % with a BIPOLAR modulator moves the target by half its range in each direction (was the full range).
  With a UNIPOLAR modulator it is the full range, as before.
- The function keys are ENV, LFO, MSEG, BITS, OVERVIEW, SETUP.
- SUS POINT is shown only in SUS mode.
- A project that was saved with 0.1.0 does not load its settings (the parameters changed).
- The PARAM list of a plugin track shows only the parameters that the plugin reports as automatable. Display and setup parameters are not in the list (for example the waveform columns W1-W240 of driftLoop). This needs paramBridge 0.4.1 or later. With an older paramBridge, the list shows all parameters, as before.
- LEARN finds only automatable plugin parameters (paramBridge 0.4.1 or later).
- If a plugin has no automatable parameters, the PARAM list shows "no targets" below [none].
- A slot that already has a parameter that is not automatable keeps it. The slot continues to work and shows the name of the parameter.
- While the ASSIGN panel is open, knob 2 of the panel's Q-Link bank moves the PARAM list by a page (9 rows) per step. Before, it scrolled the TRACK list. Drag the TRACK list to scroll it.
- The pad notes of the modulators can no longer be automated: 241 parameters can be automated. They are still saved
  with the project.
- CENTRE is now a fader in each SLOT field of the LFO, ENV and MSEG pages, under the target. A touch sets the centre at the
  finger. A dim band shows how far the slot's AMOUNT moves the target. The text shows the value as the target shows it.
  The ASSIGN panel has no CENTRE knob now, and Q-Link knob 4 does nothing while the panel is open.
- The SLOT field shows the target on one line.

## [0.1.0] - 2026-12-10

### Added

- First version. driftMod has 8 LFOs and 8 drawn envelopes that move MPC parameters through paramBridge. It makes no sound.
- Pads 1-8 (or their notes) start envelopes 1-8. Pads 9-16 (or their notes) open the gates of LFOs 1-8. The notes can be changed (SETUP), also with LEARN.
- 2 slots per modulator: a target and an AMOUNT (-100 % to +100 %). Targets: drum pad and program parameters, keygroup parameters (with Layer 1-8 and All Layers), plugin parameters and CV outputs. Assign with the TRACK and PARAM lists or with LEARN.
- One centre per target: read from the target when you assign it, changeable with CENTRE. Several slots on one target add their modulation.
- LFOs: 19 shapes (7 from driftLoop, and Perlin, Fractal, Drift, Lorenz, Roessler, Logistic, Turing, Henon, Exp Ramp, Shark, Bounce, Stepped), a control for each shape, RATE or a tempo division, PHASE, BIPOLAR / UNIPOLAR, RESET, GATE (PAD, LATCH, ALWAYS) with ONSET and RELEASE, RESTART, VEL.
- Envelopes: a drawn shape with 2-16 points, MODE 1-SHOT, SUS (with SUS POINT) or LOOP, TIME or a tempo division, UNIPOLAR / BIPOLAR, CLEAR, VEL.
- Pages ENV, LFO, OVERVIEW and SETUP, and an ASSIGN panel.
- Pad colours: envelopes amber while they run, LFOs cyan while their gate is open.
