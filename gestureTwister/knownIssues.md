# Known issues

## Tested

- Tested on the computer: unit tests (with a test paramBridge and a test Twister port) and the host simulator.
- Measured on the MPC One G2 with the user's Twister: the CC mapping of banks 1-4, the bank messages, the ring and colour messages from an own ALSA client, and that a turn continues from a ring value that the host sent.
- Tested on the MPC One G2 (MPC OS 3.11.0.12): the plugin loads; touches on empty places of the knob panel and the DIVISION list do not reach the controls under them; after you unplug the Twister and plug it in again (gone for about 2.3 s), gestureTwister connects again, the knobs work, and the rings and colours come back.
- Not proven on the MPC:
  - the plugin itself in detail (loops, writes, rings, colours);
  - the skin (cells, the panel, the lists, the DIVISION list, CLEAR ALL LOOPS hold);
  - the CPU of gestureTwister on the MPC with many loops at the same time.

## Limits

- One turn of a list or TARGET Q-Link without a pause moves at most about 64 steps from the middle of its range. Then stop for 1 second and turn again.
- Bank 4 knob 16 has no looper. Its press sends 127 and then 0 on the CC of its turn, so a press moves its target like a turn.
- Bank 4 knob 16 gets no colours from the plugin (it has no press CC).
- gestureTwister expects the Twister mapping in the README. With another mapping, the knobs do not work as described.
- The colours are colour values of the Twister. The colour names in the README are those of the Classic colour map.
- Colour value 0 shows the knob's "off" colour of the Twister settings, not black.
- The MPC app also receives the Twister's messages. A track or a MIDI Learn that listens to the Twister also reacts to them.
- gestureTwister opens an own MIDI output port in the MPC ("gestureTwister"). The MPC lists it. gestureTwister sends nothing to that port; it sends straight to the Twister.
- A loop writes its target at most 100 times per second. Fast gestures play back in small steps. CV Out targets are faster: after every audio block.
- The value that a loop writes replaces the value of the target. When you turn the target's own knob on the MPC, the loop sets it back at its next change.
- paramBridge 0.8.0 and 0.9.0 work only on MPC OS 3.11.0.12 (Gen 2); paramBridge 0.5.0 and older work only on 3.10.1.12. See the known issues of paramBridge.
- On a plugin track without parameter names (the MPC's own plugins), use LEARN. The PARAM list shows "built-in: use LEARN".
- MIDI and audio tracks: use LEARN.
- Targets follow their track by its name (paramBridge 0.8.0 or later). With an older paramBridge, a target on a track that you delete or move keeps the old track number.
- If two tracks swap their names in one step, their targets are not told apart.
- gestureTwister keeps up to 64 track names. When all 64 are in use, a new target takes the place of a track that is gone. The old targets of that track then move the new track.
- A very short USB dropout of the Twister (less than about 2 s) can leave the Twister silent: gestureTwister looks for the Twister every 2 s and does not see the dropout. To fix it, disconnect the Twister for 3 s, then connect it again.
- A recording that is in progress when the project is saved is not saved.
- Track numbers go up to 64. The MPC counts returns, submixes and outputs after the tracks. In a project with more than about 36 tracks, some of them are not in the TRACK list.
- Some effects change their parameters while they run (for example when you load another effect in a slot of vastFX). A target keeps the number of the parameter. It can then control a different parameter and still show the old name. Touch POPULATE and pick the target again.
