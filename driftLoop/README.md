# driftLoop

driftLoop is a free-running looper instrument for Akai MPC standalone hardware (MPC OS 3.10.1 or later), by blackdingus. Its loops do not follow the tempo. It is made for live performance. It is loosely based on the Max patch `oual_qroccss` (Philip Meyer, 2024, after an anonymous 2007 original).

**Status: 0.8.1.** Tested on the MPC One G2, in the unit tests and in the host simulator.

## What it does

- 4 voices. Each voice loops a part of a WAV sample.
- Pads switch voices 1-4 on and off. Each voice has its own note (SETUP: V1 Note - V4 Note, default 72, 74, 76, 77: the notes of pads 1-4 on a plugin track, measured on the MPC One G2). LEARN (SETUP, second sub-page): tap LEARN, then hit 16 pads (or keys): voices 1-4, the gesture pads of voices 1-4, the envelope trigger pads (row 3: E1-E4 Note) and the REC pads (row 4: R1-R4 Note); then Learn goes Off. While Learn is On, the pads do not play.
- Pad (per voice): Latch (tap on, tap off) or Hold (the voice sounds while you hold the pad).
- Re-entry (per voice): Ghost (the loop keeps running when the voice is off, so you come back in where it is now) or Restart (the loop starts again from its start, or from its end when reversed).
- Speed: -2400 to +2400 cents (1/4x to 4x) on the right 90 % of the knob. The left 10 % slows down from 1/4x to 0 (the loop stops at the left end; the text shows only the factor, for example `x0.120`). Snap (per voice) pulls the speed to the degrees of the tuning (not in the slow-down part). Speed 0 c is the original speed.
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

Each voice has its own effects. The order is: amp envelope and pad attack / release -> Resonator (see below) -> Filter -> Drive -> Crush -> SRR -> AM -> Beads (granular, see below) -> level and pan -> tape delay -> Master.

- Each effect has an On / Off button (RESO, FILTER, DRIVE, CRUSH, SRR, AM, BEADS, DELAY). Off = no effect and no CPU. A switch fades over 10 ms. All effects are Off in a new instance.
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

## Beads (per voice, FX 4)

The granular processor of Mutable Instruments Beads (MIT, Emilie Gillet). It records the voice into its buffer and plays grains from it. It comes after AM and before level / pan, so the delay gets the grains too.

- BEADS (button at the top left) switches it On / Off.
- Grain Time: where in the buffer the grains start (left = the newest sound, right = up to the whole buffer back). Grain Size: the grain length (left of one third = reversed grains). At the top (above 99 %), Beads changes to its delay / beat-repeat mode. Grain Shape: the grain envelope. Grain Pitch: -24 to +24 semitones; with the voice's Snap On, it snaps to the degrees of the tuning.
- Time Rnd, Size Rnd, Shape Rnd, Pitch Rnd: Beads' attenuverters, with Beads' knob curve (a small dead zone at the centre). Right of the centre: each grain gets a random value; the knob sets how far it can go. Left of the centre: each grain gets a random part of that randomness (some grains change little, some up to the full range). In the delay mode (Grain Size at the top), Pitch Rnd moves the pitch in a random walk: slow on the left, fast on the right.
- Density: left of the centre = grains at regular intervals (Clock), right = grains at random times (Random). Further from the centre = more grains. At the centre (48-52 %) Beads makes no grains by itself.
- Feedback, Beads Mix (dry / wet with Beads' law, but without its lower dry level: 0 % = the dry as with BEADS Off, 50 % = the dry at 0.75 and the grains at 1.125, 100 % = grains only), Reverb (Beads' reverb, on the dry and the grains).
- Media: DIGI (Digital, 48 kHz 16 bit), VINT (Vintage, 32 kHz 12 bit), CLEAN (Clean tape, 48 kHz with 24 kHz 12-bit storage), DIRTY (Dirty tape, 24 kHz mu-law, wow and flutter). Each mode runs at its own rate, as on the module; driftLoop converts the sample rate in and out. The buffer is 4 s (Digital), 8 s (Vintage), 11 s (Clean tape) or 16 s (Dirty tape); Beads Out Mono doubles it.
- Beads Out: Stereo or Mono (Beads' mono mode: one channel in the buffer, the grains are still panned).
- Freeze: the buffer stops recording; the grains play what is in it. Freeze is On while the Freeze toggle is On. (Pads 13-16 are the REC pads.)
- Seed: Off = no grains. On = grains (each change from Off to On fires one grain at once; at the Density centre that is the only grain). Locked = grains (at the Density centre, none). Default Locked, as the module at power-on.
- The dry sound stays clean: only the grains go through the low rates and the media colour. The grains are about 3 ms later than the dry sound (the rate conversion and Beads' 32-frame blocks); the dry is not delayed.
- Beads uses the voice signal as it is (no automatic input gain as on the module).
- When the voice stops, Beads rings out. It stops when the input and the output were quiet (below -90 dB) for the whole buffer length. Freeze keeps it running.
- A Media or Beads Out change: Beads fades to the dry sound (10 ms), clears its buffer (12 audio blocks: about 35 ms at 128 frames per block), and starts again in the new mode.

## MOD (per voice)

Each voice has 6 modulation sources: LFO 1, LFO 2, ENV 1, ENV 2, MSEG 1, MSEG 2. Each has an On / Off button (the button with its name at the top left of its page). All are Off in a new instance. A source that is Off costs nothing.

- Each source has 4 slots: DEST (the destination) and AMOUNT (-100 % to +100 %). AMOUNT 100 % moves the destination over the full range of its knob for a UNIPOLAR source, and by half the range in each direction for a BIPOLAR source. As with the MPC's own LFOs, the knobs, faders, value texts and circles show the modulated value (30 updates per second, focused voice; PLAY circles all voices). The start and end lines on PLAY stay at the knob values: they do not follow the modulation (moving lines made the MPC's screen slow). Turning a knob sets the centre that the modulation moves around; the project saves the centre.
- LFO: BIPOLAR (default) = -1 to +1 around the knob, UNIPOLAR = 0 to +1 (the button above the LFO picture). ENV and MSEG: UNIPOLAR (default) = 0 to +1, BIPOLAR = -1 to +1. A negative Amount pushes the other way.
- RUN FREE / PLAY (header button, right of V1-V4; on the ENV and MSEG pages only in LOOP mode): FREE (default) runs all the time. PLAY runs only while the MPC plays. While the MPC is stopped it gives 0 (no modulation): an LFO waits at PHASE and starts there on Play (the random, noise and chaos shapes continue); a LOOP envelope or MSEG waits at its start. A ONCE envelope or MSEG plays on a hit also while the MPC is stopped.
- The modulation is computed once per audio block (2.9 ms at 128 frames).
- DEST: touch the DEST field (LFO pages) or the name line of an AMOUNT knob (ENV pages). The list opens with the groups (Playback, Resonator, Filter / Dirt, Beads, Delay, Modulation) and 'none'. Touch a group, then a parameter. '..' goes back. The DEST Q-Link steps through all destinations.
- Destinations: Start, Length, Speed, Pitch, Time, Rand Pos, Level, Pan; Reso Pitch, Structure, Brightness, Damping, Position, Reso Width (or Reso Bal in Mono), Reso Mix; Morph, Cutoff, Resonance, Filt Drive, Drive, Drive Tone, Dirt Mix, Crush, Dither, SRR, SRR Jitter, AM Depth, AM Rate; the 12 Beads controls Grain Time to Reverb; Dly Time, Dly Feedback, Dly Tone, Dly Mix, Wow, Flutter, Saturation, Dly Width; L1 Rate, L2 Rate, L1 Shape Prm, L2 Shape Prm (the control of the LFO's shape), ME1 Time, ME2 Time, MS1 Time, MS2 Time, and the Amounts of the other sources' slots (a source cannot change its own Amounts).
- LFO (LFO 1, LFO 2 pages): RATE (0.01-50 Hz; with SYNC On the knob steps through the divisions 1/64 to 8 bars, each triplet, straight and dotted, at the MPC tempo), SHAPE, the shape's control (the PW fader), PHASE (0-360°), SYNC, RESET (On: the LFO starts again at PHASE when the MPC starts playing and when its loop wraps). The LFOs run free; a voice start does not restart them. Defaults: 1 Hz, Sine, PW 50 %, Phase 0, Sync Off (1 bar), Reset Off.
- SHAPE: touch the field to open the panel with the 19 shapes; touch a shape to select it. The Q-Link steps through them.

  | Shape | What it does | Control (default) |
  |---|---|---|
  | Sine, Triangle, Saw, Inv Saw | the classic waves | - |
  | Square | on / off | PW 5-95 % (50 %) |
  | Step Rnd | a new random value at each cycle | - |
  | Smooth Rnd | glides from one random value to the next | - |
  | Perlin | smooth noise, a new direction at each cycle | - |
  | Fractal | Perlin with 3 faster layers on top | ROUGH 0-100 % (50 %): 0 % = plain Perlin, 100 % = all layers equally loud |
  | Drift | a random walk that comes back to the centre | PULL 0-100 % (30 %): how strongly it comes back |
  | Lorenz | the Lorenz attractor: swings on one side, then jumps to the other side | CHAOS 0-100 % (53 %): low = it settles, high = wild |
  | Roessler | the Roessler attractor: an almost regular wave that breathes | CHAOS 0-100 % (70 %): low = a simple loop, high = chaos |
  | Logistic | a stepped value, one step per cycle | CHAOS 0-100 % (80 %): low = repeating 2, 4 or 8 step patterns, high = chaos |
  | Turing | an 8-step loop that changes slowly, one step per cycle | CHANGE 0-100 % (10 %): 0 % = locked loop, 50 % = random |
  | Henon | a stepped chaotic sequence, one step per cycle | CHAOS 0-100 % (100 %) |
  | Exp Ramp | a rising ramp with a bend | CURVE -100 to +100 % (+50 %): + = slow start, - = fast start |
  | Shark | rises fast, then falls fast (charge and discharge) | CURVE 0-100 % (50 %) |
  | Bounce | a bouncing ball in each cycle | DECAY 0-100 % (50 %): how fast the bounces die away |
  | Stepped | a sine in steps | STEPS 2-16 (8) |

- The noise and chaotic shapes (Step Rnd to Henon) have no fixed period. RATE (or the division with SYNC On) sets their speed: one cycle is one new value or one new direction. RESET On does not repeat the noise and chaotic shapes (Step Rnd to Henon): they go on with new values. Each LFO of each voice has its own random noise and start point, new each time the plugin loads, so no two LFOs and no two loads move the same.
- The control of the shape (the PW fader): each shape has its own value for each LFO, so a change of shape keeps the values of the other shapes. Parameter names: 'V1 L1 PW', 'V1 L1 Rough', 'V1 L1 Pull', 'V1 L1 Lorenz', 'V1 L1 Roessler', 'V1 L1 Logistic', 'V1 L1 Change', 'V1 L1 Henon', 'V1 L1 Exp Curve', 'V1 L1 Shark', 'V1 L1 Decay', 'V1 L1 Steps'.
- ENV (ENV 1, ENV 2 pages): a drawn shape (tap = add a point, drag = move, double tap = remove; default: a flat line at 100 %). While your finger is on the shape, the curve is not shown; it comes back when you lift your finger. BIPOLAR / UNIPOLAR (top bar, default UNIPOLAR): Unipolar = 0 to +1 (the bottom = no change); Bipolar = like PAN ENV, the centre line = no change, up = +, down = -. A change keeps the shape. CLEAR (top bar) sets the shape to the default line of the polarity (Unipolar: 100 %, Bipolar: the centre); TIME, MODE and SYNC stay. TIME (0.01-30 s, or a division with SYNC On), MODE (ONCE: plays one time when triggered, then holds its last point; before the first trigger it holds its first point. LOOP: repeats, runs free), SYNC, PAD TRIG. A ONCE envelope starts when its voice starts from its pad, and on the voice's row-3 pad (E1-E4 Note, pads 9-12) while PAD TRIG is On (default On). Default Time 2 s.
- MSEG (MSEG 1, MSEG 2 pages): a curve of up to 16 marks. Each mark has a value and a SHAPE: how the value arrives at the mark from the mark before (JUMP holds the value before and then jumps, LIN goes straight, EXP starts slowly, LOG starts quickly). After the last mark, the curve goes to the first mark of the next pass.
  - The editor: touch an empty place to add a mark on the curve (snapped to SNAP), touch a mark to select it, drag a mark to move it. The line has the colour of the focused voice; the line that arrives at the selected mark is white. While your finger is on the editor, the curve is not shown; the marks move with your finger, and the curve comes back when you lift your finger.
  - Header: On / Off, BIPOLAR / UNIPOLAR, CLEAR (one flat mark at 0; BIPOLAR: at the centre), EDIT, DELETE (removes the selected mark; one mark always stays), SNAP (OFF, 1/4, 1/8, 1/16, 1/32 of the pass, default 1/16; touch for the next value), V1-V4, RUN.
  - Row 3: TIME (0.01-30 s, or a division with SYNC On), MODE (ONCE / LOOP, as ENV), SYNC, PAD TRIG. With EDIT on: VALUE, SHAPE, POSITION and MARK of the selected mark. The row-3 Q-Links follow EDIT.
  - VALUE: 0.1 % for each Q-Link click, 1 % when you turn fast (clicks less than 60 ms apart). UNIPOLAR: 0 % to 100 %; BIPOLAR: -100 % to +100 % from the centre.
  - POSITION: 0.1 % of the pass for each click, 1 % when you turn fast. With SNAP on, the mark stops on each grid line that it passes. A mark stays between its neighbours.
  - MARK selects a mark by its number. With no mark selected, VALUE, SHAPE and POSITION do not move.
  - Row 4: AMOUNT 1-4, each named by its destination (as on the ENV pages).
  - A new MSEG has one flat mark at 0. When you change the polarity of a curve that is still flat, the mark moves to the new 0 (BIPOLAR: the centre).
- Gestures: a playing gesture sets the centre of the parameters it plays (pan and level; Speed / Pitch and Time if the gesture changed them), as your finger did. MOD moves around that centre, also while the gesture plays.
- PLAY field: a thin violet ring around a voice's circle shows that an On source of that voice has a slot on Level or Pan. A drag on a modulated circle sets the centre so that the circle stays under the finger.
- LFO pages, column 2 below SYNC / RESET: a picture of the LFO in the voice's colour, from the centre line (Bipolar) or from the bottom (Unipolar). The shapes that repeat (Sine to Square, Exp Ramp, Shark, Bounce, Stepped) are drawn with their control and PHASE over 2 s (with SYNC: 1 bar). The noise and chaotic shapes (Step Rnd to Henon) are drawn as they run (a sweep from left to right). The BIPOLAR / UNIPOLAR button is above the picture.
- Parameter names: mirrors 'L1 Rate', 'ME1 Time', 'L2 Amt 3'; per voice 'V2 L1 Rate'. ME = MOD envelope ('E1' is the AMP ENV of voice 1).

## Live recording (REC page)

driftLoop records live audio into a voice while the voice plays. driftLoop is an instrument, and the MPC gives no audio input to instruments. The input comes from the effect **driftLoop In** (`../driftLoopIn`). Put it as an insert on an audio track that has the live sound, for example a track with the input In 1/2 and Monitor In (or a record-armed track). With Monitor Auto and the track not armed, the insert gets no sound (measured). driftLoop In does not change the sound.

- REC page: push PLAY again. The header shows the voice's file, NO INPUT (red, when driftLoop In does not run), RELOAD, CLEAR and the V1-V4 buttons.
- REC (the button, or pads 13-16 for voices 1-4): starts and stops recording on the voice. The button is red while the voice records. It blinks while REC waits (for the bar with SYNC On, or for the buffer). REC does not start or stop the voice.
- Each voice has its own buffer of up to 60 s (21 MB). driftLoop reserves it at the voice's first REC.
- MODE LOOP (default): the write head moves at normal speed through the whole buffer. It starts at the loop start and goes back to the buffer start at the end. FEEDBACK (default 75 %) sets how much of the old audio stays: 0 % = the new input replaces the old audio, 100 % = the layers do not fade.
  - A voice with a WAV file: REC copies the file into the buffer (cut to BUF LEN) and records onto the copy. The original file does not change.
  - An empty voice (after CLEAR, or with no file): the first take starts at 0 and grows until you stop it or until it reaches BUF LEN. Then the length stays and the write head goes back to the start. REC stays on.
- MODE ROLLING: while REC is on, the voice records all the time and plays a region behind the write head. Start = how far back from now, Length = the region size. REC off stops the writing: the region stays on the last audio. A play head that leaves the region (Speed not 1x) jumps one region length, with a crossfade (Crossfade, SETUP). PING turns at the region edges. Rand Pos has no effect. The AMP / PAN envelopes in Loop sync run on their Free TIME. FEEDBACK also applies. STRETCH works in ROLLING.
- SYNC On: REC starts and stops at the next bar while the MPC plays. When the MPC is stopped, REC starts and stops at once.
- INPUT: IN 1 (left channel of the driftLoop In track), IN 2 (right channel) or STEREO. Default IN 1. A STEREO take on a mono buffer makes the buffer stereo.
- BUF LEN (1-60 s, default 30 s): the size of the voice's buffer. A change while REC is off cuts the buffer or adds silence at its end. BUF LEN and INPUT do not change while REC is on (they are dimmed).
- FADE (1-50 ms, default 5 ms): where a play head crosses the write head, the level dips for 2 x FADE. A play head that moves with the write head (1x, no crossing) gets no dip. The start and the end of a take also fade over FADE in the buffer.
- LENGTH on the REC page is the voice's Length.
- Files: when a LOOP take stops, driftLoop writes it as a 32-bit float WAV in `/storage/driftLoop Recordings` (Internal > driftLoop Recordings in the sample list). The name is `LiveLoop-YYYYMMDD-HHMMSS-VoiceN.wav` (the date and time of the MPC). IN 1 and IN 2 takes are mono. The file becomes the voice's file, and the next take on the voice overwrites it. This applies to every LiveLoop file in `driftLoop Recordings` that the voice plays, also a take that you picked from the list or that another project uses. To keep a take, copy it to another folder first. driftLoop does not save a ROLLING buffer. When you load another file on the voice during a take, the take stops and driftLoop saves it.
- CLEAR (header): the voice has no file and no audio after it. Files are not deleted. The voice keeps its original file for RELOAD; when it played a normal file (not a take), that file becomes the original.
- RELOAD (header, left of CLEAR): the voice plays again the file it played before its REC (a file that is not in `driftLoop Recordings`). A running take stops (its fade, also with SYNC On) and is not saved. The voice's take file (the LiveLoop file it played) is deleted, unless another voice plays it; this is also true for a take that you picked from the list or that another project uses. Other takes stay in the folder. The original is saved with the project. RELOAD is grey when the voice has no original. driftLoop keeps the original in memory, so RELOAD is instant.
- Waveform: the same as on PLAY. While the voice records, a red square under the waveform shows the write head. In ROLLING the waveform shows the whole buffer and does not move. A bar in the voice's colour under it shows the region. The start and end lines are hidden in ROLLING (also on PLAY), and a drag on the waveform does nothing.
- MONITOR (per voice, default Off) and MON LEVEL (-inf to +6 dB, default -12 dB): the voice plays its live INPUT through its effects, its level and its pan, also while the voice is off. The input is about 6 ms late. While driftLoop runs, driftLoop In is silent, so you hear the input only through MONITOR (the audio track can stay on its normal output).
- A project load stops REC on all voices. A take that runs stops with its fade and is saved.
- When the MPC has not enough memory for a REC buffer, REC goes off and the title of the list panel shows "REC: not enough memory" for 3 s. When it has not enough memory to save a take, it shows "take not saved: not enough memory"; the voice keeps playing its buffer.
- Layout: the header, the waveform, then three rows: MONITOR, MON LEVEL; REC, MODE, SYNC, FEEDBACK; INPUT, LENGTH, BUF LEN, FADE.
- Q-Links on the REC page work in rows (the other pages in columns), top row first: bank 1 MONITOR, MON LEVEL; bank 2 (REC has no knob), MODE, SYNC, FEEDBACK; bank 3 INPUT, LENGTH, BUF LEN, FADE. The frame on the screen shows the active row.

## Pad colours

driftLoop lights the 16 pads to show what its voices do:

| Row | Pads | Colour |
|---|---|---|
| 1 | 1-4 (voices) | the voice's colour while the voice plays |
| 2 | 5-8 (gestures) | orange while a gesture records (pad held), green while it plays back |
| 3 | 9-12 (envelope triggers) | the voice's colour while a MOD envelope runs (LOOP: while the envelope is On; ONCE: from a trigger to its end) |
| 4 | 13-16 (REC) | red while the voice records, blinking while REC waits, dim red when the voice holds a live recording |

- Other pads are dark. The colours show the current state, also right after a project load.
- Only the driftLoop whose window is on screen paints the pads. With several driftLoops, the one you look at paints. driftLoop knows this from a hidden label on each of its pages: the MPC asks for its text only while the page is shown (measured).
- When you close driftLoop's window, the pads keep their last colours until the MPC repaints them (a pad hit, a track or mode change). At a track change the MPC repaints all pads itself.
- When you hit a pad, the MPC flashes it (and sometimes another pad). While a pad is held, and 0.4 s after you let go, driftLoop paints all 16 pads every 30 ms.
- The colours are the voice colours of the screen, saturated for the LEDs; recording is pure red.
- This is not part of the SDK. driftLoop sends the MPC's own pad colour message (measured on the MPC One G2, OS 3.10.1) to the MPC's panel. A firmware update can change this.

## Gesture recorder

- Pads 5-8 (the second row; notes G1 Note - G4 Note, default 79, 81, 83, 84) belong to voices 1-4.
- Hold a pad: driftLoop records the movement of that voice's circle (pan and level), its Speed (Pitch in STRETCH) and its Time, for as long as you hold the pad (up to 60 s). A red ring shows the recording.
- Release the pad: the movement plays back in a loop and the circle moves by itself (dashed ring). A tap on that circle selects its voice, but you cannot drag it. Speed (or Pitch) and Time are played back only if they changed during the recording.
- Touch the pad two times quickly: the gesture is cleared and the circle follows your finger again.
- The project keeps the gestures.

A project also keeps which voices were playing: after a load, the Latch voices that were on start again (with their Pad Attack). Hold voices stay off.

## Bits

driftLoop has 32 bits, as driftMod and the sequencers of blackdingus. Each bit is a full set of voice settings.

- A bit holds the settings of the 4 voices (playback, AMP ENV, PAN ENV, effects, MOD with its DEST and AMOUNT slots), the MSEG marks, the voices that play and the gestures.
- The samples, SETUP (pad notes, MIDI Ch, Tuning, Master, Crossfade, Stop Kills), the REC page settings, MONITOR and MON LEVEL are the same in all bits. The REC buffers and takes stay.
- BITS page (push PLAY a third time): the header shows BIT n, COPY, PASTE and CLEAR. 32 tiles in 4 rows of 8 show the bits: the playing bit is amber, a bit that waits is blue, the others are grey. Q-Link 13 is BIT.
- Touch a tile, or turn BIT, to switch to that bit. While the MPC plays, the switch occurs at the next bar line. While the MPC is stopped, it occurs at once. Bit can be automated.
- driftLoop follows seqSwitch: a seqSwitch command switches the bit at the time that seqSwitch gives.
- At a switch, the LATCH voices of the new bit start as from a pad hit (from their Start, with their Pad Attack and their Re-entry). Voices that are not on in the new bit stop. A switch never starts a HOLD voice (it needs its held pad), but it can stop one.
- A gesture that played when the bit was stored plays again from its start after the switch.
- COPY copies the playing bit. All driftLoops share the copy. The copy is lost when the MPC app starts again.
- PASTE is a mode. Touch PASTE (it lights). Each touch on a tile then pastes the copy into that bit. driftLoop does not switch to the bit, so the playback goes on. Touch PASTE again to stop the mode.
- CLEAR is a mode as PASTE. Each touch on a tile sets that bit to the default settings.
- Only one of the two modes is on at a time. In a mode, a touch on the playing bit changes the playing settings at once. BIT, automation and seqSwitch still switch the bit.
- After a paste the tile flashes lime for 1 s, after a clear red. A paste with no copy does nothing and gives no flash.
- The project saves all 32 bits, the playing bit and the PASTE / CLEAR mode. A project saved with an older version loads into bit 1; bits 2-32 have the default settings.

## Pages

- **PLAY**
  - Header: the focused voice (V1-V4), its sample (touch it to open the sample list), its speed (drag it left or right), and the direction buttons FWD, REV, PING. Reset buttons: in VARI "1x" (right of the speed) glides Speed back to 0 c; in STRETCH "P 1x" (left) glides Pitch back to 0 c and "T 1x" (right) glides Time back to 1x, each over 1 s. Knob moves during the glide are ignored. A button is lit in the voice's colour while its value is already at 1x / 0 c. The header has the focused voice's colour. In STRETCH the speed text shows the pitch and the time, for example `+386.3c  T 0.50x`; the drag changes the pitch.
  - Waveform of the focused voice. Touch near the start or end line and drag to move it. Touch inside the loop and drag to move the whole loop (the length stays). The area outside the loop is dark. A small white square under the waveform moves with the play position (white while the voice plays, grey while it is off).
  - Field: one circle for each voice. Left-right is the pan, up-down is the level like a mixer fader (bottom = silent, middle = -12 dB, top = 0 dB). Drag a circle to move it. A bright circle plays, a dim circle is off. The focused voice has a white ring.
  - The edit focus is the last voice you touched (its pad or its circle).
  - Sample list: a list of the WAV files. Drag it with the finger to scroll. Touch a row to load the file on the focused voice. X closes the list.
- **REC** (push PLAY again): live recording of the focused voice. See "Live recording (REC page)".
- **BITS** (push PLAY a third time): the 32 bits. See "Bits".
- **VOICE**: all settings of the focused voice, in the same places as the Q-Links. The V1-V4 buttons at the top left change the focused voice. Touch the SAMPLE field to open the sample list. The Speed field is called PITCH while the voice is in STRETCH. Stretch has two buttons, VARI and STRETCH. The segment buttons show their words in the pictures.
- Sample List (Q-Link 10): a turn opens the list; while it is open, a turn scrolls it. Touch a row to load the file.
- **ENV** (press again for the next sub-page): AMP ENV and PAN ENV.
- **AMP ENV**: the amplitude envelope of the focused voice, in its colour, like the MPC's own envelope editor. The V1-V4 buttons at the top left change the focused voice. A small white square under the envelope moves with the envelope position (white while the voice plays, grey while it is off). Touch an empty place to add a point, drag a point to move it, touch a point two times quickly to remove it. The first and the last point move up and down only. While your finger is on the envelope, the curve is not shown; it comes back when you lift your finger (also on PAN ENV). Under the envelope: LOOP / FREE and the Rate pads, then controls that you touch to select (Q-Link, data wheel, double tap for the big editor): RATE (LOOP) or TIME (FREE), PAD ATTACK, PAD RELEASE. Q-Links: 1 Rate / Time, 2 Pad Attack, 3 Pad Release, 4 Loop / Free. CLEAR (4th place of the bottom row) resets the shape: flat at 100 % (PAN: flat at the centre); the timing stays.
- **PAN ENV**: the pan envelope of the focused voice, through the centre (bipolar): up = more right, down = more left, added to the voice's pan in the field. Same editing, V1-V4 buttons, square and LOOP / FREE / Rate / Time as AMP ENV. Q-Links: 1 Rate / Time, 4 Loop / Free. For a stereo sample it is off (the page shows STEREO SAMPLE: PAN ENV OFF; you can still edit it).
- **MOD** (between ENV and EFFECTS; press again for the next sub-page): LFO 1, LFO 2, ENV 1, ENV 2, MSEG 1, MSEG 2 of the focused voice. LFO pages: column 1 RATE, SHAPE (field), the shape's control (PW fader), PHASE; column 2 SYNC, RESET and the LFO picture; column 3 DEST 1-4; column 4 AMOUNT 1-4 (the Q-Links beside them). ENV pages: the shape on the top half; row 3 TIME, MODE, SYNC, PAD TRIG; row 4 AMOUNT 1-4, each named by its destination. The V1-V4 buttons are at the top right.
- **EFFECTS**: the effects of the focused voice, on 4 sub-pages (press EFFECTS again for the next one). FX 1: Filter (Q-Links 1-4: Morph, Cutoff, Resonance, Filt Drive) and Drive (5-8: Drive, Drive Type, Drive Tone, Dirt Mix). FX 2: Crush / SRR (1-4: Crush, Dither, SRR, SRR Jitter) and AM (5-8: AM Depth, AM Rate, AM Shape, AM Track). FX 3: Delay (1-4: Dly Time, Dly Feedback, Dly Tone, Dly Mix; 5-8: Wow, Flutter, Saturation, Ping-pong; 9: Dly Width). FX 4: Beads (1-4: Grain Time, Time Rnd, Grain Size, Size Rnd; 5-8: Grain Shape, Shape Rnd, Grain Pitch, Pitch Rnd; 9-12: Density, Feedback, Beads Mix, Reverb; 13-16: Media, Beads Out, Freeze, Seed). The function key shows the name of the open sub-page (FX 1 to FX 4). The On / Off buttons are above the blocks. The V1-V4 buttons are at the top right.
- **SETUP** (press again for LEARN): SETUP has Tuning, MIDI Ch (Omni or 1-16), Master, Crossfade and Stop Kills. LEARN has the LEARN button and the 16 pad notes: V1-V4 Note (pads 1-4, voices), G1-G4 Note (pads 5-8, gestures), E1-E4 Note (pads 9-12, envelope triggers, default 86, 88, 89, 91), R1-R4 Note (pads 13-16, REC, default 93, 95, 96, 98).
- A new instance puts the 4 voices side by side in the middle, at the bottom of the field (silent). Drag a voice up to hear it. Stop Kills Off (default): the loops keep running when you press Stop. On: Stop switches every voice off.

## Q-Links on PLAY (MPC numbering: column page x 4 + knob)

| Q-Link | Control |
|---|---|
| 1-4 | Start, Length, Level, Pan |
| 5-8 | Speed (Pitch in STRETCH), Time, Direction, Zoom |
| 9-12 | Rand Pos, Sample List, Pad (Latch / Hold), Re-entry |
| 13-16 | Master, Crossfade, Snap, Stretch |

The Q-Links edit the focused voice. The VOICE page has the same knobs in the same places. With the waveform zoomed in (Zoom above 1x), a turn of Start or Length moves them 1 / Zoom as far, so the steps match the view.

## Samples and tunings

- Samples: any WAV file on the MPC's drives (8 to 32-bit PCM or 32-bit float, mono or stereo, up to 5 minutes). The list panel is a folder browser: the top level lists "driftLoop samples" (the plugin's own Content/Samples), "Internal" (/storage) and every card or USB drive. Touch a folder to open it, ".." to go up, a file to load it on the focused voice. The panel opens in the folder of the voice's file.
- A file loads when you pick it. Voices that use the same file share one copy. A file that no voice uses any more is freed. A file over 5 minutes, or one that cannot be read, is refused (the panel title says why) and the voice keeps its sample. When the MPC has not enough memory for a file, the panel title shows "<name>: not enough memory" and the voice keeps its sample.
- The project keeps the path of each voice's file. If the file is not there, the voice shows "(missing) name" and plays nothing.
- The 4 test samples (test1-drone, test2-metal, test3-clicks, test4-swells) are made by `tools/make_test_samples.py` (synthesised, no licence issues).
- Tunings: the built-in 12-EDO and the `.scl` files in `/storage/Scales` (see [Scales](#scales)). The default is 12-EDO.

## Scales

All Scala plugins of blackdingus read the scales from one shared folder on the MPC: `/storage/Scales`. Put .scl
and .kbm files there. driftLoop reads the list when it loads.

- The first entry of the Tuning list is the built-in 12-EDO. A file named 12-edo.scl in the folder is not shown a
  second time.
- A list shows at most 64 entries (the built-in entry included).
- The Tuning knob selects one entry for each step. A value after the last entry selects the last entry.
- The project stores the scale. A project keeps its tuning if you rename or delete the file.
  If the file is not in the folder, the cell shows the stored name and no row of the list is lit.
- The package has example files in the folder `Scales`. Copy them to `/storage/Scales` (see INSTALL.txt):

| File | Description |
|---|---|
| 12-edo.scl | 12 equal divisions of the octave. |
| 22edo.scl | 22 equal divisions of the octave. |
| 31-edo.scl | 31 equal divisions of the octave. |
| ji_7.scl | 7-limit just intonation interpretation of 7-tET (Manuel Op de Coul). |
| 31edo.kbm | Scale degree 0 on MIDI note 60, 261.63 Hz. |

## Parameters and automation

Each voice has its own parameters (V1 Start ... V4 Re-entry, V1 Filter On ... V4 Ping-pong). They are saved with the
project. The parameters without a voice number (Start, Speed ...) show the focused voice on the pages and the Q-Links.
They cannot be automated.

Only the sound and playback parameters can be automated (567 parameters):
- Master, Crossfade, Bit.
- Per voice: Start, Length, Speed, Pitch, Time, Level, Pan, Rand Pos, Direction, Snap, Stretch, Pad Att, Pad Rel,
  AMP ENV and PAN ENV Rate, Sync and Time.
- Per voice, the effects: every On switch and every amount, Drive Type, AM Shape, Reso Model, Freeze.
- Per voice, REC: Rec Feedback, Mon Level.
- Per voice, MOD: LFO Rate, Div, Shape, Sync, PW, the shape controls (Rough ... Steps) and Amt 1-4; ENV Time, Div,
  Sync and Amt 1-4; MSEG Time, Div, Sync and Amt 1-4.

All other parameters are saved with the project, but are not in the MPC's automation list: for example the pad notes,
MIDI Ch, Tuning, Sample, Pad, Re-entry, the MOD destinations (Dest 1-4), RUN, the points of the MOD envelopes and the
MSEG marks.

## CPU

Measured on the MPC One G2 (2026-11-29): about 6 % of one core with 4 voices (MPC audio threads, with and without driftLoop). A voice that is off computes no audio; only its position moves on (for Ghost re-entry).

A voice that plays at Level 0 (silent) costs the same as a voice that you hear. Measured on the MPC One G2 (MPC audio threads): VARI 0.3 % and STRETCH 2.4 % of one core for each voice. To save CPU, switch the voice off.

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

Beads, measured on the MPC One G2 (driftLoop's Beads code with the rate conversion in a test program, grains on, 128-frame blocks):

| Case | Average | Worst block |
|---|---|---|
| 1 voice, Density 75 %, Reverb 0 | 0.9-1.2 % | 2.2-2.7 % |
| 2 voices, Density 75 %, Reverb 0 | 1.8-2.3 % | 3.2-3.9 % |
| 1 voice, worst settings | 2.0-3.3 % | 4.7-5.8 % |
| 2 voices, worst settings | 4.1-6.8 % | 7.3-10.8 % |
| Start (buffer clear), 2 voices | | 4.6 % |

The ranges are over the 4 Media modes (Digital costs the most, Dirty tape the least). Worst settings: Density 100 %, Grain Size 90 %, Feedback 100 %, Reverb 100 %, all Rnd at the maximum, Grain Pitch +24. The rate conversion alone is 0.1-0.3 %. Beads Off costs nothing.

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

The resonator uses code from [Mutable Instruments Rings](https://github.com/pichenettes/eurorack), the granular effect uses code from Mutable Instruments Beads (same repository), both with [stmlib](https://github.com/pichenettes/stmlib), by Emilie Gillet, MIT licence (`third_party/mutable-instruments`: the files they need, with small changes listed in its README). The Drive, Crush, SRR and AM effects follow the ideas of the effects in `oual_qroccss`.

STRETCH uses [Bungee](https://github.com/kupix/bungee) (Basic edition) by Parabola Research, MPL-2.0. driftLoop contains the Bungee files that it needs in `third_party/bungee`, without changes, at commit 61f52bf: Bungee itself, parts of [Eigen](https://eigen.tuxfamily.org) (MPL-2.0, built with EIGEN_MPL2_ONLY) and [pffft](https://bitbucket.org/jpommier/pffft) (FFTPACK licence, BSD-like). Their licence files are in that folder.

## Licence

MIT. The test samples are made by the plugin's own script. The files in `third_party/bungee` keep their own licences (MPL-2.0 and the FFTPACK licence) and the files in `third_party/mutable-instruments` theirs (MIT), see above. The plugin folder has `Content/THIRD-PARTY-NOTICES.txt` with these notices, so every copy of the plugin carries them.
