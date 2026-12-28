# Known issues

## Tested

- Tested on the computer: unit tests with a test paramBridge, and the host simulator. Tested on the MPC One G2: an LFO on insert effects (AIR Delay, vastFX) and on a return, LEARN on an insert effect, and a removed or replaced effect.
- Not proven on the MPC:
  - the skin (the knob names, the "°" sign, the "LFO 3" / "ENV 3" headers, long target names in the slot fields);
  - the TARGET knob steps on drum tracks (A01 to H16, Prog);
  - LEARN with driftMod's own moving screen parameters on the same project;
  - the CPU of driftMod on the MPC, with many targets at the same time. The paramBridge cost was measured with 16 targets; driftMod can have up to 32.

## Limits

- One turn of a list or TARGET Q-Link without a pause moves at most about 64 steps from the middle of its range. Then stop for 1 second and turn again.
- A switch changes about 300 parameters. The sound changes at once; driftMod reports the new values to the MPC within about 0.5 s.
- A switch can come up to 10 ms after the bar line.
- Not known: does the MPC record a bit switch as automation while it records automation? Not tested on the MPC.
- The copy is lost when the MPC app restarts.
- While the TARGET panel is open, knobs 1-4 of a bank move TRACK, PARAM, TARGET and LAYER, but the knob pop-up of the MPC shows the names of the knobs of the page (for example SOURCE, AMT and VIA AMT on the MATRIX page). Not checked on the MPC.
- Not known: does the CENTRE knob in the TARGET panel follow the finger without delay on the MPC? Each change reads the target's value text through paramBridge.
- driftMod sends a value to a target at most once in 10 ms. Fast LFOs (above about 10 Hz) move a target in steps. CV Out targets are faster: see the next line.
- The CV outputs change about 344 times a second (at an audio buffer of 128 samples), without smoothing. Fast and deep modulation has steps that you can hear: a 7 Hz sine from 0 to 5 V moves about 0.3 V in one step. A slew limiter or a low-pass filter after the jack makes it smoother.
- CV outputs: the size and the evenness of the steps at the jack are not measured. The number of updates is.
- A target that is on the screen costs the MPC's screen about 0.17 ms for each change (measured). Many visible targets that move all the time make the screen slower.
- The value that driftMod sends replaces the value of the target. When you turn the target's own knob, driftMod sets it back at its next change. Use CENTRE to move the centre.
- paramBridge works only on MPC OS 3.11.0.12 (Gen 2). See the known issues of paramBridge.
- On a plugin track without parameter names (the MPC's own plugins), use LEARN. The PARAM list shows "built-in: use LEARN".
- MIDI and audio tracks: only LEARN, no list of parameters. The PARAM list shows the learned parameter or "use LEARN". Keygroup tracks have PARAM lists (paramBridge 0.7.0 or later).
- With paramBridge older than 0.8.0, a target on a track that you delete or move keeps the old track number. With paramBridge 0.8.0 or later, the target follows its track (see the README).
- A pad hit flashes on the MPC; while a pad is held, and 0.4 s after you release it, driftMod paints all 16 pads every 30 ms.
- Not known: what the MPC does with automation recorded before 0.2.0 on a parameter that can no longer be
  automated. Not tested on the MPC.
- A project that was saved with 0.1.0 does not load its settings: the parameters changed in 0.2.0 (4 LFOs, 4
  envelopes, 8 MSEGs).
- Not measured on the MPC: the pad colour of the MSEGs (lime). The amber and cyan colours were measured.
- When you remove driftMod from a track, the MPC can wait up to about 2 s: driftMod first lets a paramBridge call that
  is in progress come to its end.
- MSEG page: the texts in row A are 30 px high in cells 203 px wide. A long value (for example POSITION 100.0 %) may
  not fit. Not seen on the MPC yet.
- Track numbers go up to 64. The MPC counts returns, submixes and outputs after the tracks. In a project with more than about 36 tracks, some of them are not in the TRACK list.
- Some effects change their parameters while they run (for example when you load another effect in a slot of vastFX). A target keeps the number of the parameter. It can then control a different parameter and still show the old name. Touch POPULATE and pick the target again.
- On the LFO, ENV and MSEG pages, the text of a MATRIX row has at most 31 characters. The end of a long target name is cut off.
