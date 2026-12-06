# Changelog

This file records all notable changes to gestureSeq.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- seqSwitch: gestureSeq follows the commands of the seqSwitch plugin (a shared memory area, `/dev/shm/blackdingus-seqbus`). A command acts as a sequence note: while the MPC is stopped it selects the sequence; while the MPC plays it starts the sequence at its Range Start at the time of the command. The sequence notes 60-91 work as before.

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
