# percSeq

percSeq is a 16-row hit sequencer for MPC drum tracks and chopped samples, for Akai MPC standalone hardware (MPC OS 3.11.0.12). It is the percussion version of [scalaSeq](../scalaSeq/README.md). It makes no sound. It plays its hits as MIDI notes on another track.

> This software was developed with the assistance of a LLM.
>
> **The plugins are in a VERY EARLY DEVELOPMENT STAGE.** Expect bugs, missing features and changes that break saved projects. A plugin bug can freeze the MPC: save your work often.

The user guide is in [docs-percSeq.md](../docs-percSeq.md). This README has the details.

## How it works

- A bit has 16 rows. Each row is one sound: one MIDI note (a pad of a drum track, or a chop slice). Row 1 is at the bottom.
- Each row has its own playhead with its own Rate, Steps, Range Start, Range End, Direction and Swing. Rows with different lengths and rates make polyrhythms.
- Hits of different rows can play at the same time. Hits of one row do not overlap: an edit stops at the neighbour.
- Each hit has a start and a length in steps of its row, and the lanes VEL, RATCH, FADE and DUTY.
- Each hit has 4 chance lanes, as in scalaSeq. The pitch operations of scalaSeq change the sound (the row) of a hit: SND+, SND-, SND?, SND?+, SND?-, SND HOLD, SND PREV, SND NEXT. New operations: FLAM, SMP REV and CC.
- percSeq follows the song position of the MPC. It plays when the MPC plays and stops when the MPC stops.
- percSeq sends all hits on one MIDI channel (Out Ch) through its own MIDI port. The MPC shows this port as "percSeq MIDI Out". A second percSeq instance takes the lowest free number ("percSeq 2 MIDI Out" ...); the number is free again when you remove the instance. The MPC ignores MIDI that a plugin sends to the host, so percSeq opens its own ALSA sequencer port, as scalaSeq does. This is not part of the official SDK host contract.
- There are 32 bits. MIDI notes 60-91 on the percSeq track select them (see "Arrange the bits").

## After an update

Remove percSeq from its track and add it again. Otherwise the MPC can keep the Q-Link assignments of the old version.

## Requirements

- An Akai MPC with MPC OS 3.11.0.12. percSeq runs only on standalone hardware.
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.

## Setup on the MPC

1. Put percSeq on a track. Set the MIDI Input Port of this track to your controller or the pads (for step entry, preview and bit notes). Do not use "All Ports".
2. Make a drum track (or a track with a chopped sample). On this track, set:
   - MIDI Input Port: percSeq MIDI Out.
   - MIDI Input Channel: Out Ch (SETUP page, default 1), or All.
   - MIDI Monitor: In.
3. The rows send notes 36-51 (row 1 = note 36). Set the Pad Note Map of the drum track to "Chromatic C1", or set the MIDI Note of each row (ROW page) to the note of its pad. Not checked on the MPC: the default pad notes of a new drum track, and that "Chromatic C1" starts at note 36.

## Make a bit

The SEQ page is a roll of 16 rows. From top to bottom: the header, the ruler (step numbers) and the roll. The velocity lane is on the LANE page (1.3.0). The labels at the left show the row number (grey) and its note (white), for example "1 36". The row numbers show again at the right of the roll. The Q-Link banks and the FREE button are at the right.

On the LANE page, a thin red line under the bars shows the current step: of the selected row for VEL, of the lane for L1-L4.

When you make Steps smaller, the hits outside it are kept, not deleted: they come back when Steps goes up again. "+N kept" at the right end of the ruler shows how many hits of the selected row are kept.

The Q-Link banks react to touch. Tap a value to select its Q-Link column. Drag up or down on a value to change it. Double-tap a value (or push Enter) to open the big knob editor. Hit, Row, Move, Length and Sel Row have no drag: use the Q-Link or the big knob.

The selected hit is drawn as in the Max roll: a dim teal body with its ratchet hits on top. Each ratchet hit starts at its place in the hit and is DUTY of a ratchet hit long; its brightness (4 steps: 30, 55, 80, 100 %) follows its velocity (VEL with FADE). With RATCH 1 the whole hit is one ratchet hit, its brightness by VEL. The other hits show their ratchets as thin gaps.

Each row is drawn in its own steps: step 3 of a 1/16 row and step 3 of a 1/8T row are in the same column. The current step of each row shows as a light square behind the hits (its playhead). Each row has an end bar (grey) at its Steps.

**Tools.** The DRAW, SELECT and ERASE buttons are below the Q-Link banks, above FREE. The active tool is green.
The project keeps the tool.

Touch on the roll with **DRAW**:

- Push an empty place and move your finger: you make a new hit. The hit starts on the nearest snap line. The
  finger sets the length. You can also move the finger to the left.
- Tap an empty place: you make a hit with the length Entry Len.
- A new hit is the only selected hit.
- Push a hit, or a place less than 21 px to the left or right of it. You hear the hit. If the hit was not
  selected, it is now the only selected hit.
  - Move the body of the hit: the hit moves in time and to other rows.
  - Move the right third of the hit: the length changes.
  - If the hit is one of two or more selected hits, all selected hits move or change length. The hit below your
    finger moves immediately. The other hits move when you lift your finger.
  - If one hit has no space, the group stops at the last position where all hits fit.
- Hold FREE with a second finger: the hits do not snap. The step is 1/96.

Touch on the roll with **SELECT**:

- Tap a hit: the hit is selected. Tap it again: the hit is not selected. A selected hit has a teal bracket [ at
  its start.
- Push an empty place and move your finger: you make a box with two teal corners. Each hit that the box touches
  is selected. The new selection replaces the old selection.
- Tap an empty place: no hit is selected.
- Move a selected hit: the result is the same as with DRAW.

Touch on the roll with **ERASE**:

- Tap a hit: you delete the hit.
- Move your finger along a row: you delete each hit below your finger in that row.

With 32 or 64 steps on the page, the limit of 21 px is half a step (13.75 px or 6.9 px). Thus you can always
draw a hit in an empty step next to a hit.

A second finger on the roll stops the touch. These events cancel the edit of the touch:

- The finger position changes by more than 40 px between two touch reports.
- A push comes less than 15 ms after a release.

**Header buttons.** The buttons are ALL, COPY, PASTE, DEL, UNDO and DUP. They are where COPY and PASTE were.

- ALL: selects all hits of the bit, in all rows and pages. The kept hits after the Steps of a row are not
  selected. ALL is on when all hits are selected. Push ALL again: no hit is selected.
- COPY: copies the selected hits with all their settings. If no hit is selected, COPY does nothing.
- PASTE: the button is on while it waits. The next touch on the roll puts the copy there.
  - The earliest hit goes to the snap line below your finger. Its Nudge stays.
  - One copied hit goes to the row that you touch. Two or more hits keep their rows and their distances.
  - If a hit touches the next hit or the end of the row, PASTE makes it shorter.
  - If a hit has no space, PASTE does not put it in.
  - The new hits are the selection.
  - If no hit has space, PASTE continues to wait. Push PASTE again to stop.
  - All percSeq instances use the same copy.
- DEL: deletes the selected hits. If no hit is selected, DEL does nothing.
- UNDO: cancels the last edit. UNDO keeps 8 steps.
- DUP: puts a copy of the selected hits immediately after them. The rules of PASTE apply. If no hit is selected,
  DUP does nothing.

"SEL n" (teal) at the right end of the ruler shows the number of selected hits.

**Selected hits.** The hit controls change the selected hits and no other hits. The hit controls are:

- the knobs and faders Row, Move, Length, Nudge, VEL, RATCH, FADE and DUTY
- the < > buttons
- the chance lanes and the locks
- Clear Note and DELETE
- Lane Value on the VEL lane.

The hit controls show the values of the first selected hit. The first selected hit is the hit at the left on the
roll. If two hits have the same position, the first hit is the hit in the row with the lower number.

- The teal hit with its ratchet hits shows the first selected hit.
- The header "HIT n/m" shows the number of the first selected hit in its row. It also shows the number of hits in
  that row.
- When you turn a knob, all selected hits change by the same quantity.
- If one hit does not fit, no hit moves.
- Nudge changes all selected hits or no hit.
- One selected hit: Row < > and Move < > go to the next free position.
- Two or more selected hits: Row < > moves the group one row. Move < > moves the group one snap step. If one hit
  does not fit, the group does not move.
- Chance lane N (Op, Prob, PTN or Amount): a change copies lane N of the first selected hit to all selected hits.
  This replaces their lane N. Their other lanes do not change.
- A lock: a change sets that lock on all selected hits.
- Clear Note clears the chance lanes of all selected hits.
- If no hit is selected, the hit controls show "-" and do nothing.
- After you load a project or change the bit, no hit is selected.

**Hit knob and Hit < >.** They select one hit. The other hits are not selected.

- Hit > selects the next hit in the row of the first selected hit. Hit < selects the previous hit.
- If no hit is selected, Hit > selects the first hit of Sel Row. Hit < selects the last hit of Sel Row.
- The Hit knob does the same: turn it up for >, turn it down for <.
- If no hit is selected and the Hit knob is at its lowest value, you cannot turn it down. Use Hit <.

**Sel Row.**

- When the selection changes, Sel Row goes to the row of the first selected hit.
- An edit can move the first selected hit to a different row. If Sel Row showed the row of that hit, Sel Row
  goes to the new row.
- You can set Sel Row with the Sel Row knob or Sel Row < >. The selection and the hit controls do not change.
  Sel Row only changes the row settings, the VEL bars and the lanes that you see.
- When Sel Row is not the row of the first selected hit, Hit < > select hits of Sel Row. They work as if no hit
  is selected.

**Other ways to select one hit.** These actions make one hit the only selected hit:

- A Step Entry hit. A pad on a hit at the cursor also selects that hit. The row of the pad becomes Sel Row, also
  if no hit is put in.
- A touch on a VEL bar. The VEL of the hit follows your finger.
- Lane Step on the VEL lane.

**UNDO** keeps these edits:

- touch edits on the roll: draw, move, length, erase, paste
- DEL, DUP and PASTE
- knob edits of hits. Each knob makes one UNDO step. Two or more turns of the same knob make one step, if there
  is no other edit between them.
- Step Entry hits, DELETE (HIT page), Clear Note and Clear All
- VEL lane edits
- chance edits and lock edits of hits.

UNDO does not keep these edits:

- edits of the lanes L1-L4
- edits of row settings
- a Steps change. UNDO keeps the current Steps.

UNDO also sets the selection back to the selection before the step.

These actions clear the UNDO steps: a bit change, a project load, and PASTE or CLEAR into the bit that you edit (the bit that BIT shows).

The project does not keep the selection. A bit change clears the selection.

Row labels:

- Touch a row label: switch the row on or off. The small square left of the label shows the state: amber = on, grey = off. An off row is shaded. It stops and sends nothing, also when a sound operation of another row picks it. Switched on while the MPC plays, it starts at its Range Start at the next bar line. Each bit has its own on and off rows.

Other touch areas:

- Ruler: swipe sideways (60 px) to flip one page (finger to the left = the next page); drag up or down to zoom. Steps/Page is 8 (default), 16, 32 or 64 steps; 24 px of drag changes it by one size.
- Header: < and > flip one page; the page number is between them ("2/4"). The last page holds the end of the longest row. FOLLOW (lit amber when on): while the MPC plays, the page follows the selected row's playhead. COPY, PASTE: see Header buttons.
- Velocity lane: it shows the hits of the selected row. Drag a bar up or down to set the VEL of the hit.

The SEQ page draws up to 32 hits. If more hits are in view, "more" shows at the right end of the ruler; zoom in or flip the page to see them.

The Q-Links (the 4 banks show right of the roll; the bank names are not shown on the screen). Columns 1-2 are the same on the HIT page:

| Bank | Knob 1 | Knob 2 | Knob 3 | Knob 4 |
|---|---|---|---|---|
| HIT | Hit (select, in the selected row) | Row (move the hit to a row) | Move (snap steps) | Length (snap steps) |
| SHAPE | VEL | RATCH | FADE | DUTY |
| ENTRY | Nudge (-96 to +96 /96 step, from the Move position) | Entry Len | Snap | Page |
| ROW | Sel Row (select a row; shown as "Sel") | Rate (of the selected row) | Steps (of the selected row) | Bit |

Program Mode Q-Links (the knobs when they control the plugin, not the screen), one column each: Bit, Range Start, Range End, Direction / Rate, Swing, Ratio, Fine (of the selected row) / Prob 1-4 / Sel Row, Hit, VEL, RATCH.

With the pads:

1. Set Step Entry to on (HIT page).
2. Pads 1-16 are rows 1-16. Each pad adds a hit at the cursor in its row, and the cursor moves on by Entry Len. The pads also play the row's note.
3. If the pads do not match the rows, look at LAST PAD (SETUP page, under Pad 1 Note) while you press pad 1, and set Pad 1 Note to that value. Pad 1 Note cannot be 45-91 (the bit notes): the knob jumps from 44 to 92.

Press Play on the MPC to play the bit.

## Arrange the bits

MIDI notes 60-91 on the percSeq track select the bits: note 60 is bit 1, note 91 is bit 32. Record these notes in the MPC sequence of the percSeq track.

- While the MPC plays, all rows of the new bit start at their Range Start at the time of the note. A note off does nothing.
- While the MPC is stopped, the note selects the bit. Play starts it.
- The Bit knob also selects a bit. While the MPC plays, the knob's bit starts at the next bar line.
- The seqSwitch plugin also selects the bit. A seqSwitch command acts as a bit note. The bit notes work as before. See [seqSwitch](../seqSwitch/README.md).
- The tiles of the BITS page also select a bit, as the Bit knob does.
- When the MPC jumps (Play, a loop back, a locate), each row plays from the step that the song position gives.

## BITS page

The BITS page is the second page of the SEQ key: push SEQ again.

- The header shows BIT and the number of the bit that you edit.
- 32 tiles in 4 rows of 8 show the bits. The playing bit is amber. A bit that waits for the bar line is blue.
- Touch a tile to select its bit, as the Bit knob does.
- COPY copies the bit that BIT shows, with all its data and its MATRIX rows (one touch). All percSeq instances use the same copy.
- PASTE and CLEAR are modes. A touch on PASTE or CLEAR switches the mode on (lit) and the other mode off. A second touch switches it off.
- While PASTE is on, a touch on a tile puts the copy into that bit. While CLEAR is on, a touch on a tile clears that bit. The selected bit does not change. The playing bit changes at once.
- After a paste the tile is green for 1 s; after a clear it is red for 1 s.
- Q-Link 13 is Bit.

## Reset

Reset (SETUP page, off or 1-64 bars): every N bars of the song, all rows start again at their Range Start. With Reset off, the rows line up only at the song start and at MPC jumps.

## Max Steps and Restart

Max Steps (SETUP page, 1-64, per bit; a new bit has 7): no row plays more than Max Steps of its own steps, and no parameter lane more than Max Steps of its lane steps. Each row keeps its own Steps, Range, Rate and Ratio. With Max Steps 7, a row with Steps 16 plays steps 1-7; set Max Steps to 16 or more and it plays 16 again. A hit that crosses the end plays cut at the end; a hit after the end does not play. The end bar of the row on the SEQ page shows where it ends; a see-through dark shade covers the row from its end to the right edge (after Steps, or after Max Steps when that is smaller). The LANE page shades the lane after the steps that play. On the RATE page, Steps shows "16 (7)" while Max Steps (7) caps a row with Steps 16.

Restart (On/Off) and Restart Rate (1/64 ... 1 bar, default 1/16): with Restart on, all rows and parameter lanes start again at their Range Start every Max Steps x Restart Rate (7 x 1/16 = 7 sixteenths), counted from the song start. Between two restarts each row plays at its own rate, also with Ratio. A row whose loop is longer than the cycle is cut at each restart. Reset and Restart can be on together.

Projects saved before Max Steps load with Max Steps 64 and Restart off: they play as before.

## Controls on the pages

- Number parameters are faders. FADE and Nudge fill from the centre.
- Hit, Row, Move and Length (HIT page) are step controls: touch < or > to step one value (the Q-Link also turns them). They stop at the first and last value. Move and Row skip places where the hit does not fit.
- Short lists (Snap, Steps/Page, Direction, PTN Count) are pads: the lit (amber) pad is the current choice; touch another pad to choose it.
- Long lists (Op, PTN, Rate, Entry Len) are fields that show the current choice. Touch the field: a list of buttons opens over the page (the current choice lit amber). Touch a choice to pick it; the list closes. X closes the list without a change. The Q-Link of the field also steps through the choices.
- Defaults of a new instance: Snap 1, Entry Len 1, Steps/Page 8.

## The port settings on the MPC

Preferences → MIDI / Sync → Input Ports, entry "percSeq MIDI Out" (it is listed while percSeq is loaded):

- Global: OFF. With Global on, the port's MIDI goes to the current track (MPC guide p61). With the percSeq track selected, its notes come back into percSeq and go out again: a loop (seen 2026-11-22: the pads blinked fast and the sound broke up).
- Track: ON, so tracks can select the port as their MIDI Input.

The MPC stores these switches under the port's ALSA number, not its name. If another plugin with a MIDI port loads first, the port can show up as a new entry with the switches reset.

## MPC parameters with paramBridge

percSeq sets MPC parameters through paramBridge, not through MIDI Learn. paramBridge is an add-in for the MPC app. Install it as the [root README](../README.md#parambridge) tells.

The targets are MATRIX rows (see "MATRIX page"). With paramBridge, percSeq can:

- Move a parameter with a lane (L1 to L4), per step.
- Set up to 8 parameters on a hit with locks.
- Use the SMP REV and CC operations of CHANCE on a parameter.
- Find a parameter for you: touch LEARN, then move the parameter on the MPC.

Without paramBridge:

- Lanes, locks, SMP REV and CC set nothing.
- The steps, notes, chance operations and FLAM work as usual.
- The status text shows "paramBridge not loaded".

Where you assign:

- A lane: on the LANE page, show L1-L4 and touch ASSIGN (Q-Link column 1, third). The assign panel opens over the page.
- Any MATRIX row: on the MATRIX page, touch TARGET. The assign panel opens over the page.
- A lock: on the LOCK page, touch ASSIGN at the right of the Lock fader. The assign panel opens over the page.
- SMP REV and CC: push the CHANCE button again (the ASSIGN sub-page). The REV and CC pads select the operation.

All targets are those of the selected row (Row < >).

ASSIGN of a slot (a lane, a lock, REV or CC) edits a MATRIX row: the row with the source of the selected row (for example "R5 Lock 3"), else the row with the All rows source ("All Lock 3"). If there is no such row, percSeq makes one in the first free row when you pick a parameter, use LEARN or touch ALL ROWS. The panel title is "MOD n TARGET" (n = the matrix row), or "MOD TARGET" before the row exists. If all 32 rows are used, the status shows "MATRIX full (32 rows)". "from 0" under the title: the rows on a target add their values from 0.

How to assign (the panel and the sub-page work the same):

1. Touch POPULATE once (again after you add a track or a plugin). It loads the track and parameter names.
2. Touch a track in the TRACK list. This only shows its parameters in the PARAM list; it does not change the assignment. A plugin track sets Target to Plug. A drum track sets Target back to the last pad or Prog target of the slot.
3. For a drum track, set Target: a pad (A01-H16) or Prog. For a keygroup track, set Target: a keygroup (KG 1-128) or Prog (paramBridge 0.7.0 or later).
   With a pad or a keygroup, set LAYER (under the TRACK list): Pad (or Keygroup), Layer 1-8 or All Layers. The PARAM list shows the parameters of the pad or keygroup, of one layer, or of all layers. All Layers writes the parameter on all 8 layers. LAYER needs paramBridge 0.7.0 or later.
   For an insert effect, turn Target past Prog: Insert 1 to Insert 4 with the name of the effect. Empty inserts are skipped. The PARAM list then shows the parameters of the effect that can be automated. Returns, submixes and outputs are in the TRACK list, after the tracks, if they have an insert effect. If a different effect is in the insert, the target shows "? " and the name (for example "? vastFX") and percSeq sends nothing to it. The target works again when the effect is back in that insert. Insert effects need paramBridge 0.9.0 or later.
4. Touch a parameter in the PARAM list. This assigns it (Mode Off becomes Fixed). Touch [none] at the top of the list to remove the assignment. On a plugin track, the PARAM list shows only the parameters that the plugin reports as automatable. "no targets": the plugin has no automatable parameters.
5. Or touch LEARN, then move the parameter on the MPC (a Q-Link, or a control on the screen). The plugin takes the first parameter that changes.
6. X closes the panel.

Search: touch the SEARCH field right of the PARAM heading. A keyboard opens: the letters, 123 (the top row shows the digits; touch ABC to go back), DEL, SPACE and CLEAR. The PARAM list shows only the parameters whose name contains the text (any case). "no match": no parameter name contains the text. DONE closes the keyboard and keeps the text. When the panel closes, the text is cleared.

The TRACK list shows 4 rows. The hint in column 4 shows one line for each Q-Link of the panel or sub-page.

With paramBridge 0.8.0 or later:

- The PARAM lists of drum pads, keygroups and programs show only the parameters that paramBridge permits for that kind of target.
- A target follows its track when you add, delete or move tracks, and when you rename the track. If no track has the name of the target's track, the target shows "? " and the name (for example "? Drum 001") and percSeq sends nothing to it. The target works again when a track with that name comes back. percSeq reads the parameter names again when the track list changes.

The lists: tap a row to pick it; drag a list up or down with the finger to move it row by row; the grey bar at the right shows which part of the list you see. The picked track and the assigned parameter have an amber background. Q-Links scroll the lists one row per step and select nothing: on the ASSIGN sub-page, Q-Link column 2 (top) scrolls TRACK and column 3 (top) scrolls PARAM; in the panel, Q-Link 12 (LANE) or Q-Link 8 (LOCK) scrolls PARAM. A second Q-Link moves PARAM by a page (10 rows) per step: MPC Q-Link 13 (LANE panel), MPC Q-Link 14 (LOCK panel), MPC Q-Link 10 (ASSIGN sub-page). LAYER: MPC Q-Link 6 (LANE panel), MPC Q-Link 12 (LOCK panel), MPC Q-Link 7 (ASSIGN sub-page). On the MATRIX page, while the panel is open, knobs 1-4 of the row's bank move TRACK, PARAM, Target and LAYER.

Mode: Off removes the assignment. Fixed and Row Pad change an assigned slot; an empty slot waits for a PARAM touch. Row Pad: the target is the pad of the source's row on the Drum Track (SETUP), or, for an All rows source, the pad of the row that plays. ALL ROWS gives the matrix row the All rows source of the slot: one row then serves all 16 rows, and Mode Off on it clears it for all rows. Mode Off on a matrix row that ASSIGN made, with no target and with the default settings, makes the row free again.

PARAM shows "empty" for a plugin track without a plugin, the parameters of a keygroup track (paramBridge 0.7.0 or later), and "TODO" for MIDI and audio tracks (not measured yet). CV tracks show CV Out 1 to CV Out 8. The two outputs of a socket are together: 1 and 5, 2 and 6, 3 and 7, 4 and 8. Built-in plugins (for example Solina) show numbers only. MPC parameters without a name show as "id" and the parameter number.

Values are 0-1000 (0-1000 = the whole range of the parameter).

A project that was saved with 2.2.0 or before loads without the targets of the lanes, the locks, SMP REV and CC. Assign them again.

## MATRIX page

- 32 rows for each bit, on 8 pages of 4 rows, as the Mod Matrix page of the MPC (Track Edit). The buttons 1-8 at the top select the page. COPY and PASTE on the BITS page copy the rows with the bit.
- A page number is orange when the page has a used row (a SOURCE or a TARGET), else green. The strip at the left of each row has the same colours.
- The columns: SOURCE, AMT, TARGET, DIR, MIN, MAX, VIA SOURCE, AMT, SHAPER, AMT. Under the TARGET heading: "from 0".
- SOURCE and VIA SOURCE: None; the slots of one row: L1-L4, Lock 1-8, REV (SMP REV) and CC ("R5 L1" = lane 1 of row 5); the slots of all rows ("All L1" = lane 1 of the row that plays). The value of a source is its value 0-1000 as 0-100 %.
- One touch on SOURCE or VIA SOURCE opens a list at the left of the page: None, All rows, the selected row (for example Row 5) and Other rows (Row 1-16). The current choice has a tick. The arrow at the top goes back to the list before. Touch a choice to pick it. A touch outside the list closes it.
- SHAPER: Linear, Square, Cubic, Inv Square, Inv Cubic, Square Root, Cube Root, Sine, Double Sine, Quantize 0025, Quantize 0050, Quantize 0075, Quantize 2550, Quantize 5075. One touch opens the list.
- TARGET: two lines (the track and pad, and the parameter), or "None". One touch opens the assign panel of the row.
- AMT (-100 to 100), VIA AMT and SHAPER AMT (0-100): knobs. Drag them, or touch two times quickly (or push Enter) for the knob pop-up.
- MIN and MAX (0-100): drag the number up (more) or down (less).
- DIR: a touch switches between unipolar (arrow) and bipolar (+/-).
- The maths of a row, as measured on the Mod Matrix of the MPC, in this order: SHAPER changes the source value (SHAPER AMT mixes the straight value and the shaped value); DIR bipolar makes 0-100 % into -100 % to +100 %; MIN and MAX set the range of the result (MIN above MAX turns it upside down); AMT and VIA SOURCE with its AMT scale the result.
- The rows on one target add their values from 0. The sum stays in 0-1000. A row with the default settings sends the value of its source.
- Q-Links: each shown row is a bank (the top row is bank 1): SOURCE, AMT, TARGET, VIA AMT. TARGET moves the row's target to the next or the previous parameter of its PARAM list.
- The rows are not automatable. The project keeps them.

## Pages

| Page | Contents |
|---|---|
| SEQ | The roll (see above). Push SEQ again for BITS. |
| BITS | The 32 bits, COPY, PASTE, CLEAR (see "BITS page"). |
| HIT | The selected hits, one column for each set. The controls show the first selected hit: Hit, Row, Move, Length / VEL, RATCH, FADE, DUTY / Step Entry, Cursor, Snap, Entry Len / Nudge (-96 to +96 /96 step from the Move position, independent of Snap), DELETE. DELETE removes the selected hits (one touch; it has no Q-Link). |
| CHANCE | Header: Hit < > selects one hit. Row < > sets Sel Row. The selection does not change; HIT and ROW as on the SEQ page. 4 chance lanes of the selected hits, one column for each lane: Op, Prob, PTN, Amount. |
| LANE | Lane pads VEL / L1 / L2 / L3 / L4, Row < >, page < >, FOLLOW. VEL: the velocities of the row's hits. L1-L4: the row's parameter lanes; drag across the bars to draw. The lane starts at Q-Link column 2 and runs to the right edge (918 px). Q-Link column 1, left of the lane: STEP (Lane Step, a < value > control: the cursor, a teal column as wide as the step; a touch on the lane also moves it), VALUE (Lane Value, a fader: the value at the cursor, 0-1000) and ASSIGN (the assign panel of the shown lane). When the VEL lane shows, they are HIT and VEL. HIT selects one hit of Sel Row. VEL is 0-127 (0-100 %). VEL changes all selected hits by the same quantity. Settings: Ratio / Steps, Fine / Rate, Direction / Mode, Rest (set at stop). A lane sets its target only when the value changes. |
| LOCK | Lock 1-8 of the selected hits (off or 0-1000), each with ASSIGN at its right / Hit < >, Row < > / Bit. A lock sets its target 3 ms before its hit's note. |
| ROW | The selected row: Row, MIDI Note, Velocity / CC OP: CC REST, the value of the CC operation's target after a hit without the operation. At the right, 16 row pads (laid out like the MPC pads, row 1 at the bottom left): the lit pad is the selected row; touch a pad to select a row. Push the ROW button again for RATE. |
| RATE | The timing of the selected row: Rate, Mode (Musical / Ratio), Ratio, Fine (Ratio mode: the step is Rate divided by Ratio + Fine) / Steps, Range Start, Range End, Direction / Swing / Row < >. |
| POOL | Header: ROWS THAT SND+ / SND- / SND? CAN PICK. 16 pads laid out like the MPC pads (row 1 at the bottom left). Each pad shows its row and note. A lit pad is in the pool: the sound operations can pick it. Touch a pad to put it in or out. Q-Link 1-16 = row 1-16. |
| MATRIX | 32 rows for each bit (see "MATRIX page"). |
| SETUP | Bit (COPY, PASTE and CLEAR are on the BITS page) / Steps/Page, Group, Restart Rate (under Group) / PTN Count, Reset, Max Steps, Restart / Pad 1 Note (LAST PAD under it), Out Ch, Clear Ops (the chance lanes of the selected hit), Clear All Ops (of all hits; touch twice within 3 s). |

The page order is SEQ (BITS), HIT, CHANCE, LANE, LOCK, ROW (RATE), POOL, MATRIX, SETUP. On each page a Q-Link column holds one set of controls ("/" separates the columns above). The orange Q-Link frame starts above the top control, so that the MPC's Q badge does not cover its name (not yet seen on the MPC).

### Row settings

| Setting | Range | Function |
|---|---|---|
| MIDI Note | 0-127 (default 36-51) | The MIDI note of the row. |
| Velocity | 0-100 % (default 100) | Scales the velocity of all hits of the row. At 0 % the row sends nothing. |
| Rate | 1/64, 1/32T, 1/32, 1/16T, 1/16Q, 1/16, 1/8T, 1/8Q, 1/8D, 1/8, 1/4T, 1/4, 1/4D, 1/2, 1 bar (default 1/16) | The note value of one step. Q = quintuplet, D = dotted. |
| Steps | 1-64 | The length of the row's loop (at most Max Steps of its bit play). |
| Max Steps | 1-64 (default 7) | Per bit: no row or parameter lane plays more steps. |
| Restart, Restart Rate | Off/On (default Off); 1/64 ... 1 bar (default 1/16) | Per bit: all rows start again every Max Steps x Restart Rate. |
| Range Start, Range End | 1-64 | The play range. |
| Direction | Fwd, Rev, Rnd | |
| Swing | 50-75 % | Swing of pairs of steps. |
| Rev CC, CC Num | - | Removed in 2.3.0 (they had no function since 2.0.0). The targets of SMP REV and CC are on CHANCE > ASSIGN. |
| CC Rest | 0-127 (default 64) | The value of the CC operation's target after a hit without the operation (0-127 = 0-1000). |

### Lanes

| Lane | Range | Function |
|---|---|---|
| VEL | 0-100 % | Velocity. |
| RATCH | 1-8 | Hits in the hit. |
| FADE | -50 to +50 | Velocity of the ratchet hits: below 0 rises, above 0 falls. Only with 2 or more ratchets. |
| DUTY | 0.05-0.95 | Gate length of each ratchet hit. Only with 2 or more ratchets. |

### Chance operations

Each lane has an operation (Op), a probability (Prob), a pattern (PTN) and an amount. The lanes act from lane 1 to lane 4. PTN `A:B` plays the operation on the A-th of every B loop repeats of the row (or bars, with PTN Count = Bars).

| Group | Operations |
|---|---|
| Play | MUTE, UNMUTE, SKIP, UNSKIP |
| Jump (this row only) | JMP< (steps back), JMP? (random step), JMP> (steps forward), JMP TO (step number), REVERSE (plays the row backwards until its loop restarts) |
| Velocity | VEL- , VEL+ (points), VEL MAX, VEL? (random ± points) |
| Time | GATE-, GATE+ (fractions of a step), TIE, DELAY, DELAY % |
| Repeat | RATCH (hits), REPEAT (extra plays of the step) |
| Sound | SND+, SND- (pool rows up or down; wraps in the pool), SND?+, SND?-, SND? (random pool rows; Amount "pool" = the whole pool), SND HOLD (the sound that the last hit played, any row), SND PREV (the row of the last hit, any row), SND NEXT (the row whose next hit comes first) |
| Percussion | FLAM, SMP REV, CC |

- FLAM: a grace hit before the hit. Amount = the distance in 1/96 of a step of the row (1-48, default 8). The grace hit has half the velocity and the same sound.
- SMP REV: percSeq sets the REV target of the sound's row to 1000 before the hit, and to 0 before the next hit of that row without SMP REV. Assign it to the Layer Reverse of the pad; with Mode Row Pad the target follows the pad of each row.
- CC: percSeq sets the CC target of the sound's row to Amount (0-127 = 0-1000) before the hit, and to CC Rest before the next hit of that row without the operation.
- percSeq sets these targets only when the value changes, 3 ms before the hit. A sound operation changes the row whose targets are used.
- When the MPC stops, percSeq sets the REV target to 0 and the CC target to CC Rest for each row that is not at rest.
- SND NEXT looks at the next hit start of each row forward in its play range. It does not look at Direction, jumps or chance operations.

Assign the targets of SMP REV and CC on CHANCE > ASSIGN (see MPC parameters with paramBridge).

## Parameters and automation

These parameters can be automated (69): Group, Pad 1-16 Note, Out Ch, PTN Count, Reset, MIDI Note, Velocity, Rate, Steps, Range Start, Range End, Direction, Swing, CC Rest, Bit, Op 1-4, Prob 1-4, PTN 1-4, Amount 1-4, Row 1-16, Rate Mode, Ratio, Fine, Lock 1-8, Lane Steps, Lane Rate, Lane Mode, Lane Ratio, Lane Fine, Lane Dir, Rest, Max Steps, Restart, Restart Rate, Drum Track.
All other parameters are saved with the project, but are not in the MPC's automation list. The MATRIX rows cannot be automated.

## CPU

- Each row runs the scalaSeq engine per audio sample. Rows without hits move only their playhead (once per block).
- Host simulator (desktop): 0.04 % of a block with an empty pattern, about 0.5 % with hits in all 16 rows. Not measured on the MPC.
- Measured 2026-11-25 (desktop, 128-frame blocks, 4 hits in each of the 16 rows, lanes off, playing): process() median 17 us (0.6 % of a block), p99 35-42 us (was 21 us / 50 us before the 2026-11-25 changes). Not measured on the MPC One G2 (aarch64, Cortex-A55); the SDK gives no factor for this CPU. Most of it is the engine of each row, every sample (profile: Engine::tick and tickRow).
- 2026-11-25: a row that stays idle for a whole block (no hit sounds, waits or starts, and its step does not change) is ticked once at the block end instead of every sample. Measured on the desktop: 4 short hits per row 17 -> 2.6 us per block (median), p99 about 23 us; a dense pattern (a full-length hit on every step of every row) about 20 us, as before. Not while a hit uses SND NEXT (it reads every row's position). A differential test checks that every message and step is identical to the per-sample path.
- After a project load the copy for project saving is made on the UI thread (2026-11-25). The audio thread copies the loaded model into place once (reset()), and after an edit only the edited bit (60.8 KB).
- All rows run half a step ahead of the song, so that a FLAM grace hit can come before its hit. The hits wait in a queue until the song reaches them.

## Build and test

From the SDK root (`sdk/`):

```sh
python3 tools/build.py plugins/percSeq
python3 plugins/percSeq/skin/make_skin.py
python3 tools/build.py plugins/percSeq
.sdk-tools/host_sim plugins/percSeq/build/native/percseq.dylib test --wav plugins/percSeq/build/test.wav
sh plugins/percSeq/tests/run.sh
```

The skin in `skins/` is hand-written. `skin/make_skin.py` makes it again: the SEQ page, and the other pages from `ui.json`. Run it after each change to `ui.json` or to the parameters, then build again.

`tests/run.sh` tests step entry and the Pad 1 Note limit, playback with own rates and lengths per row, the time of each MIDI message, row Velocity, FLAM, SMP REV, CC, SND+ with the pool, SND PREV, bit notes, the Bit knob at the bar line, Reset, a jump, touch (tap, row label), the Row knob, the ROW page, the step squares, row on/off (silent, next-bar start, as a sound-op target, per bit) and the project state.

The shared code (ALSA port, real-time helpers) is in `../common/`.

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## License

MIT. Based on scalaSeq and `dingus.pitchGateSeq` from the dingus Max package by the same author.
