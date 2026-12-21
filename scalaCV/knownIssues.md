# Known issues

## Tested on the MPC

- Tested on the MPC One G2 with scalaSeq (22edo, Bend ±24, Curve Sym), paramBridge 0.3.6, Voices MONO and Gate -> Vel OFF. The values of CV Out 1 (pitch) were exactly on the 22edo steps. The gate went low for each retrigger. The jacks worked.
- Not tested on the MPC: Voices CHAN, Gate -> Vel LIN, LOG and EXP, the Velocity outputs, percSeq and Scala Retuner as the source.
- CPU on the MPC is not measured. Host simulator (desktop): 0.00 % per block.

## Limits

- scalaCV ignores the sustain pedal (CC 64).
- scalaCV sends a pitch change only when it is 1 mV or more (about 1.2 cents at 1 V per octave). Thus the pitch at the jack can be up to about 1.2 cents away from the tuning.
- paramBridge 0.8.0 works only on MPC OS 3.11.0.12. See the known issues of paramBridge.
- Two scalaCV instances can write to the same outputs of the same CV track. The last value wins. scalaCV does not warn about this.
- The source must use the same bend range up and down (see "Settings of the source" in the README). With the OPx-4 curve of the source, the pitch is not correct.
- The CV outputs change once for each audio block (2.9 ms at 128 frames). A retrigger and the shortest gate are one block long.
- Found and Status show changes after up to 1 second.
- After an app restart paramBridge can need up to about 6 seconds to find the tracks. Until then Status shows NO CV TRACK.
- Not known: what the MPC does with automation recorded before 1.1.0 on a parameter that can no longer be
  automated. Not tested on the MPC.
