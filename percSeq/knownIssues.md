# Known issues

## Selection and UNDO

- These functions are not tested on the MPC: the tools, the selection, the header buttons, UNDO and the group
  edits. Unit tests, the host simulator and a replay of touches from the MPC One G2 tested them.
- Not measured on the MPC: when the selection becomes empty, do the knobs and faders show "-" immediately? Only
  their text changes, not their value. The CPU time of these text updates is also not measured.
- The plugin cannot see two fingers that are less than 40 px apart.
- The touchProbe log of the MPC One G2 shows one finger that moved 34 px between two touch reports. A faster
  movement stops the touch at more than 40 px between two reports. This applies to ERASE and to the box. Not
  measured: the speed of a real fast movement.
- Not measured on the MPC: the CPU time of UNDO. Each edit copies approximately 70 KB of hit lists on the audio
  thread. The UNDO steps use approximately 630 KB for each instance.
- "SEL n" with 4 digits can be wider than its box of 92 px.
- If no hit is selected and the Hit knob is at its lowest value, you cannot turn it down to select the last hit.
  Use Hit <.
- Host simulator: with some seeds, the state check fails for "Mark X n". Seed 1234 fails for Mark X 4, 9 and 24.
  This is correct. The project does not keep the selection, so the brackets are hidden after a load.

## seqSwitch

- Not tested on the MPC: the switch by a seqSwitch command. Tested in the unit tests only.

## Not tested on the MPC

- **First check on the MPC:** do the pads of a drum track play the notes of "percSeq MIDI Out"? In the CC test a drum track did not play the notes of a test program on the same ALSA path (the cause is not known). scalaSeq's notes on this path play on keygroup and OPx-4 tracks. Check the Track switch of the port (Preferences → MIDI), the MIDI Input Channel and MIDI Monitor of the drum track, and which pad note 36 plays.
- **Status (2.4.0):** tested in the unit tests and the host simulator. Some parts are seen or measured on the MPC One G2 (see the items in this file).
- 1.0.0 on the MPC One G2: the SEQ page button did not react, the audio crackled at each touch or Q-Link edit, Q-Links sometimes stopped, touches sometimes gave no note, and the Q-Link status pop-up stayed open. Cause not proven. Measured offline: one touch on a hit made 51 display reports, one scroll step 252 (scalaSeq: about 23 for a jump). 1.0.1 draws 32 hits. The display reports go at most 6 each 10 ms.
- 1.0.1 had 1,145 parameters (scalaSeq had 1,298). 2.3.0 has 1,973 parameters.
- Seen on the MPC One G2: the row labels draw (the square and the note). The grey row number does not show at the left of the label (not known why: covered by the square, or cut). The row numbers at the right of the roll show. Not checked: the per-row playheads.
- Seen on the MPC One G2: the ROW page shows "Row" for the Sel Row knob (WithName and DisableCoarseIncrement together work).
- Seen on the MPC One G2: the ROW row pads draw with their numbers, and the selected row is lit. Not checked: a touch on them, and the POOL pads.
- Not yet seen on the MPC: Max Steps, Restart and Restart Rate (SETUP page), and the shade after each row's end (SEQ) and after the played lane steps (LANE). The shade is one picture per row in a container of the roll's size; that the container clips it at the roll edge rests on the cut Snap pads seen on the MPC One G2.
- Not yet seen on the MPC: the ROW header CHANCE OP CCs with the labels REV CC, OP CC, OP REST, and the POOL header.
- Not yet seen on the MPC: the fix for hits seen for a moment while editing on the SEQ page. The desktop test shows no wrong bars between display passes. A scroll, a zoom or a bit switch still moves most bars and takes several passes (6 reports each 10 ms), so the screen can show a mix of old and new bars for up to a few hundred ms.
- Q-Links that seem stuck (on every page, mostly just after a page change, a turn changes nothing for a while, then the knob works): cause unknown. A trace on the MPC (after the plugin was removed and added again) showed every turn arriving at percSeq at once, on every page tested (HIT, SEQ, CHANCE, LANE, LOCK; 21 parameters, about 1,700 writes), and the user saw no dead knobs in that test. Not proven: that the old Q-Link assignments in the project caused it. If it comes back: note the page and knob and whether the plugin was added again after the update. A desktop sweep set each of the 88 Q-Link parameters one step up and down, stopped and playing: all held, except intended limits: Row does not move a hit to a row where it does not fit; Amount stays 0 for an operation without an amount; Clear Ops is a button. Not yet known which page and knob, and whether the project still has the Q-Link assignments from before the Q-Link redesign of 1.4.0 (remove the plugin and add it again).
- Not known: the default pad notes of a new drum track, and if the "Chromatic C1" pad note map starts at note 36.
- CPU on the MPC is not measured. Host simulator (desktop): about 0.5 % of a block with hits in all 16 rows.
- Not known: what the MPC does with automation recorded before 2.2.0 on a parameter that can no longer be
  automated. Not tested on the MPC.

## SMP REV and CC

- Not measured by listening: if the SMP REV or CC target acts on that same hit. percSeq sets the target 3 ms before the note of the hit (see "Direct parameters with paramBridge", item 4).
- The MPC stores the settings of a MIDI input port (Track, Control) under the ALSA client number of the port, not under its name (seen in /data/Settings/MPC/MPC.settings). If the client number of "percSeq MIDI Out" changes (for example another plugin with a MIDI port loads first), the MPC can show it as a new port without your settings.
- percSeq remembers the last SMP REV and CC state it set for each row. When the MPC stops, it sets the REV target back to 0 (forward) and the CC target to CC Rest. A jump or a bit switch does not reset them.

## Timing

- Notes go out once for each audio block, as in scalaSeq (resolution one block, 2.9 ms at 128 frames).
- All rows run half a step ahead of the song. After a jump, a bit switch or a Reset, the rows catch up over this half step in 64 sub-ticks (1/128 step).
- The FLAM grace hit of the first hit after a jump or switch is dropped (its time has passed).
- In the unit tests some messages go out one sample after their exact time (floating-point rounding at step boundaries).

## Rows

- Rows without hits move their playhead once per audio block. At 512-frame blocks and more than 320 bpm, a 1/64 row without hits can skip a step on the screen (display only).
- SND NEXT looks forward in each row's play range. It does not look at Direction, jumps or chance operations.
- Two rows that play the same note at the same time: percSeq sends a note-off before the second note-on, and one note-off after the last hit ends.

## Row on/off and step squares (1.1.0)

- Not tested on the MPC. The off-row shade appears through a visibility rule (IndexedEnabling on the row's On parameter) and the step squares use constant XYPad y values (Fixed handles with values other than 0); both are documented in the SDK but not yet used by scalaSeq or percSeq on the G2.
- The step squares move once per step of each row, as the red lines did, but at most 15 times per second while the MPC plays (2.3.0). Before 2.3.0: about 120 screen updates per second while playing (offline, 8 rows of 1/16 at 120 bpm). Cadenza, another plugin, keeps this under 80 per second.

## Lists, faders and pages (1.1.0)

- Not tested on the MPC: the drawn lists (Button radio groups in custom components, shown with a visibility rule on "List Open"), the < > and FOLLOW buttons and the page flips. The button texts are pictures drawn with the Mac's Helvetica font.
- The MPC's own list overlay (double-tap on a list control) opens empty for this plugin (seen on the MPC One G2; also reported by the Open MPC project). The drawn lists replace it.
- A page flip redraws all hits in view: about 210 display reports for 8 rows with hits; at 6 reports per 10 ms the page needs about 0.35 s to draw completely.

## Text sizes and step controls (1.2.0)

- Not tested on the MPC. The SDK docs give the font height in pixels but do not say if it is the em size or the ascent plus descent of the font. The text widths were measured with Titillium Web (the MPC's font) for both cases. In the em case, the fader names and values fit only because each uses the full slot width.
- The < > buttons are momentary parameters (Hit Prev/Next, Row Prev/Next, Move Prev/Next, Len Prev/Next): the button sets the parameter on, the plugin steps the value and sets it back to off. Not known: if a fast double tap on the MPC gives two steps.
- A Q-Link turn on Hit, Move, Length or Row can still give a value the plugin does not use; the plugin writes back the value it uses (as before). There is no fader handle now, so nothing springs back on the screen.
- Host simulator: with some random seeds the state round trip reports a parameter that the plugin sets on load by design (seed 1234: List Open, which closes on load; seed 1: Range End, which is limited to Steps). Not caused by this version as far as the code shows; the 1.1.0 build was not run again with the same seeds to compare.

## Ratio rates, locks and lanes (1.3.0)

- Not tested on the MPC.
- The lane bars and the velocity bars are XYPad markers with pads twice the lane height (as the velocity bars before); the lower half is under a mask and under the LANE controls. The validator warns that these pads overlap the Q-Link frames (accepted).
- COPY / PASTE / CLEAR: the copy is held in memory only (not in the project). PASTE waits for the next audio block if another instance is copying at the same moment.
- Host simulator: with some seeds the state round trip reports a one-touch button (Copy, Paste, Clear Bit, the < > buttons) as not restored: the plugin sets them back to off on load (by design).
- Not known: if WithName titles on generated faders (Steps, Fine on LANE; CC Num until 2.3.0) show on the G2.
- The host simulator lists choices that look like numbers (Ratio) as a float; the skin script uses its own ratio list.
- Not measured on the MPC: the display traffic of a lane redraw (up to 64 bars per page).
- A lock uses the matrix rows of the lock of the row whose sound plays (a SND operation can change the row); my choice, as the CC operation.

## Port settings

- Measured on the MPC One G2: with Global on for "percSeq MIDI Out", selecting the percSeq track made a MIDI loop (pads blinking, broken sound). See "The port settings on the MPC" in the README.

## SEQ page touch cells

- Not tested on the MPC. The cells have the same structure as the generated faders (a container that selects the Q-Link column at a touch, with a knob inside). On the G2 those faders select their column.
- Measured on the G2: a Knob of type ValueSlider draws no value text. The value is now a Label under the knob.
- Not known: if a vertical drag on the (invisible) ValueSlider knob changes the value on the G2.
- Not known: if a drag on a value that the plugin limits jumps. Thus Hit, Row, Move, Length and Sel Row have no drag.
- Not known: if 34 px values fit the 68 px columns. Long values (for example 1/16T) can be clipped.
- Not known: if the row number and the note (two labels side by side) fit on the SEQ row labels at the left of the roll (30 px for the note). Measure on the MPC.

## Kept hits

- Kept hits count toward the limit of 64. When the limit is reached, a new hit cannot be added, and a cut hit may stay cut (its full-length copy does not fit).
- A kept hit that comes back over a hit you added meanwhile at the same place can overlap it. Not tested.
- Not tested on the MPC.
- "+N kept" uses the 66 px "more" label: "+10 kept" and longer can be clipped. Not measured.

## Page and Q-Link redesign

- One turn of a list or TARGET Q-Link without a pause moves at most about 64 steps from the middle of its range. Then stop for 1 second and turn again.
- Measured on the MPC One G2: the Q-Link button stops on every column of a page, also on a column with no controls (its 4 knobs then do nothing). The tab bar shows 5 page buttons; the other pages are behind > and <.
- Seen on the MPC One G2: the MPC draws an orange "Q" badge at the top-left corner of the active Q-Link frame. It covered the bank title on the SEQ panel and the first letter of the top control on the other pages. The badge size (about 45 x 34 px) is estimated from a photo, not measured. The frames now start 36 px above the top control. Not yet seen on the MPC.
- Sub-pages (RATE under ROW: push the same page button again) work on the MPC One G2. The skin scripts keep a switch (SUBTABS = False) that gives each page its own button.
- Not tested on the MPC: the LANE drawing knobs (Lane Step, Lane Value), the cursor marker and the STEP / VALUE (or HIT / VEL) controls in column 1 (before, the knobs worked on the MPC One G2 but had no names on the screen); the short Lock fader (a film strip rendered with the SDK kit code, 150 px) with ASSIGN at its right; the taller Snap pads; the CHANCE header strip; the DELETE button.
- "Clear All Ops" measures 178 px in Titillium Web at 34 px; the switch name box is 170 px. "RATCH" measures 71 px in the 64 px boxes of the SEQ panel and shows in full on the MPC (user photo), so the name probably shows too. Not seen on the MPC.
- The Q-Link frames do not have the same gap on every side (the validator warns "sits unevenly"): the room above is for the Q badge. On LANE, the frame of column 1 encloses only the settings; knobs 1-2 (Lane Step, Lane Value) have no control on the screen.
- DELETE has no Q-Link (a knob turn must not delete), so knob 4 of its column does nothing.
- Host simulator: with some random seeds the state round trip still reports a one-touch button or Range End as not restored. By design, as before (see "Ratio rates, locks and lanes").
- The LANE lane has its own x scale (lane x = roll x * 918 / 880, from x 343). Not seen on the MPC.

## Ratchet hits of the selected hit

- Not tested on the MPC. The hits are 292 new markers (4 brightness steps x 8 hits x 9-10 pieces), each a display parameter. Not measured: the display traffic when the selection or RATCH, DUTY or FADE changes (only the markers that move are sent).
- 4 brightness steps are coarse: with FADE +50 and RATCH 4, hits 2-4 (velocities 21, 5 and 1 %) all show at the dimmest step.

## Performance

- CPU on the MPC is not measured. Desktop, 16 rows of hits: 17 us per block (median). The MPC One G2 is aarch64 (Cortex-A55); the SDK gives no factor for it (its factor of 15-25 is for the 32-bit Cortex-A17). Since 1.4.0 an idle row ticks once per block; a row with a hit sounding (or with SND NEXT anywhere in the bit) still ticks every sample, so a dense pattern costs as before (desktop: about 20 us per block). Skipping inside a sounding hit would sum its time differently and could move a gate edge by one sample: not done.
- Seen on the MPC One G2: the MPC cuts a control at the edge of its container (the tall Snap pads ran 19 px below their slot-sized container and were cut in half). Fixed by a taller container. Not known: whether the page itself shows all 628 px; the CHANCE page's bottom faders (moved 17 px down) end at about y 621: not yet seen on the MPC.
- Not yet seen on the MPC: the hit COPY and PASTE buttons of the SEQ header.
- Host simulator with --playing: the state round trip sometimes reports a playhead display value (Cell X, the current step cell): the plugin writes it every block while playing, as Play X in scalaSeq. Without --playing the test passes.
- Not yet seen on the MPC: the SEQ header buttons as the top layer (fix for buttons that could not be pressed).

## Direct parameters with paramBridge

1. Not tested on the MPC yet: the ASSIGN page, LEARN, the lanes and locks with real targets, and the skin.
2. paramBridge is an add-in for the MPC app, for MPC OS 3.11.0.12 (Gen 2) only. On any other build it does not start, and lanes and locks set nothing.
3. LEARN takes the first parameter that changes anywhere on the normal tracks. A parameter that moves by itself (an LFO on a plugin, automation) can be taken by mistake.
4. A lock goes out 3 ms before its hit. That paramBridge's changes reach the sound before the hit is measured only as "the MPC stores the value within about 3 ms", not by listening.
5. With paramBridge 0.8.0 or later, the PARAM lists of drum pads, keygroups and programs show only the parameters that paramBridge permits for that kind of target. With an older paramBridge: the Param knob shows the MPC parameter list by index. For pad targets the list shows the pad parameters (ids 512-553); Tuning, Filter Cutoff and Level are measured on the MPC, the others are not. For Prog the list shows all other ids of the MPC's parameter table; which of them act on a program is not measured (some are track and clip actions).
6. Built-in MPC plugins (for example OPx-4, Solina) show no parameter names: the PARAM list shows numbers only. Use LEARN to assign their parameters: touch LEARN, then move the parameter on the MPC.
7. MIDI and audio tracks: which of their parameters paramBridge can set is not known (not measured). The PARAM list shows "TODO" for them. CV tracks: the PARAM list shows "use LEARN". Keygroup tracks have PARAM lists (paramBridge 0.7.0 or later).
8. Long texts in the ASSIGN lists can be wider than a row (286 px at 34 px). What the MPC does with them (cut or shrink) is not checked on the MPC.
9. The assign panel and its amber rows are not tested on the MPC yet. The skin validator warns that the panel crosses the Q-Link frames of LANE and LOCK; the panel hides the frames while it is open (as the pop-up lists do).
10. The "empty" text for a plugin track without a plugin is not covered by a test (the test has no such track).
11. The scroll hint numbers: LOCK 15 is what the user saw on the MPC; LANE 14 and the sub-page 5 / 9 are converted the same way (page x 4 + knob), not checked on the MPC.
12. Track numbers go up to 64. The MPC counts returns, submixes and outputs after the tracks. In a project with more than about 36 tracks, some of them are not in the TRACK list.
13. Some effects change their parameters while they run (for example when you load another effect in a slot of vastFX). A target keeps the number of the parameter. It can then control a different parameter and still show the old name. Touch POPULATE and pick the target again.

## LEARN on keygroup and CV tracks

- LEARN watches keygroups 1-16 only (user decision: CPU). A move on keygroup 17-128 is not found.
- LEARN ignores a value that changes by itself in the first 0.3 s after LEARN is switched on. A value that changes by itself more slowly (for example a playhead display at a slow step rate) can still be taken. Workaround: switch LEARN off and on again.
- CV tracks: assigning works only with LEARN; the PARAM list shows the assigned parameter or "use LEARN". Keygroup tracks: with paramBridge 0.7.0 or later the PARAM list shows the parameters; with an older paramBridge, only LEARN. MIDI and audio tracks still show "TODO".
- MIDI and audio tracks are not supported (user decision).
