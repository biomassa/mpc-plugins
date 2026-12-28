# Known issues

## Scales

- The list is read when the plugin loads. After you add files to `/storage/Scales`, load the plugin again.
- Files after entry 64 are not in the list.
- Only `/storage/Scales` is read. Scale files on a USB drive or an SD card are not read.
- Not measured on the MPC: one Q-Link detent selects exactly one entry. Without fixed steps, one detent moves 1/128
  of the range (measured with gestureSeq Steps). These knobs have 64 fixed steps in the skin. In gestureSeq, a knob
  with 32 fixed steps moved one value for each detent (seen on the MPC, not logged).

## Selection and UNDO

- These functions are not tested on the MPC: the tools, the selection, the header buttons, UNDO and the group
  edits. Unit tests and the host simulator tested them.
- Not measured on the MPC: when the selection becomes empty, do the knobs and faders show "-" immediately? Only
  their text changes, not their value. The CPU time of these text updates is also not measured.
- The plugin cannot see two fingers that are less than 40 px apart.
- The touchProbe log of the MPC One G2 shows one finger that moved 34 px between two touch reports. A faster
  movement stops the touch at more than 40 px between two reports. This applies to ERASE and to the box. Not
  measured: the speed of a real fast movement.
- Not measured on the MPC: the CPU time of UNDO. Each edit copies approximately 18 KB (the note list) on the audio
  thread. The UNDO steps use approximately 170 KB for each instance.
- "SEL n" with 4 digits can be wider than its box of 92 px.
- If no note is selected and the Note knob is at its lowest value, you cannot turn it down to select the last note.
  Use Note <.

## seqSwitch

- Not tested on the MPC: the switch by a seqSwitch command. Tested in the unit tests only.

## Knob steps

- All controls use the fine step without Shift (the `DisableCoarseIncrement` modifier and `disableCoarseDataWheel` in the skin). The SDK documents these for touch controls and the data wheel. Not known: if the hardware Q-Links also use the fine step.
- Shift gives no finer step. Whole-number parameters already move by 1 for each click. For continuous parameters, a finer Shift step needs the MPC to read step sizes from the plugin (VST2 parameter properties); not tested.

## Not tested on the MPC

- **Status:** 1.2.0 and 1.3.0 show the notes on the SEQ page of the MPC One G2, and tap to place works. Not yet tested on the device: drag for length, tap to delete, pads, playback to keygroup and OPx-4 tracks, chance operations.
- 1.0.0 and 1.1.0 showed no grid cells. At that time the MPC's film-strip cache (`/var/volatile/tmp/filmstrips`, in RAM) was full, so the MPC could not unpack new film strips. The MPC adds to this cache at each start of the MPC application and does not delete it. Restart the MPC (power off and on) after many plugin installs.
- Not known: if the markers are at the correct x and y positions, and the screen speed and CPU use while the SEQ page is on the screen (192 markers).
- Rows outside the scale mask are not dimmed in the grid, and the degree labels do not show the period number. Use the MASK pages and the NOTE page (Degree) for these.
- Row heights by cents: in a scale with very small steps, a row can be lower than a note marker (24 px). Then markers of neighbouring rows overlap.
- 1.3.0 (rows by cents) is tested on the MPC One G2: rows, period lines, degree labels and touch work.
- Not known: what the MPC does with automation recorded before 3.3.0 on a parameter that can no longer be
  automated. Not tested on the MPC.

## Bit notes (2.5.0)

- Tested in the unit tests and the host simulator only. Not yet tested on the MPC.
- Not known: the name that the MPC shows for note 60 (C3 or C4). scalaSeq's Root knob calls it C4.
- scalaSeq switches at the exact sample of the note. Its MIDI goes out once for each audio block, as all its MIDI does (see Timing).
- Pad 1 Note cannot be 45-91. Notes 60-91 on this track always select bits: they do no step entry and no preview.

## Timing

- Measured on the MPC One G2 (test pattern of 10 notes on and between steps, 122 bpm):
  - The engine is within -0.6 to +2.3 ms of the grid (trace).
  - The MPC computes audio blocks evenly (one each 2.90 ms, at most 0.53 ms late).
  - scalaSeq hands each note to ALSA 0.02-0.08 ms after its block; a receiving program reads it 0.03-0.11 ms later (midi_probe, exact system clock).
  - Received notes: all within a spread of 2.7 ms (one audio block). Notes are sent once per audio block, so the resolution is one block (2.9 ms at 128 frames); the MPC's sequencer timer has 4 ms resolution, so scheduling cannot do better.
- arecordmidi is not a valid timing tool on the MPC: it stamps with the 4 ms system timer (earlier "10-13 ms jitter" numbers came from it).
- Not measured: how the MPC itself schedules incoming MIDI for the target track (the audio output).
- Many notes at the same start: each later note cuts the earlier one (monophonic). This sounds irregular by design.

## Pitch-bend range of the target

- Tuning and GLIDE are pitch bends computed for Bend Up / Bend Down (OUTPUT page). The target synth's pitch-bend range must be the same (for keygroups: Preferences > Hardware > Global Pitch Bend; for plugin synths: their own setting or preset). Also switch off the synth's own glide/portamento. Reported: glides landed too high with one synth preset and were right after changing the preset (not measured).

## One synth track on all channels

- Confirmed: a synth track whose MIDI input channel is All receives every output channel of scalaSeq, with one pitch bend for all of them. From 2.2.0 each note-on carries its own bend, so each note starts at its right pitch. A note that still sounds (release) follows the next note's bend. One track per channel (Out Ch .. Out Ch + Voices - 1) avoids this; Voices = 1 also works.
- Chance operations that the user did not set were found on notes (REPEAT 25%, P+ 44%). Most probable source: Q-Link knobs that still used the 1.6 map (before the plugin was re-added) changed chance-lane parameters. Not proven.

## Pitch on an OPx-4 target

- Measured: scalaSeq sends the correct pitch for every note, with no bend while a note sounds. In the test project the OPx-4 track takes "scalaSeq MIDI Out" with MIDI input channel value 0 (read from the project file; probably "All"). scalaSeq sends each new note on the next of Voices channels, each with its own pitch bend. If one OPx-4 track receives all channels, every new bend also bends the notes that still sound. Use one target track per output channel (see Setup), or set Voices to 1. To confirm on the device.

## Q-Link assignments (2.0.x)

- Measured on the MPC One G2 (2.0.1): on the SETUP page, the knobs controlled parameters 7, 17 and 535. These are the 1.6 indices of Direction, PTN Count and Steps/Page, so the MPC used the 1.6 Q-Link map for a scalaSeq instance that was on the track before the update. The SDK says: after an update, remove the plugin from the track and add it again. Where the MPC keeps the old map is not known. Verified (2.0.3): after the plugin was removed and added again, the Q-Links were correct.
- After each update of scalaSeq, remove it from its track and add it again.

## 2.0.0, not tested on the MPC yet

- The piano roll and all touch gestures are tested on a computer only. The touch method (ResetOnGestureEnd) and two-finger touch are tested on the MPC One G2 with the touchProbe test plugin.
- The header names and the bank titles of the SEQ page are Name labels with a fixed name (WithName). Check that they show on the G2.
- At most 32 notes on the screen are drawn. Zoom in to see the others.
- The velocity bars use a picture that goes below the lane; the MPC must clip it at the bottom of the page. Not checked on the device.
- The knob ranges (64 values or fewer) must not skip values. Check: turn Note one click at a time.
- With more than 64 degrees in the scale mask, the Degree knob cannot reach each degree. Use Period and a smaller mask, or touch.
- Move covers 64 snap steps from the start of the bit (Snap 1/8: 8 steps). Touch moves a note anywhere.
- A press at the exact left or bottom edge of a touch area counts only when the finger moves (the value 0 means "no finger").
- Knob lag (reported with 1.5.0): not checked again.
- CPU: the engine runs per sample. An event-based engine is planned after the timing fix.

## Limits of version 1.0.0

- Monophonic, as the Max version. A separate 3-voice version is planned.
- The modulation inputs of the Max version (length, direction, rate, range start, range end, chance scale) are not available. They are planned after a study of the modulation options of the MPC.
- No import or export of the `uPGseq_<name>.json` files of the Max version.
- No .kbm keyboard mappings: each row is one scale degree. Pads enter the degrees of the 16 visible rows.
- MIDI goes out once each audio block (about 1.3 ms at 64 frames), not at the exact sample.
- A GLIDE must stay inside the bend range of the target (Bend Up, Bend Down). If it goes outside, the note starts again at the new pitch.
- Sustain on keygroup targets: see Scala Retuner's known issues (the MPC ignores pedal up on keygroup tracks). scalaSeq does not forward CC64.

## The audio crackled while you dragged the roll (before 3.1.0)

- When you drag the roll (for example the row labels), the MPC redraws the screen. Measured on the MPC One G2: the MPC's screen thread used 30-56 % of a core, and its audio thread did up to twice its normal work. scalaSeq's own audio work stayed at 6 % of a block or less.
- 2.4.1 sends display changes every 50 ms at most (was 16 ms). Measured: the MPC's screen thread stayed at 12-56 % of a core and its audio thread at 8-19 % during the drag, and the audio still crackled. So the update rate of scalaSeq is not the cause.
- Measured with the trace build (`--define SCALASEQ_TRACE=1`, see src/trace.h and tests/trace_report.py):
  - scalaSeq's own audio work stayed at 0.11 ms or less for each block, also during a drag.
  - Each display change that scalaSeq reports to the MPC makes the MPC call the next audio blocks later. A test without a drag (the rows moved 20 times each second, about 1,000 reports each second) gave 18-20 late blocks each second (4.8 ms instead of 2.9 ms), and no audible crackle.
  - A real drag gave late blocks of up to 6.3 ms and a crackle. Late blocks of about 4.8 ms were not audible.
  - One row step sends about 147 display changes with 16 notes, because the notes change display slots when a note scrolls in or out of view.
- 3.1.0 sends at most 6 display changes each 10 ms (the fix for the same clicks in gestureSeq, where it
  removed them). On the MPC One G2, the crackle is no longer heard with 3.4.1. The audio blocks were not measured again.
- Not known: if a drag on other controls (another plugin, the MPC's own screens) also makes the audio crackle.

## Mask pads (2.6.0)

- Not tested on the MPC. The pads are Button widgets with the degree text (a Name label with WithName) under them; the Open MPC project found that labels on top of buttons take the taps. percSeq 1.0.1 uses the same pads on its POOL page; also not yet confirmed on the MPC.

## Lists and faders (2.6.0)

- Not tested on the MPC: the drawn lists (Button radio groups in custom components, shown with a visibility rule on "List Open"). The button texts are pictures drawn with the Mac's Helvetica font.
- The MPC's own list overlay opens empty for these plugins (seen with percSeq on the MPC One G2).

## Text sizes and step controls (2.7.0)

- Not tested on the MPC. The SDK docs give the font height in pixels but do not say if it is the em size or the ascent plus descent of the font. The text widths were measured with Titillium Web (the MPC's font) for both cases. In the em case, the fader names and values fit only because each uses the full slot width; Root Tune (-100.0) can touch its name in that case.
- The < > buttons are momentary parameters (Note Prev/Next, Move Prev/Next, Len Prev/Next): the button sets the parameter on, the plugin steps the value and sets it back to off. Not known: if a fast double tap on the MPC gives two steps.
- A Q-Link turn on Hit, Move, Length or Row can still give a value the plugin does not use; the plugin writes back the value it uses (as before). There is no fader handle now, so nothing springs back on the screen.
- Host simulator: with some random seeds the state round trip reports a parameter that the plugin sets on load by design (seed 1234 with the transport playing: Play X, the playhead display). Not caused by this version as far as the code shows; the 1.1.0 build was not run again with the same seeds to compare.

## Ratio rates, locks and lanes (2.8.0)

- Not tested on the MPC.
- The lane bars and the velocity bars are XYPad markers with pads twice the lane height (as the velocity bars before); the lower half is under a mask and under the LANE controls. The validator warns that these pads overlap the Q-Link frames (accepted).
- COPY / PASTE / CLEAR: the copy is held in memory only (not in the project). PASTE waits for the next audio block if another instance is copying at the same moment.
- Host simulator: with some seeds the state round trip reports a one-touch button (Copy, Paste, Clear Bit, the < > buttons) as not restored: the plugin sets them back to off on load (by design).
- Not known: if WithName titles on generated faders (Steps, Fine on LANE) show on the G2.
- The host simulator lists choices that look like numbers (Ratio) as a float; the skin script uses its own ratio list.
- Not measured on the MPC: the display traffic of a lane redraw (up to 64 bars per page).
- SETUP: in the em font case, "Steps/Page" and its value ("16 st") touch.
- Lanes and the rate mode are stored per bit (user choice); Rate itself is one setting for all bits.

## Tests

- The plugin test "MPC song position pattern" failed sometimes on a busy computer: it waited 2.5 ms of real time for the MIDI thread after each block, and a late MIDI thread put a note on the next block. Now the test reads the sample of each note-on on the audio thread and does not wait. The notes must be within 16 samples of the grid. The result does not change with the load of the computer.

## Port settings

- Measured on the MPC One G2: with Global on for "scalaSeq MIDI Out", selecting the scalaSeq track made a MIDI loop (pads blinking, broken sound). See "The port settings on the MPC" in the README.

## SEQ page touch cells

- Not tested on the MPC. The cells have the same structure as the generated faders (a container that selects the Q-Link column at a touch, with a knob inside). On the G2 those faders select their column.
- Measured on the G2: a Knob of type ValueSlider draws no value text. The value is now a Label under the knob.
- Not known: if a vertical drag on the (invisible) ValueSlider knob changes the value on the G2.
- Not known: if a drag on a value that the plugin limits jumps. Thus Note, Move and Length have no drag.
- Not known: if 34 px values fit the 68 px columns. Long values (for example 1/16T) can be clipped.

## Kept notes

- Kept notes count toward the limit of 256. When the limit is reached, a new note cannot be added, and a cut note may stay cut (its full-length copy does not fit).
- A kept note that comes back over a note you added meanwhile at the same place can overlap it. Not tested.
- Not tested on the MPC.
- Host simulator, seed 99: the state round trip sometimes reports the Row Line display values (2 of 26 runs; the 2.8.0 build: 0 of 26), and the re-saved chunk differs from the first (same size). The Row Lines are display positions that the plugin computes. The cause is not known: the kept notes, the Range End rule or the Kept Text parameter. To find out: run seed 99 50 times with each change switched off in turn.

## Page and Q-Link redesign

- One turn of a list or TARGET Q-Link without a pause moves at most about 64 steps from the middle of its range. Then stop for 1 second and turn again.
- Measured on the MPC One G2: the Q-Link button stops on every column of a page, also on a column with no controls (its 4 knobs then do nothing). The tab bar shows 5 page buttons; the other pages are behind > and <.
- Seen on the MPC One G2: the MPC draws an orange "Q" badge at the top-left corner of the active Q-Link frame. It covered the bank title on the SEQ panel and the first letter of the top control on the other pages. The badge size (about 45 x 34 px) is estimated from a photo, not measured. The frames now start 36 px above the top control. Not yet seen on the MPC.
- Sub-pages (MASK 2 under MASK: push the same page button again) work on the MPC One G2. The skin scripts keep a switch (SUBTABS = False) that gives each page its own button.
- Not tested on the MPC: the LANE drawing knobs (Lane Step, Lane Value), the cursor marker and the STEP / VALUE (or NOTE / VEL) controls in column 1 (before, the knobs worked on the MPC One G2 but had no names on the screen); the taller Snap pads; the CHANCE header strip; the DELETE button.
- "Clear All Ops" measures 178 px in Titillium Web at 34 px; the switch name box is 170 px. "RATCH" measures 71 px in the 64 px boxes of the SEQ panel and shows in full on the MPC (user photo), so the name probably shows too. Not seen on the MPC.
- The Q-Link frames do not have the same gap on every side (the validator warns "sits unevenly"): the room above is for the Q badge. On LANE, the frame of column 1 encloses only the settings; knobs 1-2 (Lane Step, Lane Value) have no control on the screen.
- DELETE has no Q-Link (a knob turn must not delete), so knob 4 of its column does nothing.
- Host simulator, seed 1: the state round trip sometimes reports View Low and the Row Line display values. The last commit before the redesign: 4 of 12 runs; this version: 1 of 12. Not caused by the redesign.
- The LANE lane has its own x scale (lane x = roll x * 918 / 880, from x 343). Not seen on the MPC.

## Ratchet hits of the selected note

- Not tested on the MPC. The hits are 292 new markers (4 brightness steps x 8 hits x 9-10 pieces), each a display parameter. Not measured: the display traffic when the selection or RATCH, DUTY or FADE changes (only the markers that move are sent).
- 4 brightness steps are coarse: with FADE +50 and RATCH 4, hits 2-4 (velocities 21, 5 and 1 %) all show at the dimmest step.

## Performance

- Host simulator with --playing, seed 1234: the state round trip reports Play X (the playhead marker): the plugin writes it every block while playing. The same before the 2.9.0 changes (checked with that build). By design.
- CPU on the MPC is not measured. The numbers in the README are from the desktop.
- Seen on the MPC One G2: the MPC cuts a control at the edge of its container (the tall Snap pads ran 19 px below their slot-sized container and were cut in half). Fixed by a taller container. Not known: whether the page itself shows all 628 px; the CHANCE page's bottom faders (moved 17 px down) end at about y 621: not yet seen on the MPC.
- Not yet seen on the MPC: the note COPY and PASTE buttons of the SEQ header.
- Not yet seen on the MPC: the SEQ header buttons as the top layer (fix for buttons that could not be pressed).

## Direct parameters with paramBridge

1. Not tested on the MPC yet: the ASSIGN page, LEARN, the lanes and locks with real targets, and the skin.
2. paramBridge is an add-in for the MPC app. The current paramBridge is for MPC OS 3.11.0.12 (Gen 2) only (paramBridge 0.5.0 and older: MPC OS 3.10.1.12 only). On any other build it does not start, and lanes, locks, PARAM, P MAX and the MATRIX rows set nothing.
3. A lock goes out 3 ms before its note: the engine runs 3 ms ahead and holds the notes until their sample, as in percSeq. paramBridge needs up to about 3 ms. Not measured on the MPC: if each lock acts before its note starts.
4. LEARN takes the first parameter that changes anywhere on the normal tracks. A parameter that moves by itself can be taken by mistake.
5. Built-in MPC plugins (for example OPx-4, Solina) show no parameter names: the PARAM list shows numbers only. Use LEARN to assign their parameters: touch LEARN, then move the parameter on the MPC.
6. Keygroup tracks have PARAM lists (Target KG 1-KG 128 or Prog; see the README). CV tracks have a PARAM list (CV Out 1 to CV Out 8); LEARN also works. MIDI and audio tracks: which of their parameters paramBridge can set is not known (not measured). The PARAM list shows "TODO" for them.
7. Long texts in the ASSIGN lists can be wider than a row (286 px at 34 px). What the MPC does with them (cut or shrink) is not checked on the MPC.
8. The assign panel, its amber rows and the PARAM and P MAX operations are not tested on the MPC yet. The skin validator warns that the panel crosses the Q-Link frames of LANE and LOCK; the panel hides the frames while it is open (as the pop-up lists do).
9. A PARAM or P MAX value goes out 3 ms before its note, as the locks. paramBridge needs up to about 3 ms.
10. The "empty" text for a plugin track without a plugin is not covered by a test.
11. The scroll hint numbers: LOCK 15 is what the user saw on the MPC; LANE 14 and the sub-page 5 / 9 are converted the same way (page x 4 + knob), not checked on the MPC.
12. Track numbers go up to 64. The MPC counts returns, submixes and outputs after the tracks. In a project with more than about 36 tracks, some of them are not in the TRACK list.
13. Some effects change their parameters while they run (for example when you load another effect in a slot of vastFX). A target keeps the number of the parameter. It can then control a different parameter and still show the old name. Touch POPULATE and pick the target again.

## LEARN on keygroup and CV tracks

- LEARN watches keygroups 1-16 only (user decision: CPU). A move on keygroup 17-128 is not found.
- LEARN ignores a value that changes by itself in the first 0.3 s after LEARN is switched on. A value that changes by itself more slowly (for example a playhead display at a slow step rate) can still be taken. Workaround: switch LEARN off and on again.
- CV tracks have a PARAM list: CV Out 1 to CV Out 8. LEARN also works. Keygroup tracks have PARAM lists; with a paramBridge older than API version 6 (paramBridge 0.7.0), they also work only with LEARN. MIDI and audio tracks still show "TODO".
- MIDI and audio tracks are not supported (user decision).
