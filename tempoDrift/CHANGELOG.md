# Changelog

This file records all notable changes to tempoDrift.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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
