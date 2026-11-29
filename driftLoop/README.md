# driftLoop

driftLoop is a free-running looper instrument for Akai MPC standalone hardware (MPC OS 3.10.1 or later), by blackdingus. Its loops do not follow the tempo. It is made for live performance. It is loosely based on the Max patch `oual_qroccss` (Philip Meyer, 2024, after an anonymous 2007 original).

**Status: 0.1.0, a barebones player (MVP).** Tested in the unit tests and the host simulator only. Not tested on the MPC yet. The plan for later versions is in `PLAN.md`.

## What it does

- 4 voices. Each voice loops a part of a WAV sample.
- Pads switch voices 1-4 on and off. Each voice has its own note (SETUP: V1 Note - V4 Note, default 72, 74, 76, 77: the notes of pads 1-4 on a plugin track, measured on the MPC One G2). LEARN (SETUP): set it On, then hit 8 pads (or keys): the first 4 become the notes of voices 1-4, the next 4 the gesture pads of voices 1-4, and Learn goes Off. While Learn is On, the pads do not play.
- Pad (per voice): Latch (tap on, tap off) or Hold (the voice sounds while you hold the pad).
- Re-entry (per voice): Ghost (the loop keeps running when the voice is off, so you come back in where it is now) or Restart (the loop starts again from its start, or from its end when reversed).
- Speed: -2400 to +2400 cents (1/4x to 4x). Snap (per voice) pulls the speed to the degrees of the tuning. Speed 0 is the original speed.
- Direction: Fwd, Rev or Ping (ping-pong).
- Rand Pos: at each wrap the start and the end of the loop move by a random amount (start and end separately). 100 % = up to one loop length.
- Crossfade (one setting for all voices, 0-200 ms, default 20 ms): at each wrap the end fades into the next start; at each ping-pong turn the turn is rounded.
- Envelope (per voice): a shape with 2-16 points. LOOP (default): it repeats over each loop pass; Rate (1/8 to 8) sets how many envelope passes fit in one loop pass. FREE: it runs on its own Time per pass (0.05-30 s, default 2 s) and drifts against the loop. A new envelope is flat at 100 %.
- Pad Attack and Pad Release (per voice, 0-10 s, default 0.10 s and 0.50 s): the fade in when a pad switches the voice on and the fade out when it switches it off. The curve is even in loudness.
- The shortest loop is 50 ms.

## Gesture recorder

- Pads 5-8 (the second row; notes G1 Note - G4 Note, default 79, 81, 83, 84) belong to voices 1-4.
- Hold a pad: driftLoop records the movement of that voice's circle (pan and level) and its Speed, for as long as you hold the pad (up to 60 s). A red ring shows the recording.
- Release the pad: the movement plays back in a loop and the circle moves by itself (dashed ring). Touches on that circle are ignored. Speed is played back only if it changed during the recording.
- Touch the pad two times quickly: the gesture is cleared and the circle follows your finger again.
- The project keeps the gestures.

## Pages

- **PLAY**
  - Header: the focused voice (V1-V4), its sample (touch it to open the sample list), its speed (drag it left or right), and the direction buttons FWD, REV, PING. The header has the focused voice's colour.
  - Waveform of the focused voice. Touch near the start or end line and drag to move it. Touch inside the loop and drag to move the whole loop (the length stays). The area outside the loop is dark.
  - Field: one circle for each voice. Left-right is the pan, up-down is the level like a mixer fader (bottom = silent, middle = -12 dB, top = 0 dB). Drag a circle to move it. A bright circle plays, a dim circle is off. The focused voice has a white ring.
  - The edit focus is the last voice you touched (its pad or its circle).
  - Sample list: a list of the WAV files. Drag it with the finger to scroll. Touch a row to load the file on the focused voice. X closes the list.
- **VOICE**: all settings of the focused voice, in the same places as the Q-Links. Touch the SAMPLE field to open the sample list.
- Sample List (Q-Link 10): a turn opens the list; while it is open, a turn scrolls it. Touch a row to load the file.
- **ENV1 - ENV4**: the envelope of each voice, like the MPC's own envelope editor. Touch an empty place to add a point, drag a point to move it, touch a point two times quickly to remove it. The first and the last point move up and down only. A line shows where the envelope is now. Under the envelope: LOOP / FREE and the Rate pads, then controls that you touch to select (Q-Link, data wheel, double tap for the big editor): RATE (LOOP) or TIME (FREE), PAD ATTACK, PAD RELEASE. Q-Links: 1 Rate / Time, 2 Pad Attack, 3 Pad Release, 4 Loop / Free. CLEAR (4th place of the bottom row) resets the shape: flat at 100 % (PAN: flat at the centre); the timing stays.
- **PAN1 - PAN4** (press the ENV key again): the pan envelope of the voice, through the centre (bipolar): up = more right, down = more left, added to the voice's pan in the field. Same editing and LOOP / FREE / Rate / Time as the ENV page. For a stereo sample it is off (the page shows STEREO SAMPLE: PAN ENV OFF; you can still edit it).
- **SETUP**: Tuning, Stop Kills, Crossfade, Learn, MIDI Ch (Omni or 1-16), Master, V1 Note - V4 Note, G1 Note - G4 Note.
- A new instance puts the 4 voices side by side in the middle, at the bottom of the field (silent). Drag a voice up to hear it. Stop Kills Off (default): the loops keep running when you press Stop. On: Stop switches every voice off.

## Q-Links on PLAY (MPC numbering: column page x 4 + knob)

| Q-Link | Control |
|---|---|
| 1-4 | Start, Length, Level, Pan |
| 5-8 | Speed, Snap, Direction, Zoom |
| 9-12 | Rand Pos, Sample List, Pad (Latch / Hold), Re-entry |
| 13-14 | Master, Crossfade |
| 15-16 | free (for later) |

The Q-Links edit the focused voice. The VOICE page has the same knobs in the same places.

## Samples and tunings

- Samples: any WAV file on the MPC's drives (8 to 32-bit PCM or 32-bit float, mono or stereo, up to 5 minutes). The list panel is a folder browser: the top level lists "driftLoop samples" (the plugin's own Content/Samples), "Internal" (/storage) and every card or USB drive. Touch a folder to open it, ".." to go up, a file to load it on the focused voice. The panel opens in the folder of the voice's file.
- A file loads when you pick it. Voices that use the same file share one copy. A file that no voice uses any more is freed. A file over 5 minutes, or one that cannot be read, is refused (the panel title says why) and the voice keeps its sample.
- The project keeps the path of each voice's file. If the file is not there, the voice shows "(missing) name" and plays nothing.
- The 4 test samples (test1-drone, test2-metal, test3-clicks, test4-swells) are made by `tools/make_test_samples.py` (synthesised, no licence issues).
- Tunings: `.scl` files in `Content/Scales` (12-edo, 22edo, 31-edo, ji_7, as scalaSeq). The default is 12-edo.

## Parameters and automation

Each voice has its own parameters (V1 Start ... V4 Re-entry). They are saved with the project and can be automated. The parameters without a voice number (Start, Speed ...) show the focused voice on the pages and the Q-Links. They cannot be automated.

## CPU

Measured on the MPC One G2 (2026-11-29): about 6 % of one core with 4 voices (MPC audio threads, with and without driftLoop). A voice that is off computes no audio; only its position moves on (for Ghost re-entry).

## Build and test

From the SDK root (`sdk/`):

```sh
python3 plugins/driftLoop/tools/make_test_samples.py      # only to make the test samples again
python3 tools/build.py plugins/driftLoop
python3 plugins/driftLoop/skin/make_skin.py
python3 tools/build.py plugins/driftLoop
.sdk-tools/host_sim plugins/driftLoop/build/native/driftloop.dylib test --notes 72,74,76,77 --wav plugins/driftLoop/build/test.wav
sh plugins/driftLoop/tests/run.sh
```

`tools/preview.py` draws an approximate picture of a skin page from a state that `tests/dump_state.cpp` writes.

## Installing

Copy the folder `build/blackdingus - VST - driftLoop` into `VST2 Plugins` on the MPC's drive. On the MPC: Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support. After an update, remove the plugin from the track and add it again.

## Credits

driftLoop is inspired by the Max patch `oual_qroccss` from Philip Meyer's Max tutorials ([github.com/pdmeyer/philip-meyer-max-tutorials](https://github.com/pdmeyer/philip-meyer-max-tutorials), YouTube [@p__meyer](https://www.youtube.com/@p__meyer), MIT licence), which updates an original patch by an unknown author (2007). Philip Meyer describes it in the video [Overhauling a 15-year-old Max patch for Oneohtrix Point Never](https://www.youtube.com/watch?v=eOrdwyW28uc). driftLoop is a new implementation; it contains no code from the patch.

## Licence

MIT. The test samples are made by the plugin's own script.
