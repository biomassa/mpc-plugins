# Changelog

This file records all notable changes to driftMod.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.2.0] - 2026-12-11

### Added

- SESSION page (after LFO): 32 sessions. A session holds all LFO and envelope settings and the envelope shapes. The
  targets, the centres and the pad notes are the same in all sessions. The playing session is amber; a session that
  waits for the bar line is blue. A switch keeps the LFOs and envelopes running: only the settings change.
- driftMod follows seqSwitch: a seqSwitch command switches the session together with the seqs (session N = sequence
  N).
- A session button or the SESSION knob (Q-Link 13) switches at the next bar line, and at once while the MPC is
  stopped. SESSION can be automated.
- COPY copies the playing session. PASTE puts the copy into the playing session; CLEAR sets it to the default
  settings. Touch PASTE or CLEAR two times within 3 s. All driftMod instances use the same copy.
- A project from an older version loads its settings into session 1. Sessions 2-32 start at the default settings.
- RUN FREE / PLAY for each LFO (LFO page, top, left of RESET). PLAY: the LFO runs only while the MPC plays. While the
  MPC is stopped, the repeating shapes wait at PHASE and give its value; the random, noise and chaos shapes give 0
  (the target is at its centre). On Play the LFO starts at PHASE.
- RUN FREE / PLAY for envelopes in LOOP mode (ENV page, top right). PLAY: the envelope loops only while the MPC plays.
  While the MPC is stopped, it gives its first point.
- GATE PAD / LATCH / ALWAYS for envelopes in LOOP mode, in the place of SUS POINT. PAD: the envelope loops while you
  hold the pad (as before). LATCH: a hit starts the loop, the next hit stops it. ALWAYS: the envelope loops without a
  pad.

### Changed

- The function keys are ENV, LFO, SESSION, OVERVIEW, SETUP.
- SUS POINT is shown only in SUS mode.
- The PARAM list of a plugin track shows only the parameters that the plugin reports as automatable. Display and setup parameters are not in the list (for example the waveform columns W1-W240 of driftLoop). This needs paramBridge 0.4.1 or later. With an older paramBridge, the list shows all parameters, as before.
- LEARN finds only automatable plugin parameters (paramBridge 0.4.1 or later).
- If a plugin has no automatable parameters, the PARAM list shows "no targets" below [none].
- A slot that already has a parameter that is not automatable keeps it. The slot continues to work and shows the name of the parameter.
- While the ASSIGN panel is open, knob 2 of the panel's Q-Link bank moves the PARAM list by a page (9 rows) per step. Before, it scrolled the TRACK list. Drag the TRACK list to scroll it.
- The pad notes of the LFOs and envelopes (L1-L8 Note, E1-E8 Note) can no longer be automated: 280 parameters can
  be automated (was 296). They are still saved with the project.
- CENTRE is now a fader in each SLOT field of the LFO and ENV pages, under the target. A touch sets the centre at the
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
