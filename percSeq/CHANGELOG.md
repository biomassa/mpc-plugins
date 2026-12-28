# Changelog

This file records all notable changes to percSeq.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [2.5.0] - 2026-12-29

### Added

- CV outputs in the PARAM list: on a CV track, PARAM shows CV Out 1 to CV Out 8. The two outputs of a socket are together:
  1 and 5, 2 and 6, 3 and 7, 4 and 8. LEARN still works. A learned parameter that is not a CV output has its own row
  after the outputs.

## [2.4.0] - 2026-12-26

### Added

- Insert effects can be targets. Pick a track, then turn TARGET past Prog: Insert 1 to Insert 4 with the name of the
  effect. Empty inserts are skipped. PARAM shows the parameters that can be automated, also for the MPC's own effects.
- Returns, submixes and outputs are in the TRACK list, after the tracks, if they have an insert effect.
- LEARN also finds a control that you move on an insert effect.
- If a different effect is in the insert, the plugin sends nothing and shows "? <effect>". The target works again when
  the effect is back in that insert.
- This needs paramBridge 0.9.0.

## [2.3.1] - 2026-12-22

### Changed

- MATRIX page: one click of a Q-Link changes AMT and VIA AMT by 1.

### Fixed

- The Q-Links that scroll the TRACK and PARAM lists could move a list in the wrong direction when you turned back, and
  could miss slow clicks. Now one click moves one row, and one click of the PARAM page knob moves one page.
- MATRIX page: the Q-Link that steps the TARGET of a row had the same fault. Now one click is one parameter.
- MATRIX page, with the TARGET panel open: the four Q-Links of a row (TRACK, PARAM, TARGET, LAYER) had the same fault,
  and some did not move when SOURCE, AMT or VIA AMT was at its first or last value.

## [2.3.0] - 2026-12-21

### Added

- BITS page: the second page of the SEQ key (push SEQ again). The header shows BIT and its number. 32 tiles in 4 rows
  of 8 show the bits: the playing bit is amber, a bit that waits for the bar line is blue. Touch a tile to select its
  bit, as the Bit knob does. Q-Link 13 is Bit.
- COPY, PASTE and CLEAR at the top of the BITS page. COPY copies the bit that BIT shows (one touch). PASTE and CLEAR
  are modes: see Changed.
- A tile flashes for 1 s after a paste (green) or a clear (red).
- MATRIX page (before SETUP): 32 rows for each bit, on 8 pages of 4 rows, as the Mod Matrix page of the MPC (Track
  Edit). Each row has SOURCE, AMT, TARGET, DIR, MIN, MAX, VIA SOURCE, AMT (of VIA), SHAPER and AMT (of SHAPER). One
  touch on SOURCE, VIA SOURCE, SHAPER or TARGET opens its list or the TARGET panel. MIN and MAX: drag the number. DIR:
  a touch switches it. The page numbers and a strip at the left of each row are orange for a used row, green for an
  empty row. MATRIX Q-Links: each shown row is a bank (the top row is bank 1): SOURCE, AMT, TARGET, VIA AMT.
- MATRIX sources: the lanes L1-L4, Lock 1-8, REV (SMP REV) and CC of a row ("R5 L1" = lane 1 of row 5), and the
  same of all rows ("All L1" = lane 1 of the row that plays). The SOURCE list shows None, All rows, the selected row
  (for example Row 5) and Other rows (Row 1-16). The back arrow goes back to the list before.
- Search in the PARAM list of the ASSIGN panel and the ASSIGN sub-page: touch the SEARCH field right of the PARAM
  heading. A keyboard opens (letters, 123 / ABC for the digits, DEL, SPACE, CLEAR). The list shows only the
  parameters whose name contains the text (any case). DONE closes the keyboard and keeps the text. "no match": no
  parameter name contains the text.
- LAYER knob under the TRACK list (drum and keygroup tracks, while Target is a pad or a keygroup): Pad or Keygroup,
  Layer 1-8, All Layers. The PARAM list follows LAYER. All Layers writes the parameter on all 8 layers. This needs
  paramBridge 0.7.0 or later. Q-Links: MPC Q-Link 7 (ASSIGN sub-page), 6 (LANE panel), 12 (LOCK panel).
- Keygroup tracks: Target selects Prog or KG 1-128, and the PARAM list shows the parameters (paramBridge 0.7.0 or
  later). Before, keygroup tracks needed LEARN.
- With paramBridge 0.8.0 or later, a target follows its track when you add, delete or move tracks, and when you rename
  the track. If no track has the name of the target's track, the target shows "? " and the name (for example
  "? Drum 001") and percSeq sends nothing to it. The target works again when a track with that name comes back.
  percSeq reads the parameter names again when the track list of the project changes.

### Changed

- PASTE and CLEAR are modes. A touch on PASTE or CLEAR switches the mode on (lit) and the other mode off. A second
  touch switches it off. While PASTE is on, a touch on a tile puts the copy into that bit. While CLEAR is on, a touch
  on a tile clears that bit. The selected bit does not change. The playing bit changes at once. Before, PASTE and
  CLEAR were on the SETUP page, needed two touches within 3 s and changed only the selected bit.
- The targets of the lanes, the locks, SMP REV and CC are MATRIX rows. ASSIGN (LANE, LOCK, CHANCE > ASSIGN) edits the
  matrix row of the slot: the row with the source of the selected row ("R5 Lock 3"), else the row with the All rows
  source ("All Lock 3"). If there is no such row, percSeq makes one in the first free row when you pick a parameter,
  use LEARN or touch ALL ROWS. The panel title is "MOD n TARGET" (n = the matrix row), or "MOD TARGET" before the row
  exists. If all 32 rows are used, the status shows "MATRIX full (32 rows)".
- ALL ROWS gives the matrix row the All rows source of the slot: one row then serves all 16 rows. Mode Off on it
  clears it for all rows. Before, ALL ROWS copied the target to the slot of every row.
- Mode Off on a matrix row that ASSIGN made, with no target and with the default settings, makes the row free again.
- The rows on one target add their values from 0. The sum stays in 0-1000. A row with the default settings sends the
  value of its source. "from 0" under the title of the TARGET panel and under the TARGET heading of the MATRIX page
  shows this.
- Row Pad: the target is the pad of the source's row ("R5 ..."), or, for an All rows source, the pad of the row that
  plays.
- A project that was saved with 2.2.0 or before loads without the targets of the lanes, the locks, SMP REV and CC.
  Assign them again.
- COPY and PASTE copy the MATRIX rows with the bit.
- The TRACK list shows 4 rows. The LAYER knob is under it. The hint in the panel shows one line for each Q-Link.
- With paramBridge 0.8.0 or later, the PARAM lists of drum pads, keygroups and programs show only the parameters that
  paramBridge permits for that kind of target. With an older paramBridge, the lists are as before.
- While the MPC plays, the playheads of the SEQ page move at most 15 times per second, so that edits show sooner.
- A new percSeq instance takes the lowest free number for its name and its MIDI port ("percSeq", "percSeq 2" ...).
  The number is free again when you remove the instance. Before, the number only went up while another instance
  stayed loaded.
- The texts in the pictures use the Titillium Web font. The grey texts are now white.
- Small buttons react to a touch in an area of 48 px or more around them.

### Removed

- COPY, PASTE and CLEAR on the SETUP page. They are on the BITS page now.
- Parameters without a function: Rev CC, CC Num, Lane CC, Lock CC 1-4, the SEND buttons (Send Lock 1-4, Send Lane,
  Send Rev CC, Send CC Num), Track Pick, Param Pick, Track Up / Down and Param Up / Down.

### Fixed

- LOCK page: with the ASSIGN panel open, a touch on the panel above an ASSIGN button of the page could open the panel
  of that lock (for example a touch on a TRACK row opened the panel of Lock 5).
- The names of the Lock and Lane targets could show the targets of another row or bit after a change of the
  selected row or bit.
- SND NEXT could take a hit after Max Steps, which does not play.
- A change with the Lane Value knob (VEL lane) made no UNDO step.
- The copy for the project could miss the last edit of a bit that you edited just before a bit switch.
- Two project loads in a row, or a damaged project, could load a mix of old and new data.
- A seqSwitch command for the next bar line did not occur when that bar line was the end of the MPC's loop: percSeq
  waited while the loop played.
- A seqSwitch command for the next bar line could come early or late while the tempo changed.

## [2.2.0] - 2026-12-11

### Added

- A second Q-Link moves the PARAM list by a page (10 rows) per step: MPC Q-Link 13 in the LANE panel, MPC Q-Link 14 in the LOCK panel, MPC Q-Link 10 on the ASSIGN sub-page. The hints show it. New parameter at the end: Param Page.

### Changed

- The 32 sequences are now called bits, so they are not mixed up with the MPC sequences. The Sequence knob is Bit, the SEQ header shows BIT, and Clear Seq is Clear Bit. MIDI notes 60-91 still select the bits.
- The PARAM list of a plugin track shows only the parameters that the plugin reports as automatable. Display and setup parameters are not in the list (for example the waveform columns W1-W240 of driftLoop). This needs paramBridge 0.4.1 or later. With an older paramBridge, the list shows all parameters, as before.
- LEARN finds only automatable plugin parameters (paramBridge 0.4.1 or later).
- If a plugin has no automatable parameters, the PARAM list shows "no targets" below [none].
- A slot that already has a parameter that is not automatable keeps it. The slot continues to work and shows the name of the parameter.
- Fewer parameters can be automated: 69 (was 1862). Only the controls that change the sound or the playback are in the
  MPC's automation list. The screen parameters (markers, touch areas, buttons, lists and texts), the navigation
  knobs and the knobs that edit the selected hit are no longer in the list. All parameters are still saved with the project.
  The list is in the README (Parameters and automation).

## [2.1.0] - 2026-12-06

### Added

- seqSwitch: percSeq follows the commands of the seqSwitch plugin (a shared memory area, `/dev/shm/blackdingus-seqbus`). A command acts as a sequence note: while the MPC is stopped it selects the sequence; while the MPC plays it starts the sequence at its Range Start at the time of the command. The sequence notes 60-91 work as before.
- Tools DRAW, SELECT and ERASE on the SEQ page, above FREE. The active tool is green.
- Selection of two or more hits: SELECT tap, SELECT box, ALL. A teal bracket shows each selected hit. "SEL n" at
  the right end of the ruler shows the number of selected hits.
- Header buttons ALL, DEL, UNDO and DUP next to COPY and PASTE.
- UNDO with 8 steps.
- Group edits. A touch on a selected hit moves all selected hits. All hit controls change all selected hits.
- New parameters at the end: Tool, All, Del, Undo, Dup, Sel Text, Mark X 1-32, Box 1 hx / hy / vx / vy,
  Box 2 hx / hy / vx / vy.

### Changed

- The hit controls show and change the selected hits. If no hit is selected, they show "-" and do nothing. This
  also applies to DELETE, COPY, DEL and DUP.
- After a project load or a sequence change, no hit is selected.
- Hit knob and Hit < > select one hit. If no hit is selected, > selects the first hit of Sel Row. < selects the
  last hit.
- These actions make one hit the only selected hit: a new hit (DRAW, Step Entry), a DRAW push on a hit that is
  not selected, a touch on a VEL bar, Lane Step.
- Sel Row follows the first selected hit. When you set Sel Row, the selected hits do not change.
- Lane Step on the VEL lane shows "-" if no hit is selected. Before, it showed "none".
- COPY and PASTE use the selection. One copied hit goes to the row that you touch. Two or more hits keep their
  rows. PASTE makes a hit shorter if it touches the next hit. PASTE continues to wait if no hit has space.
- A tap selects a hit less than 21 px from its body. The limit is half a step or less.
- The header shows "ENTRY". Before, it showed "STEP ENTRY". The header buttons are 72 px wide. The text is 17 px.
- FREE is lower, below the tools. The SEQ page does not show the chance lane text. The CHANCE page shows it.
- percSeq sends at most 6 display reports each 10 ms (was: 30 each 50 ms). In gestureSeq, a burst of reports made
  audible clicks while scrolling (measured on the MPC One G2). The screen can show a mix of old and new hits for a
  moment.

### Removed

- Double tap to delete a hit. Use ERASE.

### Fixed

- A second finger on the roll does not make a hit. The edit stops if the finger position changes by more than
  40 px between two reports. The edit also stops if a push comes less than 15 ms after a release.

## [2.0.0] - 2026-12-04

### Added

- MPC parameters without MIDI Learn: percSeq loads paramBridge (`/data/mpc-addins/paramBridge/param_bridge.so`, an add-in for the MPC app) when it starts. Lanes, locks and the chance operations SMP REV and CC set MPC parameters directly: drum pad parameters, program parameters and the parameters of plugins (VST and built-in) on any track.
- 4 parameter lanes per row (were 2 CC lanes), values 0-1000 (were 0-127). The LANE page has the lane pads VEL, L1, L2, L3 and L4.
- 8 locks per hit (were 4), values 0-1000. The LOCK page has Lock 1-8. A lock goes out 3 ms before its hit (paramBridge needs up to about 3 ms).
- ASSIGN page (a sub-tab of LOCK): Slot (L1-L4, Lock 1-8, REV, CC) of the selected row, Mode (Off, Fixed, Row Pad), Track, Target (pads A01-H16, Prog, Plug), Param (the MPC parameter list, or the plugin's parameters), LEARN, All Rows, Row < >. LEARN: touch it, then move a parameter on the MPC (Q-Link or screen); percSeq takes the first parameter that changes. Changes of percSeq's own knobs do not count. Row Pad: the target follows the pad of each row (row note - Pad 1 Note) on the Drum Track.
- SETUP: Drum Track (the track of Row Pad targets). The ASSIGN page shows "paramBridge loaded" or "paramBridge not loaded".
- ASSIGN page: Track and Param are scrollable lists (6 and 10 rows): touch a row to pick it, UP and DOWN page through; Q-Links 2 and 3 still turn Track and Param. For a pad target the PARAM list shows the pad parameters, for Prog the other ids of the MPC parameter table (not measured which act on a program), for Plug the plugin's parameters. The picked row starts with ">".
- POPULATE (ASSIGN page): fetches the track texts and the parameter names of every plugin track. The knob texts use these names; the plugin makes no paramBridge calls on a timer (only LEARN, while it is on).
- New parameters at the end: Lock 5-8, Drum Track, paramBridge, Slot, Mode, Track, Target, Param, Learn, All Rows, Assign, Populate.
- LEARN on keygroup and CV tracks (needs paramBridge 0.3.4). Keygroup tracks: keygroups 1-16 with their own parameters, including the layer parameters. The target name shows the keygroup, for example "6 keygroup KG 1: Layer 3 Level".
- Keygroup tracks: Target steps Program, Keygroup, Layer 1 ... Layer 8 and All Layers. After LEARN of a layer parameter, Target selects its layer; All Layers writes the parameter on all 8 layers. A keygroup parameter shows Keygroup, a program parameter shows Program; Target skips the steps that the parameter does not have.
- CV tracks: Target is hidden (all CV parameters are program parameters).

### Changed

- Assigned slots: on LOCK the ASSIGN button of a lock with a target is amber, and the target's name ("2 Warpline: Status", 28 px) is under each Lock fader. On LANE the ASSIGN button is half as high, amber while the shown lane has a target, with the target's name under it; an assigned L1-L4 pad has a thin amber line under it. On the ASSIGN sub-page an assigned REV / CC pad has the same line. The scroll hints use the MPC's Q-Link numbers: "Q-Link 15: scroll, Q-Link 11: Target" (LOCK), "Q-Link 14: scroll, Q-Link 3: Target" (LANE), "Q-Link 5: TRACK, Q-Link 9: PARAM" (sub-page). New parameters at the end: Lock Name 1-8, Lane Name, Lock On 1-8, Lane On, Lane Mark 1-4, Op Mark 1-2.
- Assign panel (after a photo from the MPC): X closes the panel again (a touch guard over the position bars covered it). Column 4 texts are 28 px (were 18-20 px), up to 2 lines. A hint in column 4 says which Q-Link scrolls: "Use Q-Link 8 to scroll" (LOCK panel), "Use Q-Link 12 to scroll" (LANE panel), "Q-Link 14: TRACK, Q-Link 15: PARAM" (ASSIGN sub-page). New parameter at the end: Assign Hint.
- Assigning (round 3): ASSIGN buttons on LANE (the shown lane) and LOCK (each lock) open an assign panel over the page; the ASSIGN page is now a sub-page of CHANCE, for SMP REV and CC only (REV and CC pads). Only a touch selects: a TRACK touch shows the track's parameters, a PARAM touch assigns, [none] at the top of PARAM removes the assignment. Q-Links scroll the lists one row per step (sub-page: TRACK and PARAM; panel: PARAM on LANE Q-Link 12, LOCK Q-Link 8) and show "first row / rows". The picked track and the assigned parameter are amber, with no ">". When the shown track changes, PARAM starts at the slot's parameter (if it is on that track) or at the top. A plugin track without a plugin shows "empty". The Lock faders are shorter (ASSIGN at their right).
- ASSIGN lists: text 34 px (was 24); TRACK 7 rows, PARAM 10 rows. A TRACK row shows the track number and the plugin name, or the track type ("2 XpandSolina", "1 drum"). A tap on a plugin track (or a Q-Link change of Track to it) sets Target to Plug, so PARAM shows that plugin's parameters. A tap on a drum track while Target is Plug sets Target back to the last pad or Prog target of the slot (A01 if none). For keygroup, MIDI, CV and audio tracks PARAM shows "TODO" (not measured yet).
- ASSIGN lists: you move them with the finger. A tap (less than half a row of movement) picks the row under the finger; a drag moves the list in whole rows. No UP and DOWN buttons. A thin grey bar right of each list shows the visible part of the list. The TRACK list has 9 rows, the PARAM list 11. When a Q-Link changes Track or Param, the list moves so that the picked row is visible.
- ASSIGN page (after a photo from the MPC): the controls do not overlap any more. The PARAM list is in column 3 only; POPULATE, ALL ROWS and the status texts are in column 4; Row < > is under the TRACK list (it was on top of Target). Mode is a row of pads (the switch showed no captions). MPC parameters without a name show "id <number>" (was "Parameter %03d").
- percSeq sends no CC at all. Without paramBridge, lanes, locks, SMP REV and CC set nothing.
- The SEND buttons, Lock CC 1-4, Lane CC, Rev CC and CC Num do nothing and are not on the pages any more (the parameters stay, so old projects load). CC Rest (ROW page) is now the rest value of the CC operation's target.
- Project format PSQ5. PSQ1-PSQ4 still load: lane and lock values are scaled from 0-127 to 0-1000, the CC numbers are dropped, and all targets start without an assignment.
- Assign panel and CHANCE > ASSIGN: while the browsed track is a plugin track, Target is always Plug and the Target control is hidden. New parameter at the end: Target On.

### Fixed

- LANE page: a finger drawn on a parameter lane (L1-L4) now sets the correct value. Before, the code cut the 0-1000 value to 8 bits, so the bars jumped and did not follow the finger.
- Assign panel on LANE / LOCK: a Q-Link now drives Target (LANE: Q-Link 3, LOCK: Q-Link 11, in the MPC's numbering). Before, no knob was mapped to Target while the panel was open.
- LEARN took values that change by themselves (for example the other sequencer's playhead display) and values that the sequencers write (lanes, locks). With paramBridge 0.3.4 LEARN ignores both.

## [1.4.0] - 2026-11-26

### Added

- SEQ header: COPY and PASTE of a hit, after FOLLOW. COPY takes the selected hit (length, VEL, RATCH, FADE, DUTY, Nudge, the chance operations, the locks); it lights for a moment. PASTE (when a hit was copied) lights and waits: the next touch on the roll places the copy in that row, on the Snap line under the finger (exact while FREE is held) plus its Nudge, and PASTE goes off. Without room for its length the copy is shortened to fit; on a hit, or without any room, nothing happens and PASTE stays lit. A second press of PASTE turns it off. The pasted hit is selected. The copy is shared by all percSeq instances (lost when the MPC app restarts). New parameters at the end: Copy Hit, Paste Hit.
- Max Steps, Restart and Restart Rate (SETUP page, per sequence). Max Steps (1-64): no row plays more than this many of its own steps, and no CC lane more than this many of its lane steps. Each row keeps its Steps, Range, Rate and Ratio: with Max Steps 7, a row with Steps 16 plays steps 1-7, and plays 16 again when Max Steps goes up. A hit that crosses the end plays cut at the end; a hit after it does not play. The end bar on the SEQ page shows where the row ends, and a see-through dark shade covers each row from its end to the right edge (also after Steps when Max Steps does not cap the row). The LANE page shades the lane after the played length. RATE: Steps shows "16 (7)" while Max Steps caps it. Restart (On/Off) with Restart Rate (1/64 ... 1 bar): all rows and CC lanes start again at their Range Start every Max Steps x Restart Rate, counted from the song start (like Reset). Each row keeps its own rate between two restarts. After a jump the rows follow the last Reset or Restart point. A new sequence (and CLEAR) has Max Steps 7, Restart off, Restart Rate 1/16. Projects saved before load with Max Steps 64 and Restart off, so they play as before. COPY and PASTE take the settings along. SETUP: column 3 is PTN Count, Reset, Max Steps, Restart; Restart Rate is in column 2 under Group. Project format PSQ4 (PSQ1-PSQ3 still load). New parameters at the end: Max Steps, Restart, Restart Rate. **After this update, remove percSeq from its track and add it again**: the SETUP Q-Links changed. The differential idle-skip test now also runs with random Max Steps and Restart cycles (it fails when a Restart boundary is not kept out of the idle skip).

- LANE: draw with the Q-Links. Q-Link column 1, knob 1 (Lane Step) moves a cursor (a see-through teal column as wide as the step, behind the bars) and knob 2 (Lane Value) sets the value at the cursor (0-127). A touch on the lane also moves the cursor. STEP and VALUE show right of SEND. With VEL shown, knob 1 selects the hit of the row and knob 2 sets its VEL (the text shows HIT and VEL). Each row has its own cursors (not saved). New parameters Lane Step, Lane Value and Lane Cur X 1-4 (added at the end).
- CHANCE: a header strip at the top with Hit < >, Row < >, HIT and ROW. The controls moved 17 px down.

### Changed

- ROW page: the header CHANCE OP CCs is above column 2, and its labels are REV CC, OP CC and OP REST (were Rev CC, CC Num, CC Rest). The parameter names and ids did not change. The controls and Q-Link frames moved 17 px down under the header, as on CHANCE.
- POOL page: the header ROWS THAT SND+ / SND- / SND? CAN PICK is at the top. The pads moved 17 px down (same size); the Q-Link frames start under the header.

- Performance (no change in what plays): a row that stays idle for a whole block (no hit sounds, waits or starts; the step does not change; the next hit does not start) is ticked once at the block end instead of at every sample. Not in a block with a sequence note, a jump, a pending switch, a Reset or a row start, and not while a hit uses SND NEXT. Desktop: 17 -> 2.6 us per block with short hits (median); unchanged (about 20 us) with a full-length hit on every step. A new differential test plays random patterns (all ops, swing, ratio rates, directions, Reset, switches, jumps, block sizes 32-512) in two instances, one forced to the per-sample path, and requires identical messages and steps; it fails when the idle check is broken on purpose.

- HIT page: Snap is above Entry Len (was below). The Q-Link knobs 3 and 4 of that column swapped with them.

- Performance (no change in what plays): the CC lanes of each row are checked once per block (before: every lane, every sample, also with the lane off); the bar line and Reset checks run their exact floor test only near the boundary (before: 3 floor divisions per sample). Measured on the desktop with 16 rows of hits: 21 -> 17 us per block (median), p99 50 -> 35-42 us. After a project load the copy for project saving is made on the UI thread; before, the audio thread also copied the whole model (1.9 MB) after the load and on the first block after the plugin was added.

- SEQ page: the selected hit is drawn as in the Max roll: a dim teal body (30 %) with its ratchet hits on top. Each ratchet hit starts at its place and is DUTY of a ratchet hit long; its brightness (4 steps: 30, 55, 80, 100 %, the nearest to 0.15 + 0.85 x velocity) follows its velocity (VEL with FADE, as the engine). With RATCH 1 the whole hit is one hit, its brightness by VEL. The other hits keep the ratchet gaps. New display parameters for the hit markers (292, added at the end).

- LANE header (user: the buttons were too hard to hit on the MPC): the buttons are 56 px tall (were 40), the lane pads 100 px wide (were 90), the < > buttons 64 px wide (were 40), FOLLOW and SEND 80 px wide. The lane starts at y 60 and is 250 px high (was 260); its bottom did not move. The SEQ and LOCK pages keep their buttons.

- LANE (after a test on the MPC One G2: the drawing knobs worked but nothing on the screen named them): the lane starts at Q-Link column 2 and runs to the right edge (x 343-1261, 918 px; was x 70-950). Q-Link column 1, left of the lane, shows the two drawing controls: STEP (Lane Step, a < value > control) and VALUE (Lane Value, a fader); with VEL shown they are named HIT / VEL. The header text STEP / VALUE is removed; the lane pads and SEND moved with the lane. New parameters Lane Prev and Lane Next (the < > buttons, added at the end).

- Redesign of the pages and Q-Links. The MPC One G2 has 4 Q-Links: they control one column at a time, and the Q-Link button stops on every column, also on an empty one. Each Q-Link column now holds one set of controls.
- **After this update, remove the plugin from its track and add it again.** The Q-Link assignments changed, and the MPC keeps the old ones in a project until the plugin is added again (measured before).
- SEQ page, Q-Link panel: the columns are HIT (Hit, Row, Move, Length), SHAPE (VEL, RATCH, FADE, DUTY), ENTRY (Nudge, Entry Len, Snap, Page) and ROW (Sel Row, Rate, Steps, Sequence). The bank titles are removed (the MPC's Q badge covered the title of the active bank).
- HIT page: the same first 2 columns as the SEQ panel; column 3 is step entry (Step Entry, Cursor, Snap, Entry Len); column 4 Nudge and a DELETE button (one touch, as before; no Q-Link).
- Snap (HIT page): the 6 pads are taller (36 px, were 26) and fill the slot.
- Page order: SEQ, HIT, CHANCE, LANE, LOCK, ROW, POOL, SETUP. RATE is a sub-page of ROW: push the ROW button again.
- RATE: Rate, Mode, Ratio, Fine / Steps, Range Start, Range End, Direction / Swing / Row < >. SETUP: Sequence, COPY, PASTE, CLEAR / Steps/Page, Group / PTN Count, Reset / Pad 1 Note, Out Ch, Clear Ops, Clear All Ops.
- LOCK: each Lock CC has a shorter fader with SEND at its right; Hit < > and Row < > (column 3) and Sequence (column 4).
- LAST PAD and PAD 1 moved from the SEQ header to SETUP (LAST PAD shows under the Pad 1 Note fader). The page buttons and FOLLOW moved left; FOLLOW no longer touches STEP ENTRY.
- Clear Note and Clear All are now called Clear Ops and Clear All Ops (they clear the chance lanes). The parameter ids did not change.
- The orange Q-Link frames start 36 px above the top control, so the MPC's Q badge sits above the name and does not cover it. On LANE the frames start under the red playhead line.
- LANE: the lane is 260 px high (was 280), so the Q badge fits above the settings.
- Program Mode Q-Links (the knobs when they control the plugin): Sequence, Range Start, Range End, Direction / Rate, Swing, Ratio, Fine (of the selected row) / Prob 1-4 / Sel Row, Hit, VEL, RATCH.

- SEQ page: row numbers 1-16 (from the bottom) at the right of the roll, 22 px white.
- Steps no longer deletes hits. When Steps goes down, the hits outside it are kept, and a hit that crosses the end plays cut at the end. When Steps goes up again, they come back, and a cut hit gets its full length back. An edit of a cut hit (any change, for example VEL or length) makes the edit count: it keeps its cut length. Kept hits are saved in the project, and COPY, PASTE and CLEAR include them. They count toward the limit of 64 hits per row.
- SEQ page: the right end of the ruler shows "+N kept" (amber) when the selected row has hits outside Steps. It replaces "more" while there are kept hits. The text is now drawn after the ruler, so the ruler cannot cover it.
- SEQ page, Q-Link panel: the 16 values react to touch. A tap selects the Q-Link column of the value (the MPC frames it). A vertical drag on the value changes it. A double-tap (or Enter) opens the big knob editor, also for lists such as Snap and Rate (the MPC's own list overlay opens empty for this plugin). Hit, Row, Move, Length and Sel Row have no drag (the plugin limits these values, and a drag could jump); a tap and a double-tap work on them.
- SEQ page, Q-Link panel: larger text. Names 24 px (were 22), values 34 px (were 32). The names and the 4 bank titles are light grey (e8e6df; were grey).

- LANE page: the current step is a thin red line (4 px) under the bars, as wide as the step. Before, it was a white 25 % column behind the bars, which the bars hid. The VEL lane now shows it too (the selected row's current step); the CC lanes show their own step.
- POOL pads and SEQ row labels: the row number is dim grey (8a8885) and the note is white, so the two numbers are different. They were one text in one colour. New display parameters Note Text 1-16 (added at the end; the parameter count is now 1,337).

### Fixed

- SEQ header buttons (< >, FOLLOW, COPY, PASTE) could not be pressed: the touch guard (an invisible pad over the whole page) and the ruler pad (it reaches above the ruler) were on top of them. The header buttons are now the top layer, as on the LANE page, whose header buttons work on the MPC.
- SEQ page (user: hits seen for a moment while setting, moving or deleting hits): each shown hit keeps its drawing slot. Before, the slots were filled in row order, so one new or deleted hit moved every later hit to another slot. That took up to about 200 display reports, which go out 30 per 50 ms pass, and the passes between showed bars in wrong places or missing. A new hit now takes 39 reports (2 passes), a delete 22, a drag 12-20 (desktop test, 31 hits shown). A new test runs the passes one by one, from every start position of the pass, and requires that no frame shows a bar that is in neither the old nor the new picture; it fails with the old code (201 reports, 17 wrong bars).

- HIT page: the second row of the Snap pads was cut in half (seen on the MPC One G2). The pads' container was one slot tall (107 px) and the MPC cuts what is outside it; it is now as tall as the pads. (The first guess, the bottom of the screen, was wrong: the pads were cut in the upper slot too.)

- Pop-up lists: the MPC's orange Q-Link frame was drawn over an open list. The list panels now ask the MPC to hide the frame while they are shown (hideQLinkBounds, component version 4). Seen working on the MPC One G2: the frame is hidden only while a list is open.
- SEQ page, Q-Link panel: the values of the drag cells did not show on the MPC One G2 (the MPC's ValueSlider knob draws no text there). Each value is now a text label, with the drag knob on top of it.
- Range End (RATE page): when Range End is at the last step, it now follows Steps. Before, Steps 16 -> 1 -> 16 left Range End at 1, and only 1 step played. A Range End inside the steps stays; it is clipped when Steps goes below it. When it is clipped to the last step, it follows Steps from then on.

## [1.3.0] - 2026-11-22

### Added

- SEND buttons on LOCK (next to each Lock CC), LANE (header, for the shown lane) and ROW (next to Rev CC and CC Num): a touch starts that CC as a zigzag (0 and 127 in turn, every 250 ms) on Out Ch; SEND stays lit; a second touch, or 15 s, stops it with 64. Touch SEND, go to MIDI Learn (Learn on, +, select the row): Learn takes the CC number without typing. Nothing is sent while the CC is off.
- SETUP: COPY, PASTE and CLEAR for the edited sequence (the Sequence knob). COPY takes the sequence with all its data. PASTE puts the copy into the edited sequence; CLEAR sets it back to a new sequence. PASTE and CLEAR: the first touch arms the button (lit amber), a second touch within 3 s does it. The copy is shared by all percSeq instances (copy on one track, paste on another) and is lost when the MPC app restarts.
- Ratio rates: each row has a Rate Mode, Musical or Ratio (RATE page, Ratio lit teal). In Ratio mode the step is the row's Rate divided by Ratio + Fine. Ratio: 0.25, 0.33, 0.5, 0.67, 0.75, 0.8, 1, 1.25, 1.33, 1.5, 1.67, 2, 2.5, 3, 4. Fine: -0.10 to +0.10 (the Fine value shows the sum, for example 1.38). Ratio rows line up again at the song start, at MPC jumps and at each Reset.
- Locks (LOCK page): each hit has 4 lock values (off or 0-127). Each row has Lock CC 1-4 (default off). A lock is sent just before its hit's note, on the Lock CC of the row whose sound plays (as the CC operation). An unlocked slot sends nothing.
- CC lanes (LANE page): 2 lanes per row. Each lane has CC Num (default off), Steps (1-64), Rate, Mode, Ratio, Fine, Direction (Fwd, Rev, Rnd) and Rest (default 64), and one value per step (default 64). A lane runs with its own playhead and sends its CC only when the value changes (the first step after a start always sends). When the MPC stops, each lane sends its Rest value. A lock on the same CC at the same time wins.
- LANE page: lane pads VEL / CC 1 / CC 2, Row < >, the page < > and FOLLOW (as on SEQ). Drag across the bars to draw the values; a tap sets one bar. The current step of the shown lane is a light square. VEL shows the velocities of the row's hits (moved from the SEQ page).
- CC numbers for Lock CC and the lanes skip 0-5, 7, 10, 11, 32, 64-68, 98-101 and 120-127 (bank select, standard controllers, NRPN/RPN, channel mode).

### Changed

- Pages (in this order): SEQ, LOCK, LANE, CHANCE, HIT, ROW, RATE, POOL, SETUP. The row timing settings (Rate, Mode, Ratio, Fine, Swing, Direction, Steps, Range Start, Range End) moved from ROW to RATE. RATE and LOCK have Row < > (selects the row).
- SEQ page: the roll is taller (540 px, was 476): the velocity lane moved to the LANE page.
- Project state format PSQ3 (PSQ1 and PSQ2 still load, with no locks and lanes).

## [1.2.0] - 2026-11-22

### Added

- Step controls on the HIT page for Hit, Row, Move and Length: the name, a < button, the value and a > button. A tap steps one value; the Q-Link still turns it. Each stops at the first and last value. Move and Row skip places where the hit does not fit and go to the next free place (step, or row) in that direction. These were faders. Reproduced offline: the faders go from 1 to 64 (the MPC reads the range of a parameter once), and percSeq wrote back the value it could use, so the handle sprang back (for example to hit 5 of 64, near the start, with 5 hits in the row).

### Changed

- Text on the pages other than SEQ is larger. Names 34 px and values 38 px (were 24 and 26) for faders, switches, list fields and step controls. On a fader the name and the value use the full width (name at the left, value at the right), so long names are not cut. Pop-up lists: title 34 px, choices 28 px (were 26 and 22); a list with a long choice (Op: SND HOLD) has wider buttons (170 px). List pads: 26 px in one row, 22 px in two rows (were 20 and 17).
- ROW, POOL pads: the row numbers on the ROW pads are 36 px (were 26), the POOL pad labels 44 px (were 30).
- The row's MIDI note setting on the ROW page is now called MIDI Note (was Note). The parameter id is the same, so projects keep the value.

## [1.1.0] - 2026-11-22

### Added

- Row on/off: a tap on a row label on the SEQ page switches the row on or off; the small square left of the label shows the state (amber = on, grey = off). The label no longer selects the row (touch a hit, or use Sel Row). Measured on the MPC One G2: taps for a 20 px toggle square at the screen edge landed on the label area (28-51 px). An off row is shaded; it stops and sends nothing, also when a sound operation of another row picks it. Switched on while the MPC plays, it starts at its Range Start at the next bar line. Each sequence has its own on and off rows (project state format PSQ2; PSQ1 still loads).

### Changed

- Controls: number parameters are faders (FADE and Nudge fill from the centre). Short lists (Snap, Steps/Page, Direction, PTN Count) are amber/grey pads, lit = current. Long lists (Op, PTN, Rate, Entry Len) are fields: a tap opens a list of buttons (current lit amber); a tap on a choice picks it and closes the list; X closes it. The MPC's own list overlay opened empty on the MPC One G2.
- Scrolling: the SEQ page shows whole pages. A sideways swipe on the ruler (60 px) or the < > buttons in the header flip one page; the View Start knob is now Page (1-8). The last page is the one that holds the end of the longest row. The header shows the page ("2/4") between < and >. "more" is now at the right end of the ruler.
- FOLLOW (SEQ header, default off): while the MPC plays, the page follows the selected row's playhead.
- Defaults: Snap 1, Steps/Page 8 (Entry Len stays 1).
- Display: text fields are reported to the MPC only when their text changes.
- Nudge: -96 to +96 /96 step (one step either way), independent of Snap (was half a snap step, for example +-11 with Snap 1/4). Each hit stores its Nudge; Move keeps it, a touch move sets it to 0. Project state: the Nudge uses two spare bytes of each hit (older projects load with Nudge 0).
- Playheads: the current step of each row is a light square (white, 25 %) behind the hits, in place of the red line.
- Steps/Page is 8, 16, 32 or 64 steps (was 1-64), so the step square is one step wide. A ruler drag of 24 px changes the size by one.

### Fixed

- Choice knobs (for example Op on the CHANCE page) showed a name one choice away from the one percSeq used. Measured on the MPC One G2: a Q-Link writes values between two choices (steps of 1/128), and the MPC and percSeq turned such a value into different choices. percSeq now writes back the exact value of the choice it uses, so both show the same name.
- Rate and Direction on the ROW page are written back on the exact choice (the host simulator's state round trip failed when a knob stopped between two choices).

## [1.0.1] - 2026-11-22

### Changed

- The SEQ page draws up to 32 hits (was 64). The plugin has 1,145 parameters (was 1,849) and the SEQ page about 1,000 components (was about 1,700).
- percSeq reports at most 30 display changes to the MPC in each 50 ms pass; the rest follow in the next passes. Measured offline before the change: 51 reports for one touch on a hit and 252 for one scroll step.

### Fixed

- POOL and ROW pads: the text is now under the touch button (the Open MPC project found that labels on top of buttons take the taps). The pad pictures are frames with a transparent middle.

## [1.0.0] - 2026-11-22

### Added

- First version: the percussion version of scalaSeq 2.5.0, a separate plugin (uid BxPq).
- 16 rows. Each row is one MIDI note (default 36-51) with its own playhead: Rate (15 note values), Steps, Range Start, Range End, Direction, Swing. Also per row: Velocity, Rev CC, CC Num, CC Rest.
- Hits of different rows play at the same time; hits of one row do not overlap.
- The scalaSeq chance operations without GLIDE and NO GLIDE. The pitch operations are sound operations: SND+, SND-, SND?+, SND?-, SND?, SND HOLD, SND PREV, SND NEXT. They pick rows from the POOL page.
- New operations: FLAM (a grace hit 1-48/96 step before the hit, half velocity), SMP REV (Rev CC for MIDI Learn to Layer Reverse) and CC (a CC value for MIDI Learn).
- Jump and repeat operations act on the row of the hit only.
- Reset: every 1-64 bars all rows start again at their Range Start.
- 32 sequences. MIDI notes 60-91 on the percSeq track select them. The Sequence knob switches at the next bar line while the MPC plays.
- SEQ page: a roll of 16 rows as in scalaSeq, each row in its own steps, a playhead and an end bar for each row, up to 64 hits drawn ("more" in the header when more hits are in view), velocity lane for the selected row, row labels with the row number and note (touch to select the row).
- Pages HIT, CHANCE, ROW, SETUP and POOL. POOL is a 4 x 4 grid of pads laid out like the MPC pads; the ROW page has 16 row pads to select the row.
- A row at Velocity 0 % sends nothing. When the MPC stops, reversed pads go back to forward and CCs to their rest value. Two rows on the same note: a note-off comes before the second note-on.
- One MIDI channel (Out Ch) through the ALSA port "percSeq MIDI Out".
