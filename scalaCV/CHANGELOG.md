# Changelog

This file records all notable changes to scalaCV.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.2.0] - 2026-12-21

### Changed

- The track check (up to 128 paramBridge calls, which can block for about 1 s) has its own thread. It no longer
  delays the CV values.
- The thread that sends the CV values runs only when a note changed or a gate step waits (before: on each audio block
  while a CV track was found).
- Pitch and velocity values go into the paramBridge queue before the gates.
- The titles of the list panels are white (were light grey).
- The text in the pictures uses the font Titillium Web (the font of the MPC labels).
- The plugin tells the MPC its version 1.2.0 (1.1.0 told 1.0.0).

### Fixed

- AUTO with the first CV track at number 33 or higher: a thread ran at full load and sent screen updates to the MPC
  without a stop. Found showed TRACK 32. Now Found shows CV tracks up to number 128.
- When you removed scalaCV or closed the project, a gate that was high stayed high at the jack. Now the gates that
  scalaCV drives go to 0 V.
- When paramBridge's queue was full, a gate step (for example the short low of a retrigger) could be lost. Now a gate
  step is sent again until all its outputs took it.
- When you gave an output another value (for example V1 PITCH in place of V1 VEL), the new value was not sent until
  it changed. Now it is sent at once.
- If paramBridge did not load at the first try, Status showed NO PARAMBRIDGE until the plugin loaded again. Now
  scalaCV tries again at each track check (once per second).
- The sender could read a voice while the audio thread changed it, and send values of two notes for one round.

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
