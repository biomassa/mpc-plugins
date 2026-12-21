# tempoDrift

tempoDrift is an insert effect plugin for Akai MPC standalone hardware (MPC OS 3.11.0.12). It changes the MPC tempo. The audio goes through it unchanged.

tempoDrift needs paramBridge 0.4.1 or later. It sets the tempo through paramBridge. paramBridge 0.8.0 works only on MPC OS 3.11.0.12 (see the known issues of paramBridge).

tempoDrift does not support the MPC Sample. paramBridge does not run on the MPC Sample, and tempoDrift has no Knob FX mapping.

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## How it works

- Put tempoDrift on any insert slot (a track, a submix or the main output).
- MODE selects the source of the tempo: OFF, MARKS, CURVE, DRIFT, MACRO. One mode works at a time. The MODE switch is at the top of every page.
- A new tempoDrift starts OFF. OFF sends nothing. In RELATIVE, choosing OFF sets the tempo back to BASE first. The page stays visible, and you can edit it. OFF shows in the MODE buttons.
- MARKS, CURVE and DRIFT follow the song position. They change the tempo only while the sequence plays. MACRO also works while the sequence is stopped.
- tempoDrift counts the beats itself. The MPC changes the song position that it gives to plugins when the tempo changes (measured). tempoDrift takes the MPC position only when the sequence starts and when the position jumps while the tempo stays the same (a loop jump, a moved playhead).
- When you stop the sequence, the tempo stays where it is (ABSOLUTE). RELATIVE: see VALUES.
- tempoDrift sets the tempo of the current sequence. It adds no undo step.
- tempoDrift sends a new tempo only when it changes by 0.01 BPM or more, and at most once in 20 ms.
- While a mode sends a tempo: when the MPC tempo stays different from the last sent tempo for 0.5 s (for example after a change by hand), tempoDrift sends its tempo again.
- The MPC keeps the tempo between 20 and 999 BPM.
- The top right of every page shows the MPC tempo now.

## The timeline (MARKS and CURVE)

- The timeline is a loop of 1-16 bars (LENGTH, on SETUP). A bar has the beats of the MPC time signature.
- The lines show the bars (bright), the beats (dim) and the sixteenths (faint). The numbers at the top are the bars.
- The vertical axis goes from VIEW LOW to VIEW HIGH (SETUP). A value outside this range is drawn at the edge, but it keeps its value.
- The white line under the timeline is the playhead.

## MARKS page

- A new tempoDrift has one mark at 1.1.1 at 0 % (BASE): a flat line.
- A mark is a point on the timeline with a tempo (20.00-999.00 BPM). Up to 32 marks.
- Touch an empty place to add a mark. It gets the tempo of the line at that place.
- Touch a mark to select it. Drag a mark to move it in time and in tempo. A mark cannot move past its neighbours.
- SNAP (SETUP) sets the grid for the positions: Off (1/96 note), 1/16, 1/8, 1/4 or Bar.
- The selected mark has a white ring. Its tempo shows at the top right of the timeline. The line that arrives at the selected mark is white.
- Each mark's dot shows its SHAPE: a step (JUMP), a straight line (LIN), a slow rise (EXP) or a fast rise (LOG).
- Controls of the selected mark:
  - MARK BPM: its tempo. The MARK value knob moves 0.1 BPM (RELATIVE: 0.1 %) per Q-Link click, 1 when you turn it fast.
  - SHAPE: how the tempo arrives at this mark from the mark before it. JUMP holds the tempo of the mark before, then jumps at this mark. LIN is a straight line. EXP starts slowly. LOG starts quickly.
  - POSITION: bar.beat.sixteenth. Off the 1/16 grid, the MPC ticks follow (960 ticks per quarter note), for example 2.1.1.40. The knob moves the mark 1/96 note for each Q-Link click, 1/16 note when you turn it fast. With SNAP on, the mark stops on each grid line that it passes.
- DELETE removes the selected mark. CLEAR removes all marks and puts back one mark at 1.1.1 (0 %, or the MPC tempo in ABSOLUTE).
- After the last mark, the tempo goes to the first mark of the next loop, with the SHAPE of the first mark.
- The line shows what plays. A jump shows as a vertical line. The BPM lines and the grid lines are drawn over the line.
- While your finger is on the timeline (MARKS and CURVE), the line and the grid are not shown. The marks follow the finger. The line and the grid come back when you lift the finger.
- With no marks, tempoDrift sends no tempo.

## CURVE page

- A drawn curve: one point for each sixteenth, up to 256 points. A long timeline (more than 256 sixteenths) has fewer points per bar.
- DRAW: your finger sets the points that it passes. ERASE: your finger empties the points.
- Between the drawn points, the tempo goes in a straight line. Empty points are skipped. With no drawn point, tempoDrift sends no tempo.
- The line shows what plays: also across empty points.
- FILL sets all points to FILL BPM. CLEAR empties all points.
- SMOOTH (0-100 %) smooths the tempo that plays. 0 % follows the curve exactly. 100 % lags about one beat behind. The drawing does not change.

## DRIFT page

- The tempo moves around CENTRE by DEPTH (0.00-100.00 BPM) with a shape.
- SHAPE: touch the field to open the list. The 19 shapes of driftMod (Sine, Triangle, Saw, Inv Saw, Square, Step Rnd, Smooth Rnd, Perlin, Fractal, Drift, Lorenz, Roessler, Logistic, Turing, Henon, Exp Ramp, Shark, Bounce, Stepped). The third knob of row 2 is the control of the shape (as driftMod).
- RATE: with SYNC ON, a division of the tempo (1/64 to 8 bars); the periodic shapes follow the song position. With SYNC OFF, 0.01-50 Hz.
- PHASE: 0-360°.
- RESTART ON: the phase starts again when the sequence starts and when it loops.
- The picture shows the shape.

## MACRO page

- MACRO (0-100 %) moves the tempo between LOW and HIGH.
- GLIDE (0.0-10.0 s): the tempo goes to the new value in a straight line in this time. 0 = at once.
- TARGET shows the tempo that MACRO goes to.

## SETUP page

- LENGTH, SNAP, VIEW LOW, VIEW HIGH, VALUES.
- The status line: "paramBridge <version>: ready" (for example "paramBridge 0.8.0: ready"; "paramBridge: ready" when paramBridge does not give its version), or "paramBridge not loaded: tempo not changed". Without paramBridge, everything works on the screen, but the tempo does not change.

## VALUES: ABSOLUTE and RELATIVE

- VALUES (SETUP): ABSOLUTE or RELATIVE. RELATIVE: the marks, the curve, CENTRE, DEPTH, LOW, HIGH, FILL and VIEW are percent of BASE: -50 % to +50 %, DEPTH 0-50 %. ABSOLUTE: they are BPM. A new tempoDrift starts RELATIVE. A project from before loads ABSOLUTE.
- BASE: one per MPC sequence, saved with the project. A sequence's BASE is its own tempo, read when tempoDrift first sees it. LEARN TEMPO (top of every page, RELATIVE only) takes the sequence's tempo again, only while it is stopped; pressed while it plays, it shows STOP FIRST. When the sequence stops, the tempo goes back to BASE (not in MACRO or OFF). The top right shows SEQ, BASE and NOW, for example SEQ 3 BASE 120.00 · NOW 132.00. Needs paramBridge with the sequence calls; with an older paramBridge there is one BASE, taken from the MPC tempo while stopped.
- When the MPC goes to another sequence, a sequence that tempoDrift sent a tempo to gets its BASE back as its stored tempo. This needs paramBridge 0.8.0 or later.
- A touch on VALUES converts all values through the present BASE, so the tempo does not change. A value outside -50 % to +50 % gets the nearest end.
- RELATIVE: a value shows the percent and the tempo that it gives now, for example +10.0 % 132.00. The top right shows BASE and NOW. The timeline labels show percent. The knobs are MARK % and FILL %.
- VALUES cannot be automated: it sets the unit of the stored values.

## Defaults

MODE OFF, LENGTH 4 bars, SNAP 1/16, VIEW 60.00-180.00, CENTRE 120.00, DEPTH 8.00, SHAPE Sine, RATE 4 bars (SYNC ON), PHASE 0°, MACRO 50 %, LOW 80.00, HIGH 160.00, GLIDE 0.5 s, SMOOTH 0 %, FILL BPM 120.00. VALUES RELATIVE; RELATIVE values: CENTRE 0 %, DEPTH 7 %, LOW -25 %, HIGH +25 %, FILL 0 %, VIEW -50 % to +50 %.

## Install

Copy the folder `blackdingus - VST - tempoDrift` into a folder named `VST2 Plugins` on a drive of the MPC (the internal drive: `/storage/VST2 Plugins`). The MPC must run MPC OS 3.11.0.12. Turn on Preferences > Enhancements (Beta) > Enable Enhancements and External Plugin Support. Install paramBridge 0.4.1 or later (on MPC OS 3.11.0.12: paramBridge 0.8.0).

## Build and test

From the SDK root:

```
python3 tools/build.py plugins/tempoDrift
python3 plugins/tempoDrift/skin/make_skin.py
python3 tools/build.py plugins/tempoDrift
sh plugins/tempoDrift/tests/run.sh
```

## Licence

MIT. The shapes come from `common/mod_shapes.h` (MIT, as driftMod).
