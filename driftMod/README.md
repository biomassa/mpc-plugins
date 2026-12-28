# driftMod

driftMod is an instrument plugin for Akai MPC standalone hardware (MPC OS 3.11.0.12). It has 4 LFOs, 4 drawn envelopes and 8 MSEGs (multi-segment modulators). They move parameters of other tracks: drum pads and programs, keygroups, plugins and the CV outputs. Pads or notes start the MSEGs and envelopes and open the LFOs.

driftMod needs paramBridge. It sets the target parameters through paramBridge.

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## How it works

- The plugin makes no sound.
- Pads 1-8 (bank A) start MSEGs 1-8. Pads 9-12 start envelopes 1-4. Pads 13-16 open the gates of LFOs 1-4. Notes from a clip or a keyboard do the same.
- The LFOs, envelopes and MSEGs are the sources of 32 MATRIX rows. A row has a SOURCE, a target (a parameter of a track) and the settings that tell how the source moves the target (see "MATRIX page").
- A modulator gives its rows a value of 0-100 %. A UNIPOLAR modulator gives its own value. A BIPOLAR modulator gives 0 % at -100 %, 50 % at its centre line and 100 % at +100 %. The DIR of the row decides: unipolar (arrow) uses the value as it is; bipolar (+/-) makes 0-100 % into -100 % to +100 %.
- Each target has a centre. The rows on a target add their results to its centre. The result stays in the range of the target. A row with AMT 100, MIN 0 and MAX 100 can move its target by the full range of the target.
- driftMod sends a new value to a target at most once in 10 ms, and only when the value changes by 1/1000 of the target's range or more. 0 % and 100 % always go out.
- A CV Out target is faster: driftMod sends a new value after every audio block, when the voltage changes by 1 mV or more. The CV outputs of the MPC change at most once in 2.9 ms.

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
- BIPOLAR / UNIPOLAR (top right): BIPOLAR: the LFO moves up and down around its centre line. UNIPOLAR: it moves in one direction only. The DIR and the AMT of each MATRIX row decide how this moves the target. A negative AMT moves it the other way.
- RUN FREE / PLAY for each LFO (LFO page, top, left of RESET). PLAY: the LFO runs only while the MPC plays. While the MPC is stopped, it gives 0. The repeating shapes wait at PHASE and start there on Play; the random, noise and chaos shapes continue on Play.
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
- Below the controls: the MATRIX row list of the shown LFO (see "MATRIX rows on the LFO, ENV and MSEG pages").

## Envelopes (ENV page)

- 4 envelopes. The buttons 1-4 at the top select the envelope that the page shows.
- The shape: touch an empty place to add a point, drag a point to move it, touch a point two times quickly to remove it. 2-16 points. The first and the last point move up and down only.
- A new envelope goes from 0 up to 100 % and back down to 0.
- MODE:
  - ONE: a hit plays the shape one time. It plays to the end also when you release the pad.
  - SUS: the shape plays to the SUS POINT and stays there while you hold the pad. When you release the pad, the rest of the shape plays. The sustain point is drawn larger and white.
  - LOOP: the shape repeats while you hold the pad. When you release the pad, it stops.
- A new hit starts the shape again from its first point.
- When the envelope does not run, it adds this value: before the first hit, its first point; after ONE, its last point; after a released LOOP, its first point.
- TIME: 0.01-30 s for one pass (default 2 s). With SYNC ON, TIME is a division of the MPC tempo (as RATE).
- SUS POINT: the point that SUS stops at (point 2 to the second last point). SUS POINT is shown only in SUS mode.
- GATE PAD / LATCH / ALWAYS for envelopes in LOOP mode, in the place of SUS POINT. PAD: the envelope loops while you hold the pad (as before). LATCH: a hit starts the loop, the next hit stops it. ALWAYS: the envelope loops without a pad.
- RUN FREE / PLAY for envelopes in LOOP mode (ENV page, top right). PLAY: the envelope loops only while the MPC plays. While the MPC is stopped, it gives 0.
- UNIPOLAR / BIPOLAR (top): UNIPOLAR: the shape goes from 0 to +100 %. BIPOLAR: the centre line is 0: up is plus, down is minus. A change keeps the shape. How a row uses the value: see "How it works".
- CLEAR (top): UNIPOLAR: a flat line at 100 %. BIPOLAR: a flat line at the centre. TIME and MODE do not change.
- VEL (top): ON: the hit velocity sets the depth (velocity / 127).
- The small white square under the shape shows the position of a running envelope.
- While a finger is on the shape, the curve is not shown. The points follow the finger. The curve comes back when you lift the finger.
- Below the controls: the MATRIX row list of the shown envelope (see "MATRIX rows on the LFO, ENV and MSEG pages").

## MSEGs (MSEG page)

- 8 MSEGs. The buttons 1-8 at the top select the MSEG that the page shows.
- An MSEG is an envelope whose shape is a curve of up to 16 marks. It has the settings of the envelopes: TIME or a tempo division (SYNC), MODE ONE / SUS / LOOP, SUS (a mark, SUS mode), GATE (LOOP mode), RUN FREE / PLAY (LOOP mode), VEL, BIPOLAR / UNIPOLAR, and its MATRIX rows.
- Each mark has a value and a SHAPE: how the value arrives at the mark from the mark before (JUMP holds the value before and then jumps, LIN goes straight, EXP starts slowly, LOG starts quickly). After the last mark, the curve goes to the first mark of the next pass.
- The editor: touch an empty place to add a mark on the curve (snapped to SNAP), touch a mark to select it, drag a mark to move it. The line that arrives at the selected mark is white. While a finger is on the editor, the curve is not shown; the marks follow the finger. The curve comes back when you lift the finger.
- Header: the buttons 1-8, BIPOLAR / UNIPOLAR, CLEAR (one flat mark at 0; BIPOLAR: at the centre), EDIT, DELETE (removes the selected mark; one mark always stays), SNAP (OFF, 1/4, 1/8, 1/16, 1/32 of the pass, default 1/16; touch for the next value).
- Row A: TIME, MODE, SYNC, SUS (SUS mode) or GATE (LOOP mode), VEL, RUN (LOOP mode). With EDIT on, the first four are VALUE, SHAPE, POSITION and MARK of the selected mark.
- VALUE: 0.1 % for each Q-Link click, 1 % when you turn fast (clicks less than 60 ms apart). UNIPOLAR: 0 % to 100 %; BIPOLAR: -100 % to +100 % from the centre.
- POSITION: 0.1 % of the pass for each click, 1 % when you turn fast. With SNAP on, the mark stops on each grid line that it passes. A mark stays between its neighbours.
- MARK selects a mark by its number. With no mark selected, VALUE, SHAPE and POSITION do not move.
- Below row A: the MATRIX row list of the shown MSEG (see "MATRIX rows on the LFO, ENV and MSEG pages").
- A new MSEG: ONE, TIME 2 s, UNIPOLAR, one flat mark at 0.

## Stop

- When you press Stop, the MPC sends all notes off. The held PAD gates close (with RELEASE). SUS and LOOP envelopes act as released.
- LATCH and ALWAYS LFOs continue. ONE envelopes and MSEGs play to their end. SUS and LOOP MSEGs act as released.

## MATRIX rows on the LFO, ENV and MSEG pages

- Below the controls of each page: the heading MATRIX, + ADD, and the rows whose SOURCE is the shown LFO, envelope or MSEG, in row order. Each row shows "MOD" and its number, its target ("None" without a target) and its AMT at the right.
- 2 rows show at a time. Drag the list up or down to see the others. The bar at the right shows which part of the list you see.
- Touch a row: its TARGET panel opens.
- Touch + ADD: the TARGET panel opens for a new row. driftMod makes the row when you pick a parameter: the first free row, with the shown modulator as SOURCE. If all 32 rows are used, the panel shows "MATRIX full (32 rows)" and driftMod makes no row.
- [none] on a row of the shown modulator that has its default settings makes the row free again.

## Assign a target (TARGET panel)

Touch a row of a row list, + ADD, or TARGET on the MATRIX page. The TARGET panel opens over the page. Its title is "MOD n TARGET" (n = the row), or "MOD TARGET" before + ADD has made the row. "around CENTRE" next to the title: the row moves the target around its centre. X closes the panel.

1. Touch POPULATE. The TRACK list shows the tracks of the project: number and plugin name, or the track type (drum, keygroup, cv ...). The TRACK list shows 4 rows.
2. Touch a track in the TRACK list.
3. On a drum track, set TARGET: a pad (A01 to H16) or Prog (the program). On a keygroup track, set TARGET: a keygroup (KG 1 to KG 128) or Prog. On a plugin track without insert effects, TARGET is not shown.
   For an insert effect, turn TARGET past Prog: Insert 1 to Insert 4 with the name of the effect. Empty inserts are skipped. The PARAM list then shows the parameters of the effect that can be automated. Returns, submixes and outputs are in the TRACK list, after the tracks, if they have an insert effect. If a different effect is in the insert, the target shows "? " and the name (for example "? vastFX") and driftMod sends nothing to it. The target works again when the effect is back in that insert. Insert effects need paramBridge 0.9.0 or later.
4. On a drum or keygroup track with a pad or a keygroup as TARGET, set LAYER (under the TRACK list): Pad (or Keygroup), Layer 1-8 or All Layers. The PARAM list shows the parameters of the pad or keygroup, of one layer, or of all layers. All Layers writes the parameter on all 8 layers. LAYER needs paramBridge 0.7.0 or later.
5. Touch a parameter in the PARAM list. [none] at the top clears the target of the row. On a plugin track, the PARAM list shows only the parameters that the plugin reports as automatable. "no targets": the plugin has none.
6. Or use LEARN: touch LEARN, then move the parameter on the MPC. driftMod ignores its own parameters and the changes in the first 0.3 s.

- Search: touch the SEARCH field right of the PARAM heading. A keyboard opens over the left part of the panel: the letters, 123 (the top row shows the digits; touch ABC to go back), DEL, SPACE and CLEAR. The PARAM list shows only the parameters whose name contains the text (any case). "no match": no parameter name contains the text. DONE closes the keyboard and keeps the text. X closes the panel and clears the text.
- CV tracks: PARAM shows CV Out 1 to CV Out 8. The two outputs of a socket are together: 1 and 5, 2 and 6, 3 and 7, 4 and 8. LEARN also works.
- MIDI and audio tracks: use LEARN. The PARAM list shows the learned parameter or "use LEARN".
- With paramBridge 0.8.0 or later, the PARAM lists of drum pads, keygroups and programs show only the parameters that paramBridge permits for that kind of target.
- CENTRE: when you assign a target, driftMod reads its value and keeps it as the centre. If another row has the same target, the row gets that centre. The CENTRE knob (in the panel, shown while the row has a target) changes the centre. All rows on that target use the same centre. The knob shows the value as the target shows it.
- When the last row of a target loses the target, driftMod sends the centre to the target one time.
- Q-Links while the panel is open: knob 1 of a bank moves the TRACK list one row, knob 2 moves the PARAM list one row, knob 3 changes TARGET, knob 4 changes LAYER. On the LFO, ENV and MSEG pages this is each bank of the page; on the MATRIX page it is the row's bank. The values of the page do not change.
- Track numbers: with paramBridge 0.8.0 or later, a target follows its track when you add, delete or move tracks, and when you rename the track. If no track has the name of the target's track, the target shows "? " and the name (for example "? Drum 001") and driftMod sends nothing to it. The target works again when a track with that name comes back. The TRACK list shows the new track numbers by itself.

## Bits (BITS page)

- BITS page (after MSEG): 32 bits. A bit holds all LFO, envelope and MSEG settings, the envelope shapes and the MSEG marks. The targets, the centres and the pad notes are the same in all bits. The playing bit is amber; a bit that waits for the bar line is blue. A switch keeps the LFOs and envelopes running: only the settings change.
- driftMod follows seqSwitch: a seqSwitch command switches the bit together with the seqs (the same bit number).
- A bit button or the BIT knob (Q-Link 13) switches at the next bar line, and at once while the MPC is stopped. BIT can be automated.
- COPY copies the playing bit. All driftMod instances use the same copy.
- PASTE and CLEAR are modes. A touch on PASTE or CLEAR switches the mode on (lit) and the other mode off. A second touch switches it off.
- While PASTE is on, a touch on a bit button puts the copy into that bit. While CLEAR is on, a touch on a bit button sets that bit to the default settings. The bit does not become the playing bit. A paste or clear of the playing bit changes its settings at once.
- After a paste the bit button is green for 1 s; after a clear it is red for 1 s.
- The function keys are ENV, LFO, MSEG, BITS, MATRIX, SETUP.

## MATRIX page

- 32 rows on 8 pages of 4 rows, as the Mod Matrix page of the MPC (Track Edit). The buttons 1-8 at the top select the page.
- A page number is orange when the page has a used row (a SOURCE or a TARGET), else green. The strip at the left of each row has the same colours.
- The columns: SOURCE, AMT, TARGET, DIR, MIN, MAX, VIA SOURCE, AMT, SHAPER, AMT. Under the TARGET heading: "around CENTRE".
- SOURCE and VIA SOURCE: None, MSEG 1-8, ENV 1-4, LFO 1-4. One touch opens a list at the left of the page: None and the groups MSEGS, ENVELOPES and LFOS. The current choice has a tick. In a group, the arrow at the top goes back. Touch a choice to pick it. A touch outside the list closes it.
- SHAPER: Linear, Square, Cubic, Inv Square, Inv Cubic, Square Root, Cube Root, Sine, Double Sine, Quantize 0025, Quantize 0050, Quantize 0075, Quantize 2550, Quantize 5075. One touch opens the list.
- TARGET: two lines (the track and pad, and the parameter), or "None". One touch opens the TARGET panel of the row (see "Assign a target").
- AMT (-100 to 100), VIA AMT and SHAPER AMT (0-100): knobs. Drag them, or touch two times quickly (or push Enter) for the knob pop-up.
- MIN and MAX (0-100): drag the number up (more) or down (less).
- DIR: a touch switches between unipolar (arrow) and bipolar (+/-).
- A touch on a cell of a row (not DIR) moves the Q-Link frame to that row.
- The maths of a row, as measured on the Mod Matrix of the MPC, in this order: SHAPER changes the source value (SHAPER AMT mixes the straight value and the shaped value); DIR bipolar makes 0-100 % into -100 % to +100 %; MIN and MAX set the range of the result (MIN above MAX turns it upside down); AMT and VIA SOURCE with its AMT scale the result. The result is in parts of the target's whole range.
- The rows are not automatable. The project keeps them. The bits do not change them.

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

- LFO page: 1 RATE, SHAPE, (shape control), PHASE; 2 SYNC, GATE, RESTART, VEL; 3 ONSET, RELEASE.
- ENV page: 1 MODE, TIME, SYNC, SUS POINT.
- MSEG page: 1 TIME, MODE, SYNC, SUS or GATE (with EDIT on: VALUE, SHAPE, POSITION, MARK); 2 VEL, RUN.
- BITS page: Q-Link 13 BIT.
- MATRIX page: each shown row is a bank (the top row is bank 1): SOURCE, AMT, TARGET, VIA AMT. TARGET moves the row's target to the next or the previous parameter of its PARAM list.
- SETUP page: the 16 notes.
- On the ENV, LFO and MSEG pages and the MATRIX rows, a Q-Link steps a choice by one value for each turn step. It always works in both directions.
- While the TARGET panel is open, knobs 1-4 of a bank move TRACK, PARAM, TARGET and LAYER (see "Assign a target").

## Parameters and automation

- The parameters of each modulator can be automated: L1 Rate ... L4 Release, M1 Time ... M8 Vel, E1 Time ... E4 Vel, RUN and GATE (all settings except the pad notes). 209 parameters can be automated. Each LFO also has the controls of its shapes: L1 PW, L1 Rough, L1 Pull, L1 Lorenz, L1 Roessler, L1 Logistic, L1 Change, L1 Henon, L1 Exp Curve, L1 Shark, L1 Decay, L1 Steps.
- The controls on the pages without a number (Rate, Time ...) show the selected modulator. They cannot be automated.
- The MATRIX rows cannot be automated.
- The project keeps the MATRIX rows, the targets, the centres, the envelope shapes and the MSEG marks.
- When a project loads, driftMod sends each target its value at once.

## Requirements

- An Akai MPC with MPC OS 3.11.0.12. Made for the MPC One G2.
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.
- paramBridge (see the [repository README](../README.md#parambridge)). Keygroup layers need paramBridge 0.3.4 or later. LAYER and the keygroup PARAM lists need paramBridge 0.7.0 or later. Targets that follow their track and the PARAM lists of the permitted parameters need paramBridge 0.8.0 or later. Without paramBridge, the status shows NO PARAMBRIDGE and no target changes.

## CPU

- Host simulator (desktop): 0.02-0.08 % per audio block.
- paramBridge, measured on the MPC One G2 with 16 ramps at the same time (10 ms steps): the paramBridge thread used 1.5 % of one core and the audio thread 1.6-2.0 % more. A target that is on the screen at that time costs the MPC's screen about 0.17 ms for each change.
- CV outputs, measured on the MPC One G2 (3 rounds): with one LFO on all 8 CV outputs, the MPC app used 5.5 % of one core more.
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
