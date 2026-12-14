# driftMod

driftMod is an instrument plugin for Akai MPC standalone hardware (MPC OS 3.10.1 or later). It has 4 LFOs, 4 drawn envelopes and 8 MSEGs (multi-segment modulators). They move parameters of other tracks: drum pads and programs, keygroups, plugins and the CV outputs. Pads or notes start the MSEGs and envelopes and open the LFOs.

driftMod needs paramBridge. It sets the target parameters through paramBridge.

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## How it works

- The plugin makes no sound.
- Pads 1-8 (bank A) start MSEGs 1-8. Pads 9-12 start envelopes 1-4. Pads 13-16 open the gates of LFOs 1-4. Notes from a clip or a keyboard do the same.
- Each LFO, envelope and MSEG has 2 slots. A slot has a target (a parameter of a track) and an AMOUNT (-100 % to +100 %).
- Each target has a centre. The modulation moves the target from its centre. AMOUNT 100 % with a UNIPOLAR modulator moves the target by its full range: a UNIPOLAR envelope at 100 % takes a target from 0 % to 100 %. With a BIPOLAR modulator, AMOUNT 100 % moves the target by half its range in each direction: a BIPOLAR LFO at 100 % around a centre of 50 % moves the target from 0 % to 100 %.
- When two or more slots have the same target, driftMod adds their modulation to the one centre. The result stays in the range of the target.
- driftMod sends a new value to a target at most once in 10 ms, and only when the value changes.

## LFOs (LFO page)

- 4 LFOs. The buttons 1-4 at the top select the LFO that the page shows.
- RATE: 0.01-50 Hz. With SYNC ON, RATE is a division of the MPC tempo: 1/64 to 8 bars, each straight, triplet (T) and dotted (.).
- SHAPE: touch the field to open the list. 19 shapes:
  - Sine, Triangle, Saw, Inv Saw, Square, Step Rnd, Smooth Rnd (as in driftLoop).
  - Noise: Perlin (smooth noise), Fractal (Perlin with finer layers), Drift (a random walk that goes back to the centre).
  - Chaos: Lorenz (moves between two sides at irregular times), Roessler (a sine that changes its size, with rare peaks), Logistic (from repeating steps to chaos).
  - Patterns: Turing (an 8-step loop that changes), Henon (chaotic steps).
  - Classics: Exp Ramp, Shark, Bounce, Stepped.
- The third knob of the top row is the control of the shape. Its name changes with the shape:

| Shape | Control | Range | Default |
|---|---|---|---|
| Square | PW | 5-95 % | 50 % |
| Fractal | ROUGH | 0-100 % | 50 % |
| Drift | PULL | 0-100 % | 30 % |
| Lorenz | CHAOS | 0-100 % | 53 % |
| Roessler | CHAOS | 0-100 % | 70 % |
| Logistic | CHAOS | 0-100 % | 80 % |
| Turing | CHANGE | 0-100 % | 10 % |
| Henon | CHAOS | 0-100 % | 100 % |
| Exp Ramp | CURVE | -100 % to +100 % | +50 % |
| Shark | CURVE | 0-100 % | 50 % |
| Bounce | DECAY | 0-100 % | 50 % |
| Stepped | STEPS | 2-16 | 8 |

  - Each shape keeps its own value. When you go back to a shape, its value comes back.
  - The other shapes have no control. The knob shows "-".
  - Lorenz, Roessler, Henon and Fractal are scaled so that they move about -1 to +1 at each value of their control.
- PHASE: 0-360°.
- BIPOLAR / UNIPOLAR (top right): BIPOLAR moves the target up and down around its centre. UNIPOLAR moves it in one direction only. A negative AMOUNT moves it the other way.
- RUN FREE / PLAY for each LFO (LFO page, top, left of RESET). PLAY: the LFO runs only while the MPC plays. While the MPC is stopped, it gives 0 (the target is at its centre). The repeating shapes wait at PHASE and start there on Play; the random, noise and chaos shapes continue on Play.
- RESET (top right): ON starts the LFO again at PHASE when the MPC starts to play and when the loop of the MPC goes back to its start. With SYNC ON, the repeating shapes then follow the bar position while the MPC plays. The noise and chaos shapes continue without a jump.
- GATE:
  - PAD: the LFO works while you hold its pad. ONSET is the time from no effect to full effect. RELEASE is the time from full effect back to no effect.
  - LATCH: a hit opens the gate, the next hit closes it.
  - ALWAYS: the gate is always open. The pads do nothing.
- ONSET and RELEASE: 0-10 s (default 0.10 s and 0.50 s). The change follows a smooth S-curve.
- RESTART ON: the LFO starts again at PHASE when its gate opens. The noise and chaos shapes do not start again: they continue without a jump. Each LFO has its own random seed, new at every project load, so nothing repeats.
- VEL ON: the hit velocity sets the depth (velocity / 127), when the gate opens.
- The shapes without a period (Step Rnd, Smooth Rnd, the noise, chaos and pattern shapes) do not repeat. With SYNC ON the division sets their speed.
- The picture (row 3) shows the shape over 2 s (with SYNC ON: 1 bar). The shapes without a period are drawn while they run, from left to right.

## Envelopes (ENV page)

- 4 envelopes. The buttons 1-4 at the top select the envelope that the page shows.
- The shape: touch an empty place to add a point, drag a point to move it, touch a point two times quickly to remove it. 2-16 points. The first and the last point move up and down only.
- A new envelope goes from 0 up to 100 % and back down to 0.
- MODE:
  - 1-SHOT: a hit plays the shape one time. It plays to the end also when you release the pad.
  - SUS: the shape plays to the SUS POINT and stays there while you hold the pad. When you release the pad, the rest of the shape plays. The sustain point is drawn larger and white.
  - LOOP: the shape repeats while you hold the pad. When you release the pad, it stops.
- A new hit starts the shape again from its first point.
- When the envelope does not run, it adds this value: before the first hit, its first point; after a 1-SHOT, its last point; after a released LOOP, its first point.
- TIME: 0.01-30 s for one pass (default 2 s). With SYNC ON, TIME is a division of the MPC tempo (as RATE).
- SUS POINT: the point that SUS stops at (point 2 to the second last point). SUS POINT is shown only in SUS mode.
- GATE PAD / LATCH / ALWAYS for envelopes in LOOP mode, in the place of SUS POINT. PAD: the envelope loops while you hold the pad (as before). LATCH: a hit starts the loop, the next hit stops it. ALWAYS: the envelope loops without a pad.
- RUN FREE / PLAY for envelopes in LOOP mode (ENV page, top right). PLAY: the envelope loops only while the MPC plays. While the MPC is stopped, it gives 0 (the target is at its centre).
- UNIPOLAR / BIPOLAR (top): UNIPOLAR adds 0 to +100 %. BIPOLAR uses the centre line as no change: up is plus, down is minus. A change keeps the shape.
- CLEAR (top): UNIPOLAR: a flat line at 100 %. BIPOLAR: a flat line at the centre. TIME and MODE do not change.
- VEL (top): ON: the hit velocity sets the depth (velocity / 127).
- The small white square under the shape shows the position of a running envelope.

## MSEGs (MSEG page)

- 8 MSEGs. The buttons 1-8 at the top select the MSEG that the page shows.
- An MSEG is an envelope whose shape is a curve of up to 16 marks. It has the settings of the envelopes: TIME or a tempo division (SYNC), MODE 1-SHOT / SUS / LOOP, SUS (a mark, SUS mode), GATE (LOOP mode), RUN FREE / PLAY (LOOP mode), VEL, BIPOLAR / UNIPOLAR, and 2 slots.
- Each mark has a value and a SHAPE: how the value arrives at the mark from the mark before (JUMP holds the value before and then jumps, LIN goes straight, EXP starts slowly, LOG starts quickly). After the last mark, the curve goes to the first mark of the next pass.
- The editor: touch an empty place to add a mark on the curve (snapped to SNAP), touch a mark to select it, drag a mark to move it. The line that arrives at the selected mark is white.
- Header: the buttons 1-8, BIPOLAR / UNIPOLAR, CLEAR (one flat mark at 0; BIPOLAR: at the centre), EDIT, DELETE (removes the selected mark; one mark always stays), SNAP (OFF, 1/4, 1/8, 1/16, 1/32 of the pass, default 1/16; touch for the next value).
- Row A: TIME, MODE, SYNC, SUS (SUS mode) or GATE (LOOP mode), VEL, RUN (LOOP mode). With EDIT on, the first four are VALUE, SHAPE, POSITION and MARK of the selected mark.
- VALUE: 0.1 % for each Q-Link click, 1 % when you turn fast (clicks less than 60 ms apart). UNIPOLAR: 0 % to 100 %; BIPOLAR: -100 % to +100 % from the centre.
- POSITION: 0.1 % of the pass for each click, 1 % when you turn fast. With SNAP on, the mark stops on each grid line that it passes. A mark stays between its neighbours.
- MARK selects a mark by its number. With no mark selected, VALUE, SHAPE and POSITION do not move.
- Row B: SLOT 1, AMOUNT 1, SLOT 2, AMOUNT 2, as on the ENV page (ASSIGN, the target, the CENTRE fader).
- A new MSEG: 1-SHOT, TIME 2 s, UNIPOLAR, one flat mark at 0.

## Stop

- When you press Stop, the MPC sends all notes off. The held PAD gates close (with RELEASE). SUS and LOOP envelopes act as released.
- LATCH and ALWAYS LFOs continue. 1-SHOT envelopes and MSEGs play to their end. SUS and LOOP MSEGs act as released.

## Assign a target (ASSIGN panel)

Touch ASSIGN next to SLOT 1 or SLOT 2. The panel opens over the page. X closes it.

1. Touch POPULATE. The TRACK list shows the tracks of the project: number and plugin name, or the track type (drum, keygroup, cv ...).
2. Touch a track in the TRACK list.
3. On a drum track, set TARGET: a pad (A01 to H16) or Prog (the program). On a plugin track TARGET is not shown.
4. Touch a parameter in the PARAM list. [none] at the top clears the slot. On a plugin track, the PARAM list shows only the parameters that the plugin reports as automatable. "no targets": the plugin has none.
5. Or use LEARN: touch LEARN, then move the parameter on the MPC. driftMod ignores its own parameters and the changes in the first 0.3 s.

- Keygroup, CV, MIDI and audio tracks: use LEARN. The PARAM list shows the learned parameter or "use LEARN".
- Keygroup layers: after LEARN of a layer parameter (for example "Layer 3 Level"), TARGET selects Layer 1-8 or All Layers. All Layers writes the parameter on all 8 layers.
- CV outputs: LEARN "CV Out 1" to "CV Out 8" on a CV track.
- CENTRE: when you assign a target, driftMod reads its value and keeps it as the centre. If another slot has the same target, the slot gets that centre.
- When the last slot of a target is cleared, driftMod sends the centre to the target one time.
- Q-Links while the panel is open (bank of row 4): knob 1 TARGET, knob 2 moves PARAM by a page (9 rows), knob 3 scrolls PARAM one row, knob 4 does nothing. Knobs 2 and 4 show AMOUNT 1 and AMOUNT 2 in the knob pop-up. The amounts do not change.
- The slot fields on the page show the target on one line.
- CENTRE is a fader in each SLOT field of the LFO and ENV pages, under the target. A touch sets the centre at the finger. A dim band shows how far the slot's AMOUNT moves the target. The text shows the value as the target shows it. The fader is not shown while the slot has no target. The ASSIGN panel has no CENTRE knob.

## Bits (BITS page)

- BITS page (after MSEG): 32 bits. A bit holds all LFO, envelope and MSEG settings, the envelope shapes and the MSEG marks. The targets, the centres and the pad notes are the same in all bits. The playing bit is amber; a bit that waits for the bar line is blue. A switch keeps the LFOs and envelopes running: only the settings change.
- driftMod follows seqSwitch: a seqSwitch command switches the bit together with the seqs (the same bit number).
- A bit button or the BIT knob (Q-Link 13) switches at the next bar line, and at once while the MPC is stopped. BIT can be automated.
- COPY copies the playing bit. PASTE puts the copy into the playing bit; CLEAR sets it to the default settings. Touch PASTE or CLEAR two times within 3 s. All driftMod instances use the same copy.
- The function keys are ENV, LFO, MSEG, BITS, OVERVIEW, SETUP.

## OVERVIEW page

- M1-M8 (left), E1-E4 and L1-L4 (right), each with the targets of its 2 slots.
- A button is lit while its MSEG or envelope runs or its LFO gate is open.
- Touch a button to select that MSEG, envelope or LFO on its page.

## SETUP page

- M1 Note to M8 Note, E1 Note to E4 Note and L1 Note to L4 Note: the notes of the 16 modulators, in pad order. Defaults: the notes of pads 1-16 of bank A on a plugin track (72, 74, 76, 77, 79, 81, 83, 84, 86, 88, 89, 91, 93, 95, 96, 98, measured on the MPC One G2).
- LEARN: touch LEARN, then hit 16 pads or keys: M1 to M8, E1 to E4, then L1 to L4. Then LEARN goes off. While LEARN is on, the pads do not start modulators.
- driftMod listens to all MIDI channels.
- The status line shows PARAMBRIDGE OK or NO PARAMBRIDGE.

## Pad colours

- Pads 1-8 are lime while their MSEG runs.
- Pads 9-12 are amber while their envelope runs.
- Pads 13-16 are cyan while their LFO gate is open. The brightness follows ONSET and RELEASE.
- Only the driftMod whose window is on the screen paints the pads.
- This is not part of the SDK. driftMod sends the pad colour message of the MPC (measured on the MPC One G2, MPC OS 3.10.1). A firmware update can change this.

## Q-Links

The Q-Link groups are rows. The top row is bank 1.

- LFO page: 1 RATE, SHAPE, (shape control), PHASE; 2 SYNC, GATE, RESTART, VEL; 3 ONSET, RELEASE; 4 TARGET (panel only), AMOUNT 1, PARAM (panel only), AMOUNT 2.
- ENV page: 1 MODE, TIME, SYNC, SUS POINT; 2 TARGET (panel only), AMOUNT 1, PARAM (panel only), AMOUNT 2.
- MSEG page: 1 TIME, MODE, SYNC, SUS or GATE (with EDIT on: VALUE, SHAPE, POSITION, MARK); 2 VEL, RUN; 3 TARGET (panel only), AMOUNT 1, PARAM (panel only), AMOUNT 2.
- SETUP page: the 16 notes.

## Parameters and automation

- The parameters of each modulator can be automated: L1 Rate ... L4 Release, M1 Time ... M8 Vel, E1 Time ... E4 Vel, RUN and GATE (all settings except the pad notes). 241 parameters can be automated. Each LFO also has the controls of its shapes: L1 PW, L1 Rough, L1 Pull, L1 Lorenz, L1 Roessler, L1 Logistic, L1 Change, L1 Henon, L1 Exp Curve, L1 Shark, L1 Decay, L1 Steps.
- The controls on the pages without a number (Rate, Amount 1 ...) show the selected modulator. They cannot be automated.
- The project keeps the targets, the centres, the envelope shapes and the MSEG marks.
- When a project loads, driftMod sends each target its value at once.

## Requirements

- An Akai MPC with MPC OS 3.10.1 or later. Made for the MPC One G2.
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.
- paramBridge (see the [repository README](../README.md#parambridge)). Keygroup layers need paramBridge 0.3.4 or later. Without paramBridge, the status shows NO PARAMBRIDGE and no target changes.

## CPU

- Host simulator (desktop): 0.02-0.08 % per audio block.
- paramBridge, measured on the MPC One G2 with 16 ramps at the same time (10 ms steps): the paramBridge thread used 1.5 % of one core and the audio thread 1.6-2.0 % more. A target that is on the screen at that time costs the MPC's screen about 0.17 ms for each change.
- driftMod itself on the MPC: not measured yet.

## Build and test

From the SDK root (`sdk/`):

```sh
python3 tools/build.py plugins/driftMod
python3 plugins/driftMod/skin/make_skin.py
python3 tools/build.py plugins/driftMod
.sdk-tools/host_sim plugins/driftMod/build/native/driftmod.dylib test --notes 72,80 --playing --wav plugins/driftMod/build/test.wav
sh plugins/driftMod/tests/run.sh
sh plugins/driftMod/tests/mutate.sh
```

- `tests/run.sh`: the unit tests of the modulators and the plugin (with a test paramBridge).
- `tests/mutate.sh`: changes the code in a temporary copy in 24 ways; the tests must fail for each change.

## Installing

Copy the folder `build/blackdingus - VST - driftMod` into `VST2 Plugins` on the MPC's drive. On the MPC: Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support. After an update, remove the plugin from the track and add it again.

## Licence

MIT. The LFO shapes follow published methods: Perlin noise (Perlin 2002), the Lorenz (1963), Roessler (1976) and Henon (1976) systems, the logistic map (May 1976). The Turing shape follows the idea of the Music Thing Modular Turing Machine; it contains no code from it.
