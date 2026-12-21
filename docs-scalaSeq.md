# scalaSeq: user guide

scalaSeq is a monophonic pitch and gate sequencer for Scala tunings on Akai MPC standalone hardware. It makes no sound. It sends its notes through its own MIDI port, "scalaSeq MIDI Out". For each note it sends the nearest 12-TET note and a pitch bend, so keygroup and OPx-4 tracks play it in tune.

For the parameter tables and the technical details, see the [README](scalaSeq/README.md). For the problems that we know, see [knownIssues.md](scalaSeq/knownIssues.md).

## Features

- Scala tunings (.scl) from the shared folder `/storage/Scales` on the MPC, and a built-in 12-EDO. The package has example files: 12-edo, 22edo, 31-edo and ji_7. The project stores the scale.
- A scale mask: select which degrees of the scale the sequence and the pitch operations use.
- A piano roll of 16 rows of scale degrees. The row heights follow the cents of the scale.
- Each note has a start, a length, a scale degree, and the values VEL, GLIDE, RATCH (1-8 hits in the note), FADE and DUTY.
- GLIDE: a pitch-bend slide from the note before.
- 4 chance lanes for each note: mute, skip, jumps, velocity, timing, repeats, pitch operations (up, down, random in the scale, hold), and PARAM and P MAX, which set MPC parameters (with paramBridge).
- Rate, Steps (1-64), Range Start, Range End, Direction and Swing for the sequence. Ratio rates (for example 1.33 or 0.75) with a fine adjustment.
- 8 locks for each note (p-locks). Each lock sets an MPC parameter 3 ms before the note (with paramBridge).
- 4 parameter lanes (L1-L4) with their own steps, rate and direction. Each lane moves one MPC parameter (with paramBridge).
- 32 bits (sequences), selected by MIDI notes, for song arrangement.
- COPY, PASTE and CLEAR of a bit (BITS page).
- A MATRIX page, as the MPC's own Mod Matrix page: 32 rows for each bit. The lanes, locks, PARAM and P MAX are its sources (with paramBridge).
- Notes outside Steps are kept. When you make Steps smaller and then larger again, the notes come back.
- Step entry with the MPC pads.
- Each new note uses the next MIDI channel (Voices), so the release of a note keeps its own bend.

## What you need

- An Akai MPC with MPC OS 3.11.0.12. scalaSeq does not run in the MPC desktop software.
- Preferences → Enhancements (Beta): Enable Enhancements and External Plugin Support on.
- The plugin folder in `VST2 Plugins` on the internal storage.
- For lanes, locks, PARAM, P MAX and the MATRIX rows: paramBridge on the MPC. See [paramBridge](README.md#parambridge) in the README.

## Set up

1. Add scalaSeq to a track (External Plugins). Set the MIDI Input Port of this track to the pads or your controller. Do not use "All Ports".
2. Make one target track for each output channel. Voices (OUTPUT page) sets the number of channels (default 4). For example, make 4 keygroup tracks with the same sample.
3. On each target track, set MIDI Input Port to "scalaSeq MIDI Out", MIDI Input Channel to one channel from Out Ch to Out Ch + Voices - 1, and MIDI Monitor to In.
4. Preferences → Hardware → Global Pitch Bend: set the bend range. Set Bend Up and Bend Down (OUTPUT page) to the same values.
5. Set Curve (OUTPUT page): Sym for keygroups, OPx-4 for OPx-4.
6. Preferences → MIDI / Sync → Input Ports, "scalaSeq MIDI Out": Global off, Track on, Control on.
7. Select a scale on the OUTPUT page. Press Play on the MPC.

After an update of scalaSeq, remove it from the track and add it again.

## The pages

The pages are in this order. The MPC shows 5 page buttons at a time: touch > for the next pages.

| Page | What it does |
|---|---|
| SEQ | The piano roll. Draw, select, move and delete notes with the tools DRAW, SELECT and ERASE. Header: ALL, COPY, PASTE, DEL, UNDO and DUP for the selected notes. The Q-Link banks are at the right. |
| BITS | Push the SEQ button a second time. The 32 bits as tiles: touch a tile to select the bit. COPY, PASTE and CLEAR of a whole bit. |
| NOTE | All values of the selected note, and step entry. |
| CHANCE | The 4 chance lanes of the selected note: Op, Prob, PTN, Amount. < > at the top select the note. Push the CHANCE button again for ASSIGN: the targets of PARAM and P MAX. |
| LANE | The velocity of the notes, and the 4 parameter lanes L1-L4. Draw the lane values with a finger or with Q-Link column 1. ASSIGN opens the assign panel of the shown lane. |
| LOCK | The 8 lock values of the selected notes, each with ASSIGN at its right, Note < > and Bit. |
| RATE | Rate, Mode, Ratio, Fine, Steps, Range Start, Range End, Direction, Swing. |
| MATRIX | The 32 MATRIX rows of the edited bit, 4 rows on each of 8 pages. See [MATRIX](scalaSeq/README.md#matrix) in the README. |
| SETUP | Bit, Steps/Page, Group, PTN Count, Velocity, Pad 1 Note (and LAST PAD), Clear Ops, Clear All Ops. |
| OUTPUT | Scale, Root, Root Tune, Out Ch, Voices, Bend Up, Bend Down, Curve. |
| MASK | One pad for each scale degree. A lit pad is in the scale mask. Push the MASK button again for MASK 2 (degrees 16-30). |

On every page, each Q-Link column holds one set of controls. The orange frame shows the column that the 4 Q-Links control.

## Make a bit

On the SEQ page:

- Select a tool with the DRAW, SELECT and ERASE buttons (below the Q-Link banks). The active tool is green.
- DRAW: touch an empty place and drag: a new note. The drag sets its length. A tap gives a note of Entry Len.
- DRAW: push a note: you hear it, and it is the only selected note. Drag it to move it in time or in pitch. Drag its right third to change its length. If two or more notes are selected, they all move or change length.
- SELECT: tap a note to select it or to remove it from the selection. Drag on an empty place: a box selects the notes that it touches.
- ERASE: tap a note to delete it. Drag along a row to delete each note under your finger.
- Header: ALL selects all notes. COPY, PASTE, DEL and DUP work on the selected notes. UNDO cancels the last edit (8 steps).
- Hold FREE with a second finger: the drag does not snap.
- On the ruler: drag sideways to scroll, and drag up or down to zoom.
- On the degree labels at the left: drag up or down to scroll the rows.

The selected note is green. Marks on a note show its ratchets, its glide and its chance lanes.

The Q-Link panel at the right has 4 columns: PITCH (Note, Degree, Period, GLIDE), TIME (Move, Length, Nudge, Entry Len), SHAPE (VEL, RATCH, FADE, DUTY) and VIEW (View Low, View Start, Bit, Snap). The NOTE page has the same first 3 columns. Tap a value to put the Q-Links on its column. Drag a value up or down to change it. Double-tap a value to open the big editor.

With the pads:

1. On the NOTE page, set Step Entry to on.
2. Pads 1-16 are the 16 visible rows (pad 1 = the bottom row). A pad adds a note at the cursor and moves the cursor by Entry Len.
3. If the pads do not match the rows, see LAST PAD (SETUP page, under Pad 1 Note) while you push pad 1. Set Pad 1 Note to that value.

## Pitch

- A note has a degree and a period. Degree selects the degree in the period. Period moves the note by whole periods (octaves in most scales).
- The scale mask (MASK pages) limits the degrees. The Degree knob and the pitch operations use only the degrees in the mask.
- Root and Root Tune (OUTPUT page) set the pitch of degree 0.

## Chance

Each note has 4 chance lanes (CHANCE page). For each lane, set:

- Op: what happens (for example MUTE, JMP?, VEL?, RATCH, P?+, GLIDE).
- Prob: how often it happens.
- PTN: on which loop repeats it can happen. `1:4` = only in the first of every 4 repeats.
- Amount: how much (steps, points, hits or degrees, as the operation needs).

The lanes act in the order 1 to 4.

## Locks and parameter lanes

Locks, lanes and the PARAM and P MAX operations set MPC parameters directly through paramBridge. You do not need MIDI Learn. Without paramBridge they set nothing, and the ASSIGN page shows "paramBridge not loaded".

- LOCK page: set the lock values of a note (0-1000). Each lock sets its parameter 3 ms before the note.
- LANE page: select L1, L2, L3 or L4. Set Steps and Rate. Draw the values with a finger (0-1000). A red line under the bars shows the current step. The lane sets its parameter only when the value changes. When the MPC stops, it sets the Rest value.
- Draw with the Q-Links: on the LANE page, Q-Link column 1 (left of the lane) has STEP and VALUE. STEP (knob 1, or < >) moves the cursor (a teal column); VALUE (knob 2) sets the value at the cursor. A touch on the lane also moves the cursor. With VEL shown they are NOTE (select the note) and VEL.
- 0-1000 is the whole range of the parameter.

To give a lock, a lane or an operation a parameter:

1. Open the assign panel: touch ASSIGN next to the lock (LOCK page) or the lane (LANE page), or touch the TARGET cell of a MATRIX row. The panel title shows the MATRIX row, for example "MOD 1 TARGET" for L1. For PARAM and P MAX, push the CHANCE button again (ASSIGN) and select PARAM or P MAX.
2. Touch POPULATE once. It loads the names of the tracks and their parameters. Touch it again after you add a track or a plugin.
3. Touch a track in the TRACK list. For a drum track, set Target: a pad (A01-H16) or Prog. For a keygroup track, set Target: a keygroup (KG 1-KG 128) or Prog. For a pad or keygroup, set LAYER: Pad or Keygroup, Layer 1-8, or All Layers. To find a parameter by name, touch the SEARCH field right of PARAM and type the text.
4. Touch a parameter in the PARAM list. Touch [none] at the top of the list to remove it.
5. Or touch LEARN, then move the parameter on the MPC. scalaSeq takes the first parameter that changes.
6. X closes the panel.

The targets belong to the edited bit.

PARAM sets its target to Amount (0-127, sent as 0-1000), and to Param Rest after a note without it. P MAX sets its target to 1000, and 0 after a note without it.

## Bits and song arrangement

- There are 32 bits. Select one with the Bit knob (VIEW bank, LOCK page or SETUP page) or with a tile on the BITS page.
- MIDI notes 60-91 on the scalaSeq track select bits 1-32. Record these notes in the MPC sequence of the scalaSeq track to arrange a song.
- While the MPC plays, a bit note starts the new bit at once. The Bit knob and the tiles start it at the next bar line, at its Range Start.
- The seqSwitch plugin also selects the bit (all seqs together). A seqSwitch command acts as a bit note.
- BITS page: COPY copies the edited bit. PASTE and CLEAR are modes: touch one to switch it on, then touch a tile to put the copy into that bit (PASTE) or to clear that bit (CLEAR). Touch the mode again to switch it off.

## Steps and kept notes

- When you make Steps smaller, the notes after the new end are kept. A note that crosses the end plays cut.
- When you make Steps larger again, the kept notes come back. A cut note gets its full length back, if you did not edit it.
- "+N kept" at the right end of the ruler shows how many notes are kept.
- Kept notes count toward the limit of 256 notes in a bit.
- A Range End at the last step follows Steps.

## Limits

- 256 notes in a bit (kept notes included).
- One note at a time (monophonic). Notes of different pitches can overlap: the later note cuts the earlier note.
- The pitch accuracy depends on the target: keygroups within 0.3 cents, OPx-4 within 3.3 cents (measured with Scala Retuner, which uses the same bend values).
- scalaSeq sends MIDI through its own ALSA port. This is not part of the official SDK, and a later MPC OS can change it.
