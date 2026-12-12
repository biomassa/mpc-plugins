# Changelog

This file records all notable changes to gestureTwister.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-12-11

### Added

- First version. gestureTwister is a gesture looper for the Midi Fighter Twister. It makes no sound.
- 64 knob loopers (4 banks of 16; bank 4 knob 16 has no looper). Hold a knob to record its turns, release it to loop them, tap it to erase the loop.
- The knobs move MPC parameters through paramBridge: plugin parameters, drum pad and program parameters, keygroup parameters and CV outputs.
- MODE per knob: FREE (the hold time) or QUANT (the hold time rounded to a DIVISION, locked to the song position).
- The Twister reads and writes: the plugin reads the Twister directly and sends ring positions and colours back.
- Knob panel Q-Links: MODE, DIVISION, PARAM PAGE (9 rows per step) and PARAM (1 row per step).
- KNOBS page (a 4 x 4 grid that follows the Twister's bank), a knob panel (MODE, DIVISION, CLEAR LOOP, TARGET, LEARN, POPULATE, TRACK and PARAM lists) and a SETUP page (LEARN, CLEAR ALL LOOPS, RESYNC RINGS, status).
- The targets, settings and loops are saved in the project.
- The PARAM list shows only the plugin parameters that the plugin reports as automatable ("no targets" if it has none).
