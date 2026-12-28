# scalaSeq

scalaSeq is a monophonic pitch and gate sequencer for Scala tunings, for Akai MPC standalone hardware (MPC OS 3.11.0.12). It is a port of `dingus.pitchGateSeq` (Max 9). It makes no sound. It plays its notes as MIDI on other tracks: keygroup tracks and OPx-4 tracks play them in tune.

> This software was developed with the assistance of a LLM.
>
> **The plugins are in a VERY EARLY DEVELOPMENT STAGE.** Expect bugs, missing features and changes that break saved projects. A plugin bug can freeze the MPC: save your work often.

The user guide is in [docs-scalaSeq.md](../docs-scalaSeq.md). This README has the details.

## How it works

- Each note has a start and a length in steps, a scale degree, and the lanes VEL, GLIDE, RATCH, FADE and DUTY. Notes of different pitches can overlap: a note that starts later cuts the earlier note. Notes of the same pitch do not overlap: an edit stops at the neighbour.
- The sequencer follows the song position of the MPC. It plays when the MPC plays and stops when the MPC stops. Rate sets the note value of one step.
- For each note, scalaSeq sends the nearest 12-TET note and a pitch bend through its own MIDI port. The MPC shows this port as "scalaSeq MIDI Out". Each new note uses the next output channel, so the release of a note does not get the bend of the next note.
- GLIDE is a pitch-bend sweep from the pitch of the note before.
- There are 32 bits. MIDI notes 60-91 on the scalaSeq track select them (see "Arrange the bits").
- The MPC ignores MIDI that a plugin sends to the host. Thus scalaSeq opens its own ALSA sequencer port, as Scala Retuner does. This is not part of the official SDK host contract.

## After an update

Remove scalaSeq from its track and add it again. Otherwise the MPC can keep the Q-Link assignments of the old version (measured: the knobs then control other parameters).

## Version 2.0.0

2.0.0 does not load projects saved with 1.x: scalaSeq starts empty in such a project.

## Requirements

- An Akai MPC with MPC OS 3.11.0.12. scalaSeq runs only on standalone hardware.
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.

## Setup on the MPC

1. Put scalaSeq on a track. Set the MIDI Input Port of this track to your controller or the pads (for step entry, preview and bit notes). Do not use "All Ports".
2. Make one target track for each output channel. Voices sets the number of channels (default 4). For example, make 4 keygroup tracks with the same sample.
3. On each target track, set:
   - MIDI Input Port: scalaSeq MIDI Out.
   - MIDI Input Channel: one channel from Out Ch to Out Ch + Voices - 1.
   - MIDI Monitor: In.
4. In Preferences → Hardware → Global Pitch Bend, set the bend range. Set Bend Up and Bend Down (OUTPUT page) to the same values.
5. Set Curve (OUTPUT page): Sym for keygroups, OPx-4 for OPx-4.

## Make a bit

The SEQ page is a piano roll. From top to bottom: the header, the ruler (step numbers) and the roll (16 rows of scale degrees, sized by cents). The velocity lane is on the LANE page (2.8.0). The Q-Link banks and the FREE button are at the right.

When you make Steps smaller, the notes outside it are kept, not deleted: they come back when Steps goes up again. "+N kept" at the right end of the ruler shows how many notes of the bit are kept.

The Q-Link banks react to touch. Tap a value to select its Q-Link column. Drag up or down on a value to change it. Double-tap a value (or push Enter) to open the big knob editor. Note, Move and Length have no drag: use the Q-Link or the big knob.

**Tools.** The DRAW, SELECT and ERASE buttons are below the Q-Link banks, above FREE. The active tool is green.
The project keeps the tool.

Touch edits snap to the lines on the screen. If the snap lines are less than 10 px apart, the screen does not
show them. Then the edits snap to whole steps. Hold FREE to edit without snap.

Touch on the roll with **DRAW**:

- Push an empty place and move your finger: you make a new note. The note starts on the nearest snap line. The
  finger sets the length. You can also move the finger to the left. It stops at a note of the same pitch.
- Tap an empty place: you make a note with the length Entry Len.
- A new note is the only selected note.
- Push a note, or a place less than 21 px to the left or right of it. You hear the note. If the note was not
  selected, it is now the only selected note.
  - Move the body of the note: the note moves in time and in pitch (rows). The start of the note goes to a snap
    line. The end of the note stops at the end of the bit.
  - Move the right third of the note: the length changes. The right third is 12-24 px wide.
  - If the note is one of two or more selected notes, all selected notes move or change length. The note below your
    finger moves immediately. The other notes move when you lift your finger.
  - If one note has no space, the group stops at the last position where all notes fit.
- Hold FREE with a second finger: the notes do not snap. The step is 1/96.

Touch on the roll with **SELECT**:

- Tap a note: the note is selected. Tap it again: the note is not selected. A selected note has a teal bracket [ at
  its start.
- Push an empty place and move your finger: you make a box with two teal corners. Each note that the box touches
  is selected. The new selection replaces the old selection.
- Tap an empty place: no note is selected.
- Move a selected note: the result is the same as with DRAW.

Touch on the roll with **ERASE**:

- Tap a note: you delete the note.
- Move your finger along a row: you delete each note below your finger in that row.

With 32 or 64 steps on the page, the limit of 21 px is half a step (13.75 px or 6.9 px). Thus you can always
draw a note in an empty step next to a note.

A second finger on the roll stops the touch. These events cancel the edit of the touch:

- The finger position changes by more than 40 px between two touch reports.
- A push comes less than 15 ms after a release.

**Header buttons.** The buttons are ALL, COPY, PASTE, DEL, UNDO and DUP. They are where COPY and PASTE were.

- ALL: selects all notes of the bit. The kept notes after Steps are not selected. ALL is on when all notes are
  selected. Push ALL again: no note is selected.
- COPY: copies the selected notes with all their settings. If no note is selected, COPY does nothing.
- PASTE: the button is on while it waits. The next touch on the roll puts the copy there.
  - The earliest note goes to the snap line below your finger. Its Nudge stays.
  - One copied note goes to the pitch that you touch. Two or more notes keep their pitches and their distances.
  - If a note touches the next note or the end of the bit, PASTE makes it shorter.
  - If a note has no space, PASTE does not put it in.
  - The new notes are the selection.
  - If no note has space, PASTE continues to wait. Push PASTE again to stop.
  - All scalaSeq instances use the same copy.
- DEL: deletes the selected notes. If no note is selected, DEL does nothing.
- UNDO: cancels the last edit. UNDO keeps 8 steps.
- DUP: puts a copy of the selected notes immediately after them. The rules of PASTE apply. If no note is selected,
  DUP does nothing.

"SEL n" (teal) at the right end of the ruler shows the number of selected notes.

**Selected notes.** The note controls change the selected notes and no other notes. The note controls are Degree,
Period, Move, Length, Nudge, VEL, GLIDE, RATCH, FADE, DUTY, the < > buttons, the chance lanes, the locks, Clear Ops,
DELETE, and Lane Value on the VEL lane.

The note controls and the header "NOTE n/m" show the first selected note. This is the earliest note.

- When you turn a knob, all selected notes change by the same quantity.
- Degree moves all selected notes by the same number of scale-mask degrees. A note that is not on the mask keeps
  its distance to the mask degree below it.
- Period moves all selected notes by the same number of periods.
- If one note goes out of the pitch range or touches a different note, no note moves.
- Nudge changes all selected notes or no note. Each note stays in half a snap step of its line.
- One selected note: Move < > goes to the next free position.
- Chance lane N (Op, Prob, PTN or Amount): a change copies lane N of the first selected note to all selected notes.
  This replaces their lane N. Their other lanes do not change.
- A lock: a change sets that lock on all selected notes.
- Clear Ops clears the chance lanes of all selected notes.
- If no note is selected, the note controls show "-" and do nothing.
- After you load a project or change the bit, no note is selected.

**Note knob and Note < >.** They select one note. The other notes are not selected.

- Note > selects the note after the first selected note. Note < selects the note before it.
- If no note is selected, Note > selects the first note. Note < selects the last note.
- The Note knob does the same: turn it up for >, turn it down for <.
- If no note is selected and the Note knob is at its lowest value, you cannot turn it down. Use Note <.

**Other ways to select one note.** These actions make one note the only selected note:

- A Step Entry note. A pad on a note at the cursor also selects that note.
- A touch on a VEL bar. The VEL of the note follows your finger.
- Lane Step on the VEL lane.

**UNDO** keeps these edits:

- touch edits on the roll: draw, move, length, erase, paste
- DEL, DUP and PASTE
- knob edits of notes. Each knob makes one UNDO step. Two or more turns of the same knob make one step, if there
  is no other edit between them.
- Step Entry notes, DELETE (NOTE page), Clear Ops and Clear All Ops
- VEL lane edits
- chance edits and lock edits of notes.

UNDO does not keep these edits:

- edits of the lanes L1-L4
- a Steps change. UNDO keeps the current Steps.

UNDO also sets the selection back to the selection before the step.

These actions clear the UNDO steps: a bit change, a project load, and PASTE or CLEAR of the edited bit (BITS page).

The project does not keep the selection. A bit change clears the selection.

Other touch areas:

- Ruler: drag sideways to scroll (by whole steps), drag up or down to zoom (Steps/Page: 1 step for each 12 px; up = fewer steps). The step under the finger stays in place.
- Degree labels at the left: drag up or down to scroll the rows.
- Velocity lane: drag a note's bar up or down to set its velocity.

Marks on the notes: thin gaps where the ratchets (RATCH) fall, a ramp for a note with GLIDE, a ring for a note with a chance operation. The selected note is green, drawn as in the Max roll: a dim body with its ratchet hits on top. Each hit starts at its place in the note and is DUTY of a hit long; its brightness (4 steps: 30, 55, 80, 100 %) follows its velocity (VEL with FADE). With RATCH 1 the whole note is one hit, its brightness by VEL. The CHANCE page shows the chance lanes of the first selected note; Clear Ops and Clear All Ops (SETUP page) remove them.

The Q-Links (the 4 banks show right of the roll; the bank names are not shown on the screen). Columns 1-3 are the same on the NOTE page:

| Bank | Knob 1 | Knob 2 | Knob 3 | Knob 4 |
|---|---|---|---|---|
| PITCH | Note (select, 1-64) | Degree (in the period) | Period (-4 to +4) | GLIDE |
| TIME | Move (0-63 snap steps) | Length (1-64 snap steps) | Nudge (1/96 step, -32 to +31) | Entry Len |
| SHAPE | VEL | RATCH | FADE | DUTY |
| VIEW | View Low (rows, -32 to +31) | View Start (step 1-64) | Bit (1-32) | Snap |

Program Mode Q-Links (the knobs when they control the plugin, not the screen), one column each: Bit, Range Start, Range End, Direction / Rate, Swing, Ratio, Fine / Prob 1-4 / VEL, RATCH, GLIDE, Nudge (of the selected note).

- Note: past the last note, the knob stays on the last note.
- Degree: the full knob turn covers the degrees of the scale mask in the period. Period moves the note by whole periods.

Vertical lines: a dim line at each snap step (not shown when closer than 10 px), a brighter line at each whole step, and the brightest lines at Group (SETUP page, every N steps; 0 = off). Steps/Page (SETUP page, 1-64, default 16) sets how many steps the roll shows.

With the pads:

1. Set Step Entry to on (NOTE page).
2. Pads 1-16 are the 16 visible rows: pad 1 is the bottom row. Each pad adds a note at the cursor, and the cursor moves on by Entry Len. The pads also play the note.
3. If the pads do not match the rows, look at LAST PAD (SETUP page, under Pad 1 Note) while you press pad 1, and set Pad 1 Note to that value.
4. Pad 1 Note cannot be 45-91, because the rows must not overlap the bit notes (60-91). The knob jumps from 44 to 92. If pad 1 sends a note in this range, change the pad notes on the MPC.

On the NOTE page, select a note with Note and change it with Degree, Period, Move, Length, Nudge and the lanes. DELETE (a button) removes the selected note.

Press Play on the MPC to play the bit.

## Arrange the bits

MIDI notes 60-91 on the scalaSeq track select the bits: note 60 is bit 1, note 61 is bit 2, and note 91 is bit 32. Record these notes in the MPC sequence of the scalaSeq track to arrange the bits. The Root knob (OUTPUT page) calls note 60 "C4". Not known: the name the MPC shows for note 60.

- While the MPC plays, the new bit starts at its Range Start at the time of the note. It plays until the next bit note. A note off does nothing.
- While the MPC is stopped, the note selects the bit. Play starts it.
- The SEQ page and the Bit knob show the selected bit.
- A bit note does not sound and does not enter a note.
- When the MPC jumps (Play, a loop back, a locate), the bit plays from the step that the song position gives, until the next bit note.
- The Bit knob and the tiles of the BITS page also select a bit. While the MPC plays, the new bit starts at the next bar line, at its Range Start.
- The seqSwitch plugin also selects the bit. A seqSwitch command acts as a bit note. The bit notes work as before. See [seqSwitch](../seqSwitch/README.md).

## BITS page

Push the SEQ function key a second time for the BITS page.

- The header shows BIT and the edited bit. Q-Link 13 turns Bit.
- 32 tiles, one for each bit. The playing bit is amber. A bit that waits for the bar line is blue.
- Touch a tile: it selects that bit, as the Bit knob does.
- **COPY**: copies the edited bit with all its data (one touch). All scalaSeq instances use the same copy.
- **PASTE** and **CLEAR** are modes. Touch one to switch it on (lit); this switches the other off. Touch it again to
  switch it off. The project keeps the mode.
  - PASTE on: a touch on a tile puts the copy into that bit. The tile is green for 1 s.
  - CLEAR on: a touch on a tile clears that bit. The tile is red for 1 s.
  - The edited bit does not change. A paste or clear of the playing bit sounds at once.
  - A paste or clear of the edited bit ends the selection and clears the UNDO steps.

## Controls on the pages

- Number parameters are faders. Period, FADE, Nudge and Root Tune fill from the centre.
- Note, Move and Length (NOTE page) are step controls: touch < or > to step one value (the Q-Link also turns them). They stop at the first and last value. Move skips places where the note does not fit.
- Short lists (Snap, Direction, PTN Count, Curve) are pads: the lit (amber) pad is the current choice.
- Long lists (Op, PTN, Rate, Entry Len) are fields that show the current choice. Touch the field: a list of buttons opens (the current choice lit amber). Touch a choice to pick it; the list closes. X closes the list without a change. The Q-Link of the field also steps through the choices.
- Scale is a field too: touch it and the SCALE list opens (8 rows; drag to scroll; touch a row to pick it; X closes).

## The port settings on the MPC

Preferences → MIDI / Sync → Input Ports, entry "scalaSeq MIDI Out" (it is listed while scalaSeq is loaded):

- Global: OFF. With Global on, the port's MIDI goes to the current track (MPC guide p61). With the scalaSeq track selected, its notes come back into scalaSeq and go out again: a loop (seen 2026-11-22: the pads blinked fast and the sound broke up).
- Track: ON, so tracks can select the port as their MIDI Input.

The MPC stores these switches under the port's ALSA number, not its name. If another plugin with a MIDI port loads first, the port can show up as a new entry with the switches reset.

## MPC parameters with paramBridge

scalaSeq sets MPC parameters through paramBridge, not through MIDI Learn. paramBridge is an add-in for the MPC app. Install it as the [root README](../README.md#parambridge) tells.

With paramBridge, scalaSeq can:

- Move a parameter with a lane (L1 to L4), per step.
- Move parameters with the rows of the MATRIX page.
- Set up to 8 parameters on a note with locks.
- Use the PARAM and P MAX operations of CHANCE on a parameter.
- Find a parameter for you: touch LEARN, then move the parameter on the MPC.

Without paramBridge:

- Lanes, locks, PARAM and P MAX set nothing.
- The pitches, gates, the tuning and the other chance operations work as usual.
- The status text shows "paramBridge not loaded".

Where you assign (all targets belong to the edited bit):

- A lane: on the LANE page, show L1-L4 and touch ASSIGN (Q-Link column 1, third). The assign panel opens over the page.
- A lock: on the LOCK page, touch ASSIGN at the right of the Lock fader. The assign panel opens over the page.
- The panel shows the MATRIX row of the slot: "MOD 1 TARGET" to "MOD 4 TARGET" for L1-L4, "MOD 5 TARGET" to
  "MOD 12 TARGET" for Lock 1-8. "from 0" under the title: the rows on one target add up from 0 (see [MATRIX](#matrix)).
- A MATRIX row: touch its TARGET cell.
- The PARAM and P MAX operations: push the CHANCE button again (the ASSIGN sub-page). The PARAM and P MAX pads select the operation.

How to assign (the panel and the sub-page work the same):

1. Touch POPULATE once (again after you add a track or a plugin). It loads the track and parameter names.
2. Touch a track in the TRACK list (4 rows). This only shows its parameters in the PARAM list; it does not change the assignment. A plugin track sets Target to Plug. A drum track sets Target back to the last pad or Prog target of the slot.
3. For a drum track, set Target: a pad (A01-H16) or Prog. For a keygroup track, set Target: a keygroup (KG 1-KG 128) or Prog. For a pad or keygroup, set LAYER (under the TRACK list): Pad or Keygroup (its own parameters), Layer 1-8 (the parameters of that layer), or All Layers (one target that writes the parameter on all 8 layers). When the slot has a layer parameter of the shown pad or keygroup, LAYER also moves the slot to the new layer. Keygroup targets and LAYER need paramBridge 0.8.0 or later.
   For an insert effect, turn Target past Prog: Insert 1 to Insert 4 with the name of the effect. Empty inserts are skipped. The PARAM list then shows the parameters of the effect that can be automated. Returns, submixes and outputs are in the TRACK list, after the tracks, if they have an insert effect. If a different effect is in the insert, the target shows "? " and the name (for example "? vastFX") and scalaSeq sends nothing to it. The target works again when the effect is back in that insert. Insert effects need paramBridge 0.9.0 or later.
   To find a parameter by name, touch the SEARCH field right of PARAM. A keyboard opens (123 for digits, DEL, SPACE, CLEAR). The PARAM list shows only the parameters whose name contains the text, in any letter case. "no match": no parameter contains the text. DONE closes the keyboard. The panel forgets the text when it closes.
4. Touch a parameter in the PARAM list. This assigns it (Mode Off becomes Fixed). Touch [none] at the top of the list to remove the assignment. On a plugin track, the PARAM list shows only the parameters that the plugin reports as automatable. "no targets": the plugin has no automatable parameters.
5. Or touch LEARN, then move the parameter on the MPC (a Q-Link, or a control on the screen). The plugin takes the first parameter that changes.
6. X closes the panel.

The hint lines in the panel and on the ASSIGN sub-page show the Q-Links. LAYER is Q-Link 7 on the ASSIGN sub-page, Q-Link 6 in the LANE panel and Q-Link 12 in the LOCK panel. In the MATRIX panel, the four knobs of the row's bank drive TRACK, PARAM, Target and LAYER ("Row knob 1: TRACK" to "Row knob 4: Layer").

The lists: tap a row to pick it; drag a list up or down with the finger to move it row by row; the grey bar at the right shows which part of the list you see. The picked track and the assigned parameter have an amber background. Q-Links scroll the lists one row per step and select nothing: on the ASSIGN sub-page, Q-Link column 2 (top) scrolls TRACK and column 3 (top) scrolls PARAM; in the panel, Q-Link 12 (LANE) or Q-Link 8 (LOCK) scrolls PARAM. A second Q-Link moves PARAM by a page (10 rows) per step: MPC Q-Link 13 (LANE panel), MPC Q-Link 14 (LOCK panel), MPC Q-Link 10 (ASSIGN sub-page).

The chance operations PARAM and P MAX (CHANCE page, Op 1-4):

- PARAM: when it fires on a note, it sets its target to Amount (0-127, sent as 0-1000). After a note without PARAM, the target goes to REST (ASSIGN sub-page, column 4, shown while PARAM is selected; 0-127, default 64).
- P MAX: when it fires on a note, it sets its target to the maximum (1000). After a note without P MAX, the target goes to 0.
- A value is sent only when it changes. At stop, both targets go to their rest values.

The locks and the PARAM and P MAX values go out 3 ms before their note (paramBridge needs up to about 3 ms).

PARAM shows "empty" for a plugin track without a plugin, "use LEARN" for keygroup tracks with a paramBridge older than 0.8.0, and "TODO" for MIDI and audio tracks. CV tracks show CV Out 1 to CV Out 8. The two outputs of a socket are together: 1 and 5, 2 and 6, 3 and 7, 4 and 8. Built-in plugins (for example Solina) show numbers only. MPC parameters without a name show as "id" and the parameter number. With paramBridge 0.8.0 or later, the pad, keygroup, layer and Prog lists show only the parameters that paramBridge allows for the track type.

Targets follow their track by name (paramBridge 0.8.0 or later). When you add or delete a track, a target stays on its track, and the PARAM names are read again. When no track has the name, the target sends nothing, and its track line shows "? " and the name (for example "? Drum 001"). It works again when a track with that name comes back. scalaSeq keeps the names of at most 64 tracks; when all 64 are in use, a new target keeps its track number, as before.

Values are 0-1000 (0-1000 = the whole range of the parameter).

## MATRIX

The MATRIX page is a copy of the MPC's own Mod Matrix page (Track Edit > MOD MATRIX). It has 32 rows on 8 pages.

- The buttons 1-8 at the top select the page (4 rows). The number is orange when the page has a used row (a SOURCE
  or a TARGET), else green. The strip at the left of each row is orange for a used row, else green.
- The columns of a row: SOURCE, AMT, TARGET, DIR, MIN, MAX, VIA SOURCE, AMT, SHAPER, AMT.
- The rows belong to the edited bit. Rows 1-14 are the slots: rows 1-4 are L1-L4, rows 5-12 are Lock 1-8, row 13 is
  PARAM, row 14 is P MAX. Their targets are the targets of the slots, and their sources are the slots. Rows 15-32 are
  free. A lane without a target of its own runs when a row uses it.
- **SOURCE** and **VIA SOURCE**: None; Lanes (Lane 1-4); Locks (Lock 1-8); Ops (PARAM, P MAX). The value of a source
  is its value 0-1000. A row sends at the time of its source: a lane step, a note with a lock, a note with the
  operation.
- **AMT** (-100 to 100, default 100): the amount of the row.
- **TARGET**: the parameter. Touch the cell to open the assign panel of the row.
- **DIR**: the arrow is unipolar, +/- is bipolar. Touch it to change it.
- **MIN**, **MAX** (0-100): the range of the row. Drag the number up or down.
- **VIA SOURCE** and its **AMT**: a second source scales the row.
- **SHAPER** (Linear, Square, Cubic, Inv Square, Inv Cubic, Square Root, Cube Root, Sine, Double Sine, Quantize 0025,
  Quantize 0050, Quantize 0075, Quantize 2550, Quantize 5075) and its **AMT**: the curve of the source.
- Touch SOURCE, VIA SOURCE or SHAPER: a list opens at the left. Touch a group (arrow) to open it, touch an item to pick
  it. The back arrow in the title returns to the groups. The current item has a tick. A touch outside the list closes it.
- The AMT knobs: double-tap the knob (or push Enter) to open the knob editor.
- The rows on one target add up from 0, and the sum stays in the range of the target (0-1000) ("from 0" under TARGET). A row
  with the default settings (AMT 100, DIR unipolar, MIN 0, MAX 100, Linear, no VIA SOURCE) sends the value of its
  source, as the slot did before.
- Q-Links: on MATRIX, a Q-Link bank is a row of the page (on the other pages it is a column). Knob 1 SOURCE, knob 2
  AMT, knob 3 TARGET (one step selects the next or the previous parameter of the row's PARAM list; this can take up to
  about 1 s), knob 4 VIA AMT.
- While the assign panel is open on MATRIX, the row's knobs drive the panel: knob 1 scrolls TRACK, knob 2 scrolls
  PARAM, knob 3 turns Target, knob 4 turns LAYER.

## Pages

| Page | Contents |
|---|---|
| BITS | The second page of the SEQ key: the 32 bits, COPY, PASTE and CLEAR (see [BITS page](#bits-page)). |
| SEQ | The piano roll (see above). "more" at the right end of the ruler: the view has more notes than the page can draw ("+N kept" has priority). Header: COPY takes the selected note with all its settings; PASTE (lit while it waits) puts the copy where you touch the roll next: that pitch, the Snap line under the finger plus the copied Nudge, shortened if there is no room. Push PASTE again to stop waiting. The copy is shared by all scalaSeq instances. |
| NOTE | The selected notes, one column for each set. The controls show the first selected note: Note, Degree, Period, GLIDE / Move, Length, Nudge, DELETE / VEL, RATCH, FADE, DUTY / Step Entry, Cursor, Snap, Entry Len. DELETE removes the selected notes (one touch; it has no Q-Link). |
| CHANCE | Header: < > select the note; NOTE and DEG as on the SEQ page. 4 chance lanes for the selected note, one column for each lane: Op, Prob, PTN, Amount. The lanes run in order 1-4; UNMUTE and UNSKIP undo an earlier lane's MUTE or SKIP (for example MUTE 100 % + UNMUTE 50 % on PTN 1:4). GLIDE (Amount = share of the note) and NO GLIDE switch the glide for one hit. DELAY delays a hit by 1/16 .. 1 step, DELAY % by 1-100 % of a step. |
| LANE | Lane pads VEL / L1 / L2 / L3 / L4. The lane starts at Q-Link column 2 and runs to the right edge (918 px); it shows the SEQ view (View Start, Steps/Page); each step is a thin bar; drag across to draw. Q-Link column 1, left of the lane: STEP (Lane Step, a < value > control: the cursor, a teal column; a touch on the lane also moves it), VALUE (Lane Value, a fader: the value at the cursor, 0-1000) and ASSIGN (the assign panel of the shown lane). When the VEL lane shows, they are NOTE and VEL. NOTE selects one note. VEL is 0-127 (0-100 %). VEL changes all selected notes by the same quantity. Settings of L1-L4 (per bit): Ratio / Steps, Fine / Rate, Direction / Mode, Rest (set at stop). A lane sets its target only when the value changes. |
| LOCK | Lock 1-8 of the selected notes (off or 0-1000), each with ASSIGN at its right / Note < > / Bit. A lock sets its target just before its note. |
| RATE | Rate, Mode (Musical / Ratio), Ratio, Fine (Ratio mode: the step is Rate divided by Ratio + Fine) / Steps, Range Start, Range End, Direction / Swing. Mode, Ratio and Fine are per bit. |
| MATRIX | The 32 MATRIX rows of the edited bit (see [MATRIX](#matrix)). |
| SETUP | Bit (1-32) (COPY, PASTE and CLEAR are on the BITS page) / Steps/Page, Group / PTN Count, Velocity / Pad 1 Note (0-44 or 92-127; LAST PAD under it), Clear Ops (the chance lanes of the selected note), Clear All Ops (of all notes; touch twice within 3 s). |
| OUTPUT | Scale, Root, Root Tune / Out Ch, Voices / Bend Up, Bend Down, Curve. |
| MASK (MASK 2) | Pads laid out like the MPC pads, one for each scale degree: MASK has degrees 0-15 (degree 0 at the bottom left); push the MASK button again for MASK 2 (degrees 16-30). A lit pad (amber frame) is in the scale mask. Touch a pad to put it in or out. Q-Link n is the pad at the same place. |

The page order is SEQ (with BITS), NOTE, CHANCE (with ASSIGN), LANE, LOCK, RATE, MATRIX, SETUP, OUTPUT, MASK. On each page a Q-Link column holds one set of controls ("/" separates the columns above). The orange Q-Link frame starts above the top control, so that the MPC's Q badge does not cover its name (not yet seen on the MPC).

### Lanes

| Lane | Range | Function |
|---|---|---|
| VEL | 0-100 % | Velocity. |
| GLIDE | 0-1 step | The note slides from the pitch before it. |
| RATCH | 1-8 | Hits in the note. |
| FADE | -50 to +50 | Velocity of the ratchet hits: below 0 rises, above 0 falls. At ±50 the quietest hit is 1 % of VEL. Only with 2 or more ratchets. |
| DUTY | 0.05-0.95 | Gate length of each ratchet hit. Only with 2 or more ratchets. |

### Chance operations

Each lane has an operation (Op), a probability (Prob), a pattern (PTN) and an amount. The lanes act from lane 1 to lane 4. PTN `A:B` plays the operation on the A-th of every B loop repeats (or bars, with PTN Count = Bars).

| Group | Operations |
|---|---|
| Play | MUTE, UNMUTE, SKIP, UNSKIP |
| Jump | JMP< (steps back), JMP? (random step), JMP> (steps forward), JMP TO (step number), REVERSE |
| Velocity | VEL- , VEL+ (points), VEL MAX, VEL? (random ± points) |
| Time | GATE-, GATE+ (fractions of a step), TIE, DELAY |
| Repeat | RATCH (hits), REPEAT (extra plays of the step) |
| Pitch | P+, P- (scale degrees), P?+, P?-, P? (random degrees, 0 = up to one period), HOLD, P PREV, P NEXT |

## Scales

All Scala plugins of blackdingus read the scales from one shared folder on the MPC: `/storage/Scales`. Put .scl
and .kbm files there. scalaSeq reads the list when it loads.

- The first entry of the Scale list is the built-in 12-EDO. A file named 12-edo.scl in the folder is not shown a
  second time.
- A list shows at most 64 entries (the built-in entry included).
- The Scale knob selects one entry for each step. A value after the last entry selects the last entry.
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

These parameters can be automated (85): Velocity, Steps, Range Start, Range End, Swing, Rate, Direction, Scale, Root, Root Tune, Out Ch, Voices, Bend Up, Bend Down, Curve, PTN Count, Group, Pad Note, Bit, Op 1-4, Prob 1-4, PTN 1-4, Amount 1-4, Deg 1-31, Rate Mode, Ratio, Fine, Lock 1-8, Lane Steps, Lane Rate, Lane Mode, Lane Ratio, Lane Fine, Lane Dir, Rest, Param Rest.
All other parameters are saved with the project, but are not in the MPC's automation list. The MATRIX rows are saved with the project; they cannot be automated.

## CPU

- The engine runs for each audio sample with comparisons and a few multiplications. Chance rolls and pitch tables are calculated one time for each note or edit.
- A MIDI thread sends the MIDI messages and the paramBridge values. A worker thread writes the display parameters. No system calls occur on the audio thread.
- Host simulator: about 0.01 % CPU for each block (desktop, transport stopped).
- Measured 2026-11-25 (desktop, 128-frame blocks, 16 notes, playing): process() median 1.9 us (0.06 % of a block), p99 about 5 us; a block with an edit or a view change about 4-8 us (p99 about 20 us). Not measured on the MPC One G2 (aarch64, Cortex-A55); the SDK gives no factor for this CPU.
- After a project load the copy for project saving is made on the UI thread (2026-11-25). The audio thread copies the loaded model into place once (reset()), and after an edit only the edited bit (15.5 KB).

## Build and test

From the SDK root (`sdk/`):

```sh
python3 tools/build.py plugins/scalaSeq
python3 plugins/scalaSeq/skin/make_skin.py
python3 tools/build.py plugins/scalaSeq
.sdk-tools/host_sim plugins/scalaSeq/build/native/scalaseq.dylib test --wav plugins/scalaSeq/build/test.wav
sh plugins/scalaSeq/tests/run.sh
```

The skin in `skins/` is hand-written. `skin/make_skin.py` makes it again: the SEQ page, and the other pages from `ui.json`. Run it after each change to `ui.json` or to the parameters.

`tests/run.sh` tests the engine (timing, ratchets and FADE, reverse, play range, SKIP and MUTE, P+ in a scale mask, glide, swing) and the plugin (step entry with the pads, bit notes and the Pad 1 Note limit, preview, note edits, chance lanes, playback to MIDI, delete, the grid display, touch: tap, drag and tap-to-delete, project state).

The shared code (Scala parser, bend values, ALSA port, real-time helpers) is in `../common/`.

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## License

MIT. Based on `dingus.pitchGateSeq` from the dingus Max package by the same author.
