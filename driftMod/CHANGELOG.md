# Changelog

This file records all notable changes to driftMod.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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
