# Changelog

This file records all notable changes to tempoDrift.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.2.0] - 2026-12-21

### Added

- When the MPC goes to another sequence, a sequence that tempoDrift sent a tempo to gets its BASE back as its stored
  tempo. Before, it kept the last tempo that tempoDrift sent. This needs paramBridge 0.8.0 or later.

### Changed

- MODE OFF: the page is no longer dimmed, and you can edit the marks, the curve and the other values. OFF shows only
  in the MODE buttons. Before, a dark layer covered the page and took all touches.
- In OFF, tempoDrift does less work: no playhead and no DRIFT picture updates. It still counts the beats.
- While a finger is on the MARKS or CURVE timeline, the line and the grid are not shown. The marks follow the finger.
  The line and the grid come back when you lift the finger. Each finger move made the MPC draw the timeline again:
  99 % of one core before, 17 % after (MARKS, measured on the MPC One G2).
- While a mode sends a tempo: when the MPC tempo stays different from the last sent tempo for 0.5 s (for example after
  a change by hand), tempoDrift sends its tempo again.
- tempoDrift reads the current MPC sequence every 10 ms while the MPC plays, every 100 ms while it is stopped, and not
  in OFF (before: every 10 ms in all modes).
- The SETUP status shows the version of the loaded paramBridge, for example "paramBridge 0.8.0: ready" (was always
  "paramBridge 0.4.1: ready"). An older paramBridge that does not give its version shows "paramBridge: ready".
- All text is white (the names, the axis labels and the bar numbers were grey).
- The text in the pictures uses the font Titillium Web (the font of the MPC labels).

### Fixed

- DRIFT with RESTART ON: a tempo step down looked like a loop restart and set the phase back. The shape could not
  complete its falling part.
- A loop jump in the same audio block as a tempo change was not seen. During a tempo ramp the timeline then did not
  start again at the loop end in some loops.
- With a constant tempo (ABSOLUTE), tempoDrift sent nothing when the MPC went to another sequence with another stored
  tempo.
- After DELETE of mark 1, the MARK knobs showed the values of the deleted mark.
- After a touch on VALUES or a project load, tempoDrift could read the marks or the curve in the wrong unit (percent
  as BPM) for one audio block and send one wrong tempo.

## [0.1.1] - 2026-12-14

### Changed

- The MODE and LEARN TEMPO buttons are 40 px high (were 36 px). The timeline starts below them and is 374 px high (was
  380 px).
- MARKS: the POSITION knob moves the selected mark 1/96 note for each Q-Link click, 1/16 note when you turn it fast.
  Before, each click moved the mark 1/128 of 16 bars (half a bar in 4/4). With SNAP on, the mark stops on each grid
  line that it passes. The knob shows where the mark is.

## [0.1.0] - 2026-12-12

### Added

- First version. tempoDrift is an insert effect that changes the MPC tempo through paramBridge (0.4.1 or later). The audio goes through unchanged.
- One mode at a time: OFF, MARKS, CURVE, DRIFT or MACRO. A MODE switch on every page.
- MODE OFF (first, default): sends nothing; in RELATIVE it sets the tempo back to BASE first. The page stays visible, dimmed.
- MARKS: up to 32 marks on a looping timeline of 1-16 bars. Each mark has a tempo (XXX.YY BPM) and a shape that tells how the tempo arrives at it (JUMP, LIN, EXP, LOG); the dot shows the shape, and the line that arrives at the selected mark is white. Touch to add and select, drag to move. SNAP Off, 1/16, 1/8, 1/4 or Bar. DELETE and CLEAR.
- The MARK value knob moves 0.1 per Q-Link click, 1 when turned fast.
- CURVE: a drawn curve with one point per sixteenth (up to 256 points), DRAW / ERASE, FILL BPM with FILL, CLEAR and SMOOTH.
- DRIFT: CENTRE, DEPTH, the 19 shapes of driftMod with their controls, RATE (SYNC ON / OFF), PHASE and RESTART, with a picture of the shape.
- MACRO: MACRO between LOW and HIGH, with GLIDE, also while the sequence is stopped.
- MARKS starts with one mark at 1.1.1 at 0 % (a flat line at BASE). CLEAR puts it back.
- The timeline follows the MPC time signature. The MPC tempo shows at the top right of every page.
- VALUES (SETUP): ABSOLUTE or RELATIVE. RELATIVE: the marks, the curve, CENTRE, DEPTH, LOW, HIGH, FILL and VIEW are percent of BASE: -50 % to +50 %, DEPTH 0-50 %. ABSOLUTE: they are BPM. A new tempoDrift starts RELATIVE. A project from before loads ABSOLUTE.
- BASE: one per MPC sequence, saved with the project. A sequence's BASE is its own tempo, read when tempoDrift first sees it. LEARN TEMPO (top of every page, RELATIVE only) takes the sequence's tempo again, only while it is stopped; pressed while it plays, it shows STOP FIRST. When the sequence stops, the tempo goes back to BASE (not in MACRO or OFF). The top right shows SEQ, BASE and NOW, for example SEQ 3 BASE 120.00 · NOW 132.00. Needs paramBridge with the sequence calls; with an older paramBridge there is one BASE, taken from the MPC tempo while stopped.
- A touch on VALUES converts all values through the present BASE, so the tempo does not change. A value outside -50 % to +50 % gets the nearest end.
- RELATIVE: a value shows the percent and the tempo that it gives now, for example +10.0 % 132.00. The top right shows BASE and NOW. The timeline labels show percent. The knobs are MARK % and FILL %.
- tempoDrift counts the beats itself: a tempo change does not move its position (the MPC's song position for plugins changes with the tempo).
- tempoDrift sets the tempo without an undo step. It sends a tempo only when it changes by 0.01 BPM or more, at most once in 20 ms, and at most 6 screen changes in 10 ms.
