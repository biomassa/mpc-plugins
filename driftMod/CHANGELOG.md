# Changelog

This file records all notable changes to driftMod.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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
