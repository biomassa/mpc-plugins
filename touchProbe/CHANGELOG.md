# Changelog

This file records all notable changes to touchProbe.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.2.0] - 2026-12-05

### Added

- AIM page: 15 targets in the area of the SEQ grid (5 x 3). Each target gets 5 single taps and 2 double taps. An amber ring shows the next target. The text at the top shows the target and the step.
- MULTI page: 4 touch tiles (2 x 2) over one large touch area. A dot shows each finger that a tile tracks.
- Log lines DOWN and UP for the AIM and MULTI pads: position in pixels, distance to the target, time since the previous press, duration and movement.
- The environment variable `TOUCHPROBE_LOG` sets the log path (for tests on a computer). The default is `/tmp/touchprobe.log`.

### Changed

- The INFO page is now the 4th page button, after TOUCH, AIM and MULTI.

## [1.1.0] - 2026-11-21

### Added

- A second touch area (AREA 2) on the TOUCH page, with its own state and press counter, to test two fingers.

## [1.0.0] - 2026-11-21

### Added

- TOUCH page: one large touch area with a dot at the finger, a bar from the press point to the finger, and counters for presses, releases and moves.
- The log `/tmp/touchprobe.log` with each touch value and a time stamp.
