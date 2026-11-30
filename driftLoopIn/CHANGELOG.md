# Changelog

This file records all notable changes to driftLoop In.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-12-01

### Added

- Silent while driftLoop runs (driftLoop marks the shared memory as read every audio block; the mute fades over 10 ms). driftLoop's MONITOR plays the input then. Without driftLoop, the audio passes through unchanged. Shared memory layout version 2 (driftLoop and driftLoop In must both be this version).
- First version: the audio is written into the shared memory segment `/driftloop-in-A` (30 s stereo ring), where driftLoop records it on its REC page. No controls.
