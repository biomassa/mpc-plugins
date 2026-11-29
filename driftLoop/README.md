# driftLoop

driftLoop is a free-running looper instrument for Akai MPC standalone hardware (MPC OS 3.10.1 or later), by blackdingus. Its loops do not follow the tempo. It is made for live performance. It is loosely based on the Max patch `oual_qroccss` (Philip Meyer, 2024, after an anonymous 2007 original).

**Status: 0.2.0.** Tested on the MPC One G2, in the unit tests and in the host simulator. The plan for later versions is in `PLAN.md`.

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
- Stretch (per voice): VARI or STRETCH. VARI is the varispeed above: pitch and time change together. STRETCH changes them apart (with the Bungee library):
  - The Speed knob becomes Pitch: -2400 to +2400 cents (as Speed). Snap works the same. The voice keeps its Speed and its Pitch as two values; each mode uses its own.
  - Time: how fast the loop moves through the sample, from 0 (Freeze: the sound stays on one place) to 4x. The centre of the knob is 1x (the original rate). The left half goes from 0 to 1x, the right half from 1x to 4x (2x at three quarters).
  - Direction, Rand Pos, Crossfade and the envelopes work as in VARI.
  - When you change the mode while the voice sounds, the two modes crossfade over 20 ms.
  - Only one STRETCH voice starts in each audio block (2.9 ms). When you hit 4 STRETCH pads together, the second voice starts 2.9 ms later, the fourth 8.7 ms later. One pad alone starts at once. VARI voices are not delayed.

## Effects (per voice)

Each voice has its own effects. The order is: amp envelope and pad attack / release -> Resonator (see below) -> Filter -> Drive -> Crush -> SRR -> AM -> level and pan -> tape delay -> Master.

- Each effect has an On / Off button (RESO, FILTER, DRIVE, CRUSH, SRR, AM, DELAY). Off = no effect and no CPU. A switch fades over 10 ms. All effects are Off in a new instance.
- **Filter** (a saturating state variable filter: the resonance gets thick and compresses when it is loud): Morph (LP at the left, BP at the centre, HP at the right; between them a mix), Cutoff (20 Hz - 20 kHz), Resonance (at the top it self-oscillates: a tone without input), Filt Drive (gain 1-8x into the filter).
- **Drive**: Drive (gain 1-40x), Drive Type (Soft = round clipping, Hard = hard clipping, Fold = wave folding), Drive Tone (tilt around 1 kHz: right = brighter, left = darker, up to 12 dB between highs and lows), Dirt Mix (dry / wet of Drive, Crush, SRR and AM together).
- **Crush**: Crush (16 bit to 1 bit), Dither (noise before the rounding, 0-1 step).
- **SRR**: SRR (the sample rate, 44.1 kHz to 50 Hz), SRR Jitter (each held sample is longer or shorter by a random amount, up to 100 %).
- **AM**: AM Depth, AM Rate (0.1 Hz to 12 kHz, default 12 Hz: slow tremolo to ring-modulator tones), AM Shape (Sine, Square, Random: a new random level each cycle), AM Track (On: the rate follows the voice's speed, or its pitch in STRETCH).
- **Tape delay** (stereo, after the pan): Dly Time (10 ms - 2 s; a change glides in about 0.3 s, so the pitch bends like tape), Dly Feedback (0-110 %; the saturation keeps it from growing without limit), Dly Tone (left = darker repeats, low-pass 18 kHz to 1 kHz; right = thinner repeats, high-pass 20 Hz to 1 kHz), Dly Mix (dry / wet: 100 % = echoes only), Wow (slow pitch drift, 0.4-0.9 Hz, up to +-8 ms), Flutter (fast pitch wobble, 5-9 Hz, up to +-0.6 ms), Saturation (tape-like clipping in the loop), Ping-pong (On: the echoes go left, right, left ...; the first echo is on the voice's side: right of centre starts right, else left), Dly Width (0 % = the echoes in the middle, 100 % = full width; for normal and ping-pong echoes).
- When a voice goes off (its release is done), its effects fade out over 10 ms. A self-oscillating filter stops too. The delay echoes ring out.
- Delay Off: no more input into the delay; the echoes ring out. While Off, the feedback is limited to 90 %, so the echoes always die. Then the delay stops computing.

## Resonator (per voice, FX 1)

From Mutable Instruments Rings (MIT, Emilie Gillet). The voice's sound excites the resonator, like the audio input of Rings. It is the first effect of the voice (before the Filter).

- RESO (button above column 3) switches it On / Off.
- Reso Model: MODAL (60 tuned modes: bells, plates, bars), SYMP (8 sympathetic strings; Structure sets their chord), STRING (one plucked-string model; Structure sets its stiffness / inharmonicity).
- Reso Pitch: C0 to C8, default C3. With the voice's Snap On, it snaps to the degrees of the tuning (degree 0 on C).
- Structure, Brightness, Damping (decay; at the top it rings without end), Position (excitation / pick-up point), Reso Mix (dry / wet).
- STEREO / MONO (button above column 4): STEREO puts the odd modes / strings left and the even ones right; Reso Width sets how wide. MONO mixes them; the same fader is then Reso Bal (Odd / Equal / Even), with its own value.
- The output goes through the limiter of Rings, so the resonance cannot grow without limit.

## Gesture recorder

- Pads 5-8 (the second row; notes G1 Note - G4 Note, default 79, 81, 83, 84) belong to voices 1-4.
- Hold a pad: driftLoop records the movement of that voice's circle (pan and level), its Speed (Pitch in STRETCH) and its Time, for as long as you hold the pad (up to 60 s). A red ring shows the recording.
- Release the pad: the movement plays back in a loop and the circle moves by itself (dashed ring). Touches on that circle are ignored. Speed (or Pitch) and Time are played back only if they changed during the recording.
- Touch the pad two times quickly: the gesture is cleared and the circle follows your finger again.
- The project keeps the gestures.

A project also keeps which voices were playing: after a load, the Latch voices that were on start again (with their Pad Attack). Hold voices stay off.

## Pages

- **PLAY**
  - Header: the focused voice (V1-V4), its sample (touch it to open the sample list), its speed (drag it left or right), and the direction buttons FWD, REV, PING. Reset buttons: in VARI "1x" (right of the speed) glides Speed back to 0 c; in STRETCH "P 1x" (left) glides Pitch back to 0 c and "T 1x" (right) glides Time back to 1x, each over 1 s. Knob moves during the glide are ignored. A button is lit in the voice's colour while its value is already at 1x / 0 c. The header has the focused voice's colour. In STRETCH the speed text shows the pitch and the time, for example `+386.3c  T 0.50x`; the drag changes the pitch.
  - Waveform of the focused voice. Touch near the start or end line and drag to move it. Touch inside the loop and drag to move the whole loop (the length stays). The area outside the loop is dark. A small white square under the waveform moves with the play position (white while the voice plays, grey while it is off).
  - Field: one circle for each voice. Left-right is the pan, up-down is the level like a mixer fader (bottom = silent, middle = -12 dB, top = 0 dB). Drag a circle to move it. A bright circle plays, a dim circle is off. The focused voice has a white ring.
  - The edit focus is the last voice you touched (its pad or its circle).
  - Sample list: a list of the WAV files. Drag it with the finger to scroll. Touch a row to load the file on the focused voice. X closes the list.
- **VOICE**: all settings of the focused voice, in the same places as the Q-Links. The V1-V4 buttons at the top left change the focused voice. Touch the SAMPLE field to open the sample list. The Speed field is called PITCH while the voice is in STRETCH. Stretch has two buttons, VARI and STRETCH. The segment buttons show their words in the pictures.
- Sample List (Q-Link 10): a turn opens the list; while it is open, a turn scrolls it. Touch a row to load the file.
- **AMP ENV**: the amplitude envelope of the focused voice, in its colour, like the MPC's own envelope editor. The V1-V4 buttons at the top left change the focused voice. A small white square under the envelope moves with the envelope position (white while the voice plays, grey while it is off). Touch an empty place to add a point, drag a point to move it, touch a point two times quickly to remove it. The first and the last point move up and down only. Under the envelope: LOOP / FREE and the Rate pads, then controls that you touch to select (Q-Link, data wheel, double tap for the big editor): RATE (LOOP) or TIME (FREE), PAD ATTACK, PAD RELEASE. Q-Links: 1 Rate / Time, 2 Pad Attack, 3 Pad Release, 4 Loop / Free. CLEAR (4th place of the bottom row) resets the shape: flat at 100 % (PAN: flat at the centre); the timing stays.
- **PAN ENV**: the pan envelope of the focused voice, through the centre (bipolar): up = more right, down = more left, added to the voice's pan in the field. Same editing, V1-V4 buttons, square and LOOP / FREE / Rate / Time as AMP ENV. Q-Links: 1 Rate / Time, 4 Loop / Free. For a stereo sample it is off (the page shows STEREO SAMPLE: PAN ENV OFF; you can still edit it).
- **EFFECTS**: the effects of the focused voice, on 3 sub-pages (press EFFECTS again for the next one). FX 1: Filter (Q-Links 1-4: Morph, Cutoff, Resonance, Filt Drive) and Drive (5-8: Drive, Drive Type, Drive Tone, Dirt Mix). FX 2: Crush / SRR (1-4: Crush, Dither, SRR, SRR Jitter) and AM (5-8: AM Depth, AM Rate, AM Shape, AM Track). FX 3: Delay (1-4: Dly Time, Dly Feedback, Dly Tone, Dly Mix; 5-8: Wow, Flutter, Saturation, Ping-pong; 9: Dly Width). The function key shows the name of the open sub-page (FX 1, FX 2, FX 3). The On / Off buttons are above the blocks. The V1-V4 buttons are at the top right.
- **SETUP**: Tuning, Stop Kills, Crossfade, Learn, MIDI Ch (Omni or 1-16), Master, V1 Note - V4 Note, G1 Note - G4 Note.
- A new instance puts the 4 voices side by side in the middle, at the bottom of the field (silent). Drag a voice up to hear it. Stop Kills Off (default): the loops keep running when you press Stop. On: Stop switches every voice off.

## Q-Links on PLAY (MPC numbering: column page x 4 + knob)

| Q-Link | Control |
|---|---|
| 1-4 | Start, Length, Level, Pan |
| 5-8 | Speed (Pitch in STRETCH), Time, Snap, Stretch |
| 9-12 | Rand Pos, Sample List, Pad (Latch / Hold), Re-entry |
| 13-16 | Master, Crossfade, Direction, Zoom |

The Q-Links edit the focused voice. The VOICE page has the same knobs in the same places.

## Samples and tunings

- Samples: any WAV file on the MPC's drives (8 to 32-bit PCM or 32-bit float, mono or stereo, up to 5 minutes). The list panel is a folder browser: the top level lists "driftLoop samples" (the plugin's own Content/Samples), "Internal" (/storage) and every card or USB drive. Touch a folder to open it, ".." to go up, a file to load it on the focused voice. The panel opens in the folder of the voice's file.
- A file loads when you pick it. Voices that use the same file share one copy. A file that no voice uses any more is freed. A file over 5 minutes, or one that cannot be read, is refused (the panel title says why) and the voice keeps its sample.
- The project keeps the path of each voice's file. If the file is not there, the voice shows "(missing) name" and plays nothing.
- The 4 test samples (test1-drone, test2-metal, test3-clicks, test4-swells) are made by `tools/make_test_samples.py` (synthesised, no licence issues).
- Tunings: `.scl` files in `Content/Scales` (12-edo, 22edo, 31-edo, ji_7, as scalaSeq). The default is 12-edo.

## Parameters and automation

Each voice has its own parameters (V1 Start ... V4 Re-entry, V1 Filter On ... V4 Ping-pong). They are saved with the project and can be automated. The parameters without a voice number (Start, Speed ...) show the focused voice on the pages and the Q-Links. They cannot be automated.

## CPU

Measured on the MPC One G2 (2026-11-29): about 6 % of one core with 4 voices (MPC audio threads, with and without driftLoop). A voice that is off computes no audio; only its position moves on (for Ghost re-entry).

STRETCH costs more. Measured on the MPC One G2 (2026-11-29, driftLoop's own code in a test program, 128-frame blocks of 2.9 ms):

| Case | Average | Worst block |
|---|---|---|
| 4 voices STRETCH | 7 % | 10 % |
| 4 voices STRETCH, Pitch +1200 c | 8 % | 10.5 % |
| 4 voices VARI | 0.7 % | 2.2 % |
| 4 STRETCH pads at once (first block) | | 14 % |
| 4 playing voices switched to STRETCH | | 24 % (during the 20 ms fade) |

Effects, measured on the MPC One G2 (2026-11-29, the same kind of test program; every effect On, delay at 2 s):

| Case | Average | Worst block |
|---|---|---|
| 4 voices VARI, effects Off | 0.8 % | 1.3 % |
| 4 voices VARI, all effects On | 3.4 % | 4.1 % |
| 4 voices STRETCH, effects Off | 8.5 % | 10.0 % |
| 4 voices STRETCH, all effects On | 9.7 % | 11.5 % |
| 4 STRETCH pads at once, effects On (first block) | | 13.6 % |
| Voices off, 4 delays ringing | 1.6 % | 2.4 % |

Resonator (Rings), measured on the MPC One G2 (2026-11-29, same test program, 4 voices STRETCH with every other effect On):

| Case | Average | Worst block |
|---|---|---|
| + Reso Modal | 15.1 % | 18.5 % |
| + Reso Sympathetic | 15.5 % | 19.3 % |
| + Reso String | 12.3 % | 15.9 % |
| Pitch +2400 c + Reso Modal | 18.2 % | 21.5 % |

Each STRETCH voice computes its grains in its own block (voice 1 in block 1, voice 2 in block 2 ...), so the 4 voices do not add up in one block. A voice in VARI uses no Bungee work. The test program ran beside the MPC app; the cost inside the MPC app is not measured yet.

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

driftLoop builds with C++20 (the Bungee library needs it). `plugin.json` has a `build` block (C++ standard, include folders, defines, the Bungee source files). This block and the Pitch name need two local changes to the SDK. They are in `tools/sdk-patches/` of this repo. Apply them once, and again after an SDK update:

```sh
sh plugins/tools/sdk-patches/apply.sh      # from sdk/
```

`tests/run.sh` uses the Bungee objects of the native build, so run the build first.

## Installing

Copy the folder `build/blackdingus - VST - driftLoop` into `VST2 Plugins` on the MPC's drive. On the MPC: Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support. After an update, remove the plugin from the track and add it again.

## Credits

driftLoop is inspired by the Max patch `oual_qroccss` from Philip Meyer's Max tutorials ([github.com/pdmeyer/philip-meyer-max-tutorials](https://github.com/pdmeyer/philip-meyer-max-tutorials), YouTube [@p__meyer](https://www.youtube.com/@p__meyer), MIT licence), which updates an original patch by an unknown author (2007). Philip Meyer describes it in the video [Overhauling a 15-year-old Max patch for Oneohtrix Point Never](https://www.youtube.com/watch?v=eOrdwyW28uc). driftLoop is a new implementation; it contains no code from the patch. The Drive, Crush, SRR and AM effects follow the idea of the patch's effects; the filter and the tape delay are new.

The resonator uses code from [Mutable Instruments Rings](https://github.com/pichenettes/eurorack) and [stmlib](https://github.com/pichenettes/stmlib) by Emilie Gillet, MIT licence (`third_party/mi-rings`: the files it needs, the sample rate changed to 44.1 kHz, see its README). The Drive, Crush, SRR and AM effects follow the ideas of the effects in `oual_qroccss`.

STRETCH uses [Bungee](https://github.com/kupix/bungee) (Basic edition) by Parabola Research, MPL-2.0. driftLoop contains the Bungee files that it needs in `third_party/bungee`, without changes, at commit 61f52bf: Bungee itself, parts of [Eigen](https://eigen.tuxfamily.org) (MPL-2.0, built with EIGEN_MPL2_ONLY) and [pffft](https://bitbucket.org/jpommier/pffft) (FFTPACK licence, BSD-like). Their licence files are in that folder.

## Licence

MIT. The test samples are made by the plugin's own script. The files in `third_party/bungee` keep their own licences (MPL-2.0 and the FFTPACK licence) and the files in `third_party/mi-rings` theirs (MIT), see above. The plugin folder has `Content/THIRD-PARTY-NOTICES.txt` with these notices, so every copy of the plugin carries them.
