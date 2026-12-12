# Known issues

## Tested

- Tested on the computer: unit tests (with a test paramBridge and a test Twister port) and the host simulator.
- Measured on the MPC One G2 with the user's Twister: the CC mapping of banks 1-4, the bank messages, the ring and colour messages from an own ALSA client, and that a turn continues from a ring value that the host sent.
- Not tested on the MPC yet. Not proven on the MPC:
  - the plugin itself (input, loops, writes, rings, colours);
  - the skin (cells, the panel, the lists, the DIVISION list, CLEAR ALL LOOPS hold);
  - the CPU of gestureTwister on the MPC with many loops at the same time.

## Limits

- Bank 4 knob 16 has no looper. Its press sends 127 and then 0 on the CC of its turn, so a press moves its target like a turn.
- Bank 4 knob 16 gets no colours from the plugin (it has no press CC).
- gestureTwister expects the Twister mapping in the README. With another mapping, the knobs do not work as described.
- The colours are colour values of the Twister. The colour names in the README are those of the Classic colour map.
- Colour value 0 shows the knob's "off" colour of the Twister settings, not black.
- The MPC app also receives the Twister's messages. A track or a MIDI Learn that listens to the Twister also reacts to them.
- gestureTwister opens an own MIDI output port in the MPC ("gestureTwister"). The MPC lists it. gestureTwister sends nothing to that port; it sends straight to the Twister.
- A loop writes its target at most 100 times per second. Fast gestures play back in small steps.
- The value that a loop writes replaces the value of the target. When you turn the target's own knob on the MPC, the loop sets it back at its next change.
- paramBridge works only on MPC OS 3.10.1.12 (Gen 2). See the known issues of paramBridge.
- On a plugin track without parameter names (the MPC's own plugins), use LEARN. The PARAM list shows "built-in: use LEARN".
- Drum pads, keygroup, CV, MIDI and audio tracks: use LEARN.
- A target on a track that you delete or move: the knob keeps the old track number.
- A recording that is in progress when the project is saved is not saved.
