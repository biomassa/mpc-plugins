# driftLoop In

An insert effect for Akai MPC standalone hardware, by blackdingus. It gives live input to driftLoop.

driftLoop is an instrument, and the MPC gives no audio input to instruments. Put driftLoop In on the track that has the live sound (for example an audio track with Monitor set to In). driftLoop In writes the sound into shared memory (a 30 s ring), and driftLoop reads it from there. While a driftLoop runs, driftLoop In is silent: you hear the input through MONITOR on driftLoop's REC page. Without driftLoop, the sound goes through driftLoop In without changes.

Status: 0.1.0 has no controls. driftLoop records from it on its REC page (see driftLoop's README, "Live recording").

## Build

```
python tools/build.py plugins/driftLoopIn
```

With `--define DL_MEASURE=1`, driftLoop In writes a log to `/tmp/dlin-measure.log` once per second (frames, input peak, longest gap between audio calls).

## Technical data

- Stereo in, stereo out. The audio is not changed; it is muted (10 ms fade) while driftLoop reads it.
- Shared memory segment `/driftloop-in-A`: a header and 30 s of stereo float audio at 44.1 kHz (about 10.6 MB). Layout: `../common/live_in.h`.
- No parameters.

## Licence

MIT.
