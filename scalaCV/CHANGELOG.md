# Changelog

This file records all notable changes to scalaCV.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.1.0] - 2026-12-12

### Changed

- Fewer parameters can be automated: 13 (was 16). Only the controls that change the sound or the playback are in the
  MPC's automation list. The screen parameters (markers, touch areas, buttons, lists and texts) are no longer in the
  list. All parameters are still saved with the project.
  The list is in the README (Parameters and automation).

## [1.0.0] - 2026-12-05

### Added

- First version. scalaCV changes MIDI notes and pitch bend into pitch, gate and velocity values on the CV outputs of the MPC, through paramBridge and a CV track.
- 8 outputs, CV 1 to CV 8. Each output takes OFF or the pitch, gate or velocity of voice 1-4.
- Voices: MONO (one voice from all MIDI channels) or CHAN (MIDI channels 1-4 play voices 1-4).
- Pitch: 1 V per octave above Base Note, with the pitch bend added (Bend Range ±1 to ±48 semitones). Range 0 V to 5 V.
- Gate with retrigger: a new note while another note is held sets the gate low for one audio block.
- Gate -> Vel: OFF, LIN, LOG or EXP. The gate level follows the velocity; the curve also sets the Velocity outputs.
- CV Track: AUTO (the first CV track) or track 1-32. Found and Status show the CV track and the state.
- One page, CV, with lists for the outputs and the CV track. The Q-Link groups are rows.
