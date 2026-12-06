# seqSwitch

seqSwitch is an instrument plugin for Akai MPC standalone hardware (MPC OS 3.10.1 or later). It switches all instances of scalaSeq, percSeq and gestureSeq (the LinnStrument gesture recorder, not released yet) in the project to the same sequence (1-32). You touch one button on seqSwitch, and all seqs switch together.

**Status:** the seqs do not follow seqSwitch yet. scalaSeq, percSeq and gestureSeq get the part that reads seqSwitch commands in a later version. Until then, FOLLOWING shows NO SEQS FOLLOWING, and a touch changes only the seqSwitch screen.

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## How it works

- The plugin makes no sound.
- You touch a sequence button (1-32). seqSwitch sends a command to all seqs.
- Each seq starts the new sequence at its Range Start.
- Timing sets when the seqs switch:
  - AT ONCE: the seqs switch in their next audio block.
  - NEXT BAR: the seqs switch together at the next bar line.
- When the MPC is stopped, the seqs switch at once, also with NEXT BAR.
- seqSwitch does not use MIDI. The command goes through a small shared memory area in the MPC (`/dev/shm/blackdingus-seqbus`). This is not part of the official SDK host contract.

### The buttons

- Amber: the sequence that the seqs play.
- Blue: the sequence that waits for the next bar line (NEXT BAR only).
- Grey: the other sequences.

### Touches while a switch waits

- Touch the amber button: the waiting switch is cancelled. The seqs continue with the sequence that plays.
- Touch another sequence: it replaces the waiting one. The seqs switch to it at the same bar line.
- The MPC stops while a switch waits: the seqs switch at once.

### Which seqs follow

- All instances of scalaSeq, percSeq and gestureSeq in the project follow seqSwitch.
- A seq keeps its own sequence until the next seqSwitch command. A seq that you add, and a project that you load, do not switch to the sequence that seqSwitch shows.
- You can still switch a seq on its own (its Sequence knob or its notes 60-91; gestureSeq: notes 60-91 on MIDI channel 1). The next seqSwitch command switches it again.
- FOLLOWING shows how many seqs were active in the last second, for example FOLLOWING 3 SEQS.

### Two seqSwitch instances

You can use more than one seqSwitch. The last command wins. Each seqSwitch shows the commands of the others.

## Requirements

- An Akai MPC with MPC OS 3.10.1 or later. Tested in the unit tests and the host simulator only (see the [known issues](knownIssues.md)).
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.
- scalaSeq, percSeq or gestureSeq in a version that follows seqSwitch (not released yet).

## Setup on the MPC

1. Add a plugin track with seqSwitch.
2. Set Timing to AT ONCE or NEXT BAR.
3. Check that FOLLOWING shows the number of your seqs.

## Parameters

| Parameter | Values | Default | What it does |
|---|---|---|---|
| Following | (shows) | | How many seqs follow seqSwitch: NO SEQS FOLLOWING, FOLLOWING 1 SEQ, FOLLOWING n SEQS. |
| Sequence | 1-32 | 1 | The sequence to switch to (the 32 buttons). |
| Timing | AT ONCE, NEXT BAR | NEXT BAR | When the seqs switch. |
| Playing | (shows) 1-32 | | The sequence that the seqs play (amber button). |
| Waiting | (shows) off, on | | On: a switch waits for the next bar line (blue button). |

seqSwitch has no Q-Link assignments.

## Build and test

From the SDK root:

```sh
python3 plugins/seqSwitch/skin/make_skin.py
python3 tools/build.py plugins/seqSwitch
.sdk-tools/host_sim plugins/seqSwitch/build/native/seqswitch.so test   # .dylib on macOS
sh plugins/seqSwitch/tests/run.sh
```

Run `skin/make_skin.py` after each change to the parameters or to `ui.json`. The skin is hand-written: one page with a header and 32 buttons.

The shared memory code is in `common/seq_bus.h`. The seqs use the same file.

## CPU

Not measured on the MPC. seqSwitch reads and writes a few values once per audio block.
