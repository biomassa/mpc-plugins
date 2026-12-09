# Known issues

## Tested

- Tested only on the computer: unit tests with a test paramBridge, and the host simulator.
- Not tested on the MPC yet. Not proven on the MPC:
  - the skin (the knob names, the "°" sign, the "LFO 3" / "ENV 3" headers, long target names in the slot fields);
  - the TARGET knob steps on drum tracks (A01 to H16, Prog);
  - LEARN with driftMod's own moving screen parameters on the same project;
  - the CPU of driftMod on the MPC, with many targets at the same time. The paramBridge cost was measured with 16 targets; driftMod can have up to 32.

## Limits

- While the ASSIGN panel is open, the knob pop-up of the MPC shows AMOUNT 1 and AMOUNT 2 for the knobs that move TRACK and CENTRE. The value text shows the track position and the centre.
- driftMod sends a value to a target at most once in 10 ms. Fast LFOs (above about 10 Hz) move a target in steps.
- A target that is on the screen costs the MPC's screen about 0.17 ms for each change (measured). Many visible targets that move all the time make the screen slower.
- The value that driftMod sends replaces the value of the target. When you turn the target's own knob, driftMod sets it back at its next change. Use CENTRE to move the centre.
- paramBridge works only on MPC OS 3.10.1.12 (Gen 2). See the known issues of paramBridge.
- On a plugin track without parameter names (the MPC's own plugins), use LEARN. The PARAM list shows "built-in: use LEARN".
- Keygroup, CV, MIDI and audio tracks: only LEARN, no list of parameters.
- A target on a track that you delete or move: the slot keeps the old track number.
- A pad hit flashes on the MPC; while a pad is held, and 0.4 s after you release it, driftMod paints all 16 pads every 30 ms.
