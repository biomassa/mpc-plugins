# driftLoop: user guide

driftLoop is a looper instrument for Akai MPC standalone hardware. It has 4 voices. Each voice plays a loop from a WAV file. The loops do not follow the MPC tempo.

For the technical data, see the [README](driftLoop/README.md). For the known problems, see [knownIssues.md](driftLoop/knownIssues.md).

## Features

- 4 voices. The pads start and stop the voices.
- Start and Length of each loop. Set them on the waveform or with the Q-Links.
- Speed: 1/4x to 4x (-2400 to +2400 cents). The left part of the knob slows down to 0 (stop). Snap sets the speed to the degrees of a Scala tuning.
- Stretch for each voice: VARI (speed changes pitch and time together) or STRETCH (Pitch and Time are separate).
- Direction: forward, reverse or ping-pong.
- Rand Pos: at each loop pass, the start and the end move by a random value.
- A field with one circle for each voice. The horizontal position is the pan. The vertical position is the level.
- A level envelope and a pan envelope for each voice. Each envelope has 2-16 points.
- Pad Attack and Pad Release for each voice: 0-10 s.
- Crossfade at the loop ends and at the ping-pong turns: 0-200 ms.
- Effects for each voice: resonator (from Mutable Instruments Rings), filter, drive, crush, sample-rate reduction, AM, granular (from Mutable Instruments Beads) and a tape delay.
- MOD: 2 LFOs and 2 drawn envelopes for each voice, each with 4 destinations.
- Gesture recorder on pads 5-8.
- WAV files from all drives of the MPC. Maximum length: 5 minutes.
- A project keeps the settings, the gestures and which voices play.

## Requirements

- Akai MPC with MPC OS 3.10.1 or later. driftLoop does not operate in the MPC desktop software.
- Preferences → Enhancements (Beta): set Enable Enhancements and External Plugin Support to on.
- Put the plugin folder in `VST2 Plugins` on the internal storage. On the MPC One G2, the SD card cannot load plugins.

## Set up

1. Add driftLoop to a plugin track (External Plugins).
2. Drag a circle up. At the bottom of the field, the level of a voice is zero.
3. Push pads 1-4 to start and stop voices 1-4.
4. If a pad does not operate, use LEARN (push SETUP again for the LEARN page).

After an update, remove driftLoop from the track. Then add it again.

## Pads

- Pads 1-4 control voices 1-4.
- Pad (VOICE page): Latch = push to start, push again to stop. Hold = the voice plays while you hold the pad.
- Re-entry (VOICE page): Ghost = the loop position continues while the voice is off. Restart = the loop starts again from its start.
- Pads 5-8 are the gesture pads of voices 1-4.
- Default notes: 72, 74, 76, 77 (pads 1-4) and 79, 81, 83, 84 (pads 5-8). These are the pad notes of a plugin track on the MPC One G2.
- LEARN (push SETUP again): tap LEARN. Push 16 pads. The first 4 pads become the voice pads, the next 4 the gesture pads, the next 4 the envelope trigger pads (row 3), the last 4 the REC pads (row 4).
- Stop Kills (SETUP page): Off = the loops continue when you push Stop. On = Stop stops all voices.
- When you load a project, the Latch voices that played when you saved it start again. Hold voices stay off.

## Pages

| Page | Function |
|---|---|
| PLAY | Header, waveform and field. Push PLAY again for REC: live recording of the focused voice. |
| VOICE | All settings of the focused voice. The positions are the same as the Q-Link positions. |
| ENV | Two sub-pages. AMP ENV: level envelope of the focused voice. PAN ENV: pan envelope of the focused voice. Push the button again for the next sub-page. |
| MOD | Four sub-pages: LFO 1, LFO 2, ENV 1, ENV 2 of the focused voice. |
| EFFECTS | The effects of the focused voice, on 4 sub-pages: FX 1, FX 2, FX 3, FX 4. Push the button again for the next sub-page. The button shows the name of the open sub-page. |
| SETUP | Two sub-pages. SETUP: Tuning, MIDI Ch, Master, Crossfade, Stop Kills. LEARN: the LEARN button and the notes of the 16 pads. |

The focused voice is the last voice that you touched (pad, circle or V1-V4 button). The pages and the Q-Links show the focused voice. The V1-V4 buttons on the VOICE, AMP ENV, PAN ENV and EFFECTS pages change the focused voice.

## PLAY page

- Header: voice number, sample name, speed, and the buttons FWD, REV, PING.
- Touch the sample name to open the sample list.
- Drag the speed value left or right to change the speed (the pitch in STRETCH).
- Reset buttons: in VARI, "1x" (right of the speed) brings Speed back to 0 cents. In STRETCH, "P 1x" (left) brings Pitch back to 0 cents and "T 1x" (right) brings Time back to 1x. The value glides back in 1 s. A button is lit in the voice colour when its value is at 1x.
- Waveform: the sample of the focused voice.
- Touch the start line or the end line, then drag it.
- Touch the area between the lines, then drag to move the loop. The length does not change.
- The small square under the waveform shows the play position. It is white when the voice plays. It is grey when the voice is off.
- Field: drag a circle. Left-right sets the pan. Up-down sets the level: bottom = no sound, middle = -12 dB, top = 0 dB.
- A bright circle plays. A dim circle is off. The white ring shows the focused voice.

## Stretch

- Stretch (VOICE page) has two buttons: VARI and STRETCH.
- VARI: Speed changes the pitch and the time together, as a tape.
- STRETCH: the Speed knob becomes Pitch (-2400 to +2400 cents). Time sets how fast the loop moves: 0 = Freeze, centre = 1x, right end = 4x.
- When you change the mode while the voice plays, the two modes crossfade.

## Samples

- The sample list shows folders and WAV files.
- Top level: "driftLoop samples" (the 4 test files of the plugin), "Internal" (internal storage), and each card or USB drive.
- Touch a folder to open it. Touch ".." to go up.
- Touch a file to load it on the focused voice.
- Drag the list with a finger, or turn Q-Link 10.
- Files longer than 5 minutes are refused. The voice keeps its sample.
- The project keeps the path of each file. If the file is not there, the voice shows "(missing)".

## Envelopes

- AMP ENV and PAN ENV show the envelope of the focused voice in its colour.
- Touch an empty area to add a point.
- Drag a point to move it.
- Touch a point two times quickly to remove it.
- The first point and the last point move only up and down.
- LOOP: the envelope repeats with the loop. The buttons 1/8 to 8 set the number of envelope passes in one loop pass.
- FREE: the envelope uses its own Time (0.05-30 s).
- PAN ENV: the centre line is the pan of the circle. Up = more right. Down = more left.
- For a stereo sample, the pan envelope is off.
- CLEAR resets the shape. AMP ENV: flat at 100 %. PAN ENV: flat at the centre.
- PAD ATTACK: fade-in time when a pad starts the voice.
- PAD RELEASE: fade-out time when a pad stops the voice.
- The small square under the envelope shows the envelope position.

## Effects

Each voice has its own effects. The order is: resonator, filter, drive, crush, SRR, AM, Beads, level and pan, tape delay.

- Each effect has an on / off button above its controls (RESO, FILTER, DRIVE, CRUSH, SRR, AM, BEADS, DELAY). Off = no effect and no CPU.
- When a voice stops, its effects stop too. The delay echoes continue.

FX 1:

- Filter: Morph (low-pass, band-pass, high-pass), Cutoff, Resonance (at the top it makes a tone), Filt Drive.
- Drive: Drive, Drive Type (Soft, Hard, Fold), Drive Tone, Dirt Mix (dry / wet of Drive, Crush, SRR and AM).
- Resonator (from Mutable Instruments Rings): the voice sound makes the resonator ring.
  - Reso Model: MODAL (bells, plates), SYMP (8 strings that ring together), STRING (one string).
  - Reso Pitch: C0 to C8. With Snap on, it goes to the degrees of the tuning.
  - Structure, Brightness, Damping (how long it rings; at the top it does not stop), Position, Reso Mix.
  - STEREO / MONO button: STEREO puts the odd modes left and the even modes right; Reso Width sets the width. MONO mixes them; the same fader then sets the balance (Reso Bal).

FX 2:

- Crush (16 to 1 bit), Dither, SRR (sample rate, 44.1 kHz to 50 Hz), SRR Jitter.
- AM Depth, AM Rate (0.1 Hz to 12 kHz), AM Shape (Sine, Square, Random), AM Track (the rate follows the voice speed or pitch).

FX 3:

- Tape delay: Dly Time (10 ms to 2 s; a change glides like tape), Dly Feedback (0-110 %), Dly Tone, Dly Mix, Wow, Flutter, Saturation, Ping-pong, Dly Width.
- Ping-pong: the echoes go left, right, left. The first echo is on the side of the voice.
- Delay off: the echoes continue and then stop.

FX 4 (Beads, from Mutable Instruments Beads):

- Beads records the voice and plays grains from its buffer.
- Grain Time (where in the buffer), Grain Size (grain length; reversed grains at the left; delay / beat-repeat mode at the top), Grain Shape (grain envelope), Grain Pitch (-24 to +24 semitones; with Snap on, it goes to the degrees of the tuning).
- Time Rnd, Size Rnd, Shape Rnd, Pitch Rnd: right of the centre, each grain gets a random value (the knob sets how far). Left of the centre, each grain gets a random part of that (some grains change little, some a lot).
- Density: left = grains at regular intervals (Clock), right = grains at random times (Random). At the centre, no grains.
- Feedback, Beads Mix (dry / grains), Reverb.
- Media: DIGI, VINT, CLEAN, DIRTY (digital, vintage digital, clean tape, dirty tape, as on the module).
- Beads Out: Stereo or Mono (Mono doubles the buffer length).
- Freeze: the buffer stops recording. Push the toggle.
- Seed: Off = no grains, On = grains, Locked = grains (default).
- When a voice stops, Beads continues and then stops.
- Grain Time reads back in the buffer (at 50 %: seconds back). At 0 % (the default) the grains come at once after BEADS on.

## MOD

Each voice has LFO 1, LFO 2, ENV 1 and ENV 2. Push MOD, then push it again for the next sub-page.

1. Tap the button with the source name (top left) to switch the source on. All sources are off in a new instance.
2. Touch DEST 1 (LFO page) or the name line of AMOUNT 1 (ENV page). The list opens. Touch a group, then a parameter.
3. Turn AMOUNT 1. +100 % moves the parameter over half its range. A negative amount moves it the other way.

- As with the MPC's own LFOs, the knobs and the PLAY screen move with the modulation. Turn a knob to set the centre.
- LFO: a picture under SYNC / RESET shows the shape. The button above it sets BIPOLAR (around the knob) or UNIPOLAR (only up). RATE (0.01-50 Hz, or a division of the MPC tempo with SYNC on), SHAPE, PW (Square), PHASE, RESET (the LFO starts again when the MPC starts playing and when its loop wraps).
- ENV: draw the shape on the top half (as AMP ENV). ONCE plays one time when the voice starts and when you push its row-3 pad (pads 9-12, PAD TRIG on). LOOP repeats.
- ENV: BIPOLAR / UNIPOLAR (top bar). UNIPOLAR: the bottom line is no change (default: a flat line at 100 %). BIPOLAR: the centre line is no change, as on PAN ENV. CLEAR sets the default line again.
- While a gesture plays, MOD moves around the gesture's values (pan, level, speed, time).
- A violet ring around a circle on PLAY: that voice's level or pan is modulated.

## Live recording (REC)

- driftLoop gets no audio input. Put the effect driftLoop In on an audio track that has the live sound (input In 1/2, Monitor In, or the track armed).
- Push PLAY two times for the REC page.
- Push REC, or pads 13-16 (voices 1-4), to start and stop recording. REC is red while the voice records. It blinks while it waits.
- REC does not start or stop the voice. Use the voice pad for that.
- MODE LOOP: the voice records over its buffer while it plays. FEEDBACK sets how much of the old audio stays (0 % = replace, 100 % = all layers stay).
- With a WAV file, REC records onto a copy of the file. On an empty voice, the first take grows up to BUF LEN.
- MODE ROLLING: the voice plays the last seconds of the input. Start = how far back. Length = how long. REC off keeps the last audio.
- SYNC On: REC starts and stops at the next bar (only while the MPC plays).
- INPUT: IN 1, IN 2 or STEREO. BUF LEN: the buffer size (1-60 s). FADE: a short dip where the play head crosses the write head.
- A LOOP take becomes a WAV file in Internal > driftLoop Recordings. The next take on the voice overwrites it.
- CLEAR: the voice is empty after it.
- RELOAD: the voice plays its original file again (the file before REC). A running take is not saved, and the voice's take file is deleted (not when another voice plays it).
- NO INPUT (red): driftLoop In does not run.
- MONITOR and MON LEVEL: the voice plays the live input through its effects. driftLoop In is silent while driftLoop runs, so you hear the input only here.

## Pad colours

- Pads 1-4: the voice colour while the voice plays.
- Pads 5-8: orange while a gesture records, green while it plays back.
- Pads 9-12: the voice colour while a MOD envelope runs (LOOP: while it is On; ONCE: after a trigger).
- Pads 13-16: red while the voice records, blinking while it waits, dim red when the voice has a recording.
- Only the driftLoop whose window is open lights the pads.

## Gesture recorder

1. Hold the gesture pad of a voice (pads 5-8).
2. Move the circle of that voice with your finger. A red ring shows the recording. The recorder also records changes of speed (or pitch) and time.
3. Release the pad. The movement repeats. The circle moves without your finger. A dashed ring shows the playback.
4. While the gesture plays, the circle does not respond to touch.
5. To clear the gesture, push the gesture pad two times quickly.

The project keeps the gestures.

## Q-Links

PLAY page and VOICE page (MPC numbers: Q-Link page x 4 + knob):

| Q-Links | Controls |
|---|---|
| 1-4 | Start, Length, Level, Pan |
| 5-8 | Speed (Pitch in STRETCH), Time, Direction, Zoom |
| 9-12 | Rand Pos, Sample List, Pad, Re-entry |
| 13-16 | Master, Crossfade, Snap, Stretch |

When you zoom in on the waveform, Start and Length move in smaller steps (1 / Zoom).

AMP ENV: 1 Rate / Time, 2 Pad Attack, 3 Pad Release, 4 Loop / Free. PAN ENV: 1 Rate / Time, 4 Loop / Free.

REC (rows, top row first): MONITOR, MON LEVEL; then MODE, SYNC, FEEDBACK; then INPUT, LENGTH, BUF LEN, FADE. REC itself has no Q-Link.

EFFECTS: FX 1: 1-4 Filter, 5-8 Drive, 9-12 Reso Model, Reso Pitch, Structure, Brightness, 13-16 Damping, Position, Reso Width, Reso Mix. FX 2: 1-4 Crush, Dither, SRR, SRR Jitter, 5-8 AM. FX 3: 1-4 Dly Time, Dly Feedback, Dly Tone, Dly Mix, 5-8 Wow, Flutter, Saturation, Ping-pong, 9 Dly Width. FX 4: 1-4 Grain Time, Time Rnd, Grain Size, Size Rnd, 5-8 Grain Shape, Shape Rnd, Grain Pitch, Pitch Rnd, 9-12 Density, Feedback, Beads Mix, Reverb, 13-16 Media, Beads Out, Freeze, Seed.

## Credits

driftLoop uses ideas from the Max patch `oual_qroccss` in Philip Meyer's Max tutorials ([github.com/pdmeyer/philip-meyer-max-tutorials](https://github.com/pdmeyer/philip-meyer-max-tutorials)). STRETCH uses the Bungee library (Parabola Research, MPL-2.0). The resonator and the granular effect use code from Mutable Instruments Rings, Beads and stmlib by Emilie Gillet (MIT). See the [README](driftLoop/README.md#credits).
