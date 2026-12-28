# gestureSeq

gestureSeq is an instrument plugin for Akai MPC standalone hardware (MPC OS 3.11.0.12). It records what you
play on a LinnStrument in MPE mode, with all the expression of each note (X, Y, Z, the release velocity) and the
8 faders, and plays it back in a loop. It plays live and recorded notes on the MPC in a Scala tuning (.scl and
.kbm). It contains all of scalaMPE.

> **The plugins are in a VERY EARLY DEVELOPMENT STAGE.** Expect bugs, missing features and changes that break saved projects. A plugin bug can freeze the MPC: save your work often.

## How it works

- The plugin makes no sound.
- The MPC has no MPE support. gestureSeq puts each LinnStrument note on one of 1-4 voices. Each voice has its own MIDI channel (voice 1 = channel 1) and its own target track.
- For each note, gestureSeq sends the nearest 12-TET note and a pitch bend for the difference, through its own MIDI port. The MPC shows this port as "gestureSeq MIDI Out".
- X (the pitch bend of the LinnStrument) counts in pads: one pad is one scale step. A slide ends on the pitch of the pad where your finger stops. Between two pads the pitch changes linearly.
- Y (CC 74) and Z (channel pressure) go to the channel of the voice. The 8 faders of the LinnStrument (CC 1-8 on channel 1) go to the channels of all voices, as the CC numbers set on the CC OUT page.
- Input **Direct** (default): gestureSeq reads the LinnStrument through its own ALSA sequencer input. Thus it gets the real release velocity of each note (the MPC track input gives 64). From its track it uses only the MPC's All Notes Off. Input **Track**: gestureSeq reads the LinnStrument from its track's MIDI input.
- Input Direct: gestureSeq's input thread waits for the LinnStrument and reads each message as soon as it arrives.
  Measured on the MPC One G2 with gestureSeq, 4 voice tracks and driftLoop playing: from the LinnStrument message to
  the first sample of the voice track's sound 4.8-9.8 ms (median 7.6 ms), with the 1 ms poll of the previous build.
  The MPC's audio output adds about 9 ms (384 frames).
- With paramBridge (an add-in on the MPC), X, Y, Z, R (the release velocity) and the faders can also move parameters of the voice tracks. One assignment sets the same parameter on all voice tracks. The expression of voice 1 moves the parameter on the track of voice 1, and so on.

The MPC ignores MIDI that a plugin sends to the host. Thus gestureSeq opens its own ALSA sequencer port, as Scala Retuner does. With Input Direct it also opens an ALSA input and connects the LinnStrument to it. This is not part of the official SDK host contract.

## Recorder

The SEQ page shows the edited bit and has the recorder's buttons (see [SEQ page](#seq-page)). The recorder
parameters also work from the MPC's parameter list, automation and MIDI Learn.

- 32 bits. Each has its own length (1-1024 steps), its notes and its fader moves. The project stores them.
- A recorded note keeps its strike velocity, its release velocity, and all its X, Y and Z moves, relative to the
  note start. Thus a note moves together with its gesture.
- The fader moves (CC 1-8 on channel 1) are recorded as lanes of the bit.
- Recorded notes play through the same voices and tuning as live notes. A change of the scale also changes the
  recorded notes.
- The recorder follows the MPC transport. Times are in steps: a change of Rate plays the whole bit faster or
  slower.

### Parameters

- **Bit** (1-32, default 1): the bit that plays and records. A change while the MPC plays takes effect
  at the next bar line. A bit note takes effect at once (see [Bit notes](#bit-notes)).
- **Steps** (1-1024, default 64): the length of the bit.
- **Steps/Page** (1-1024, default 16): the steps on one page of the SEQ page (Zoom).
- **Rate** (1/32, 1/16T, 1/16, 1/8T, 1/8, 1/4, 1/2, 1 bar; default 1/16): the length of one step.
- **Rec**: records a new take. It clears the bit. While the MPC plays, the recording starts at once: the press
  is step 1 of the take, and the live notes held at the press are recorded from step 1. Press Rec again to stop:
  the length of the take, rounded up to whole steps, becomes Steps. The take goes on playing.
- **Dub**: adds to the bit while it plays. It starts at once. Press Dub again to stop.
- **Play** (Off / On, default On): plays the bit. Rec and Dub set Play to On.
- **Stop**: stops a recording (the take stays) and sets Play to Off.
- **Snap** (Free / Snap, default Free): Snap moves the start of each recorded note to the nearest step. A note
  nearest to the loop end goes to step 1.
- **Beg Trim** (Off / On, default Off; TRIM on the SEQ page): when Rec stops, the loop start moves to the start
  of the first note of the take. The take gets shorter by the same time, and it goes on playing without a jump.
  With Snap, the snapped start of the first note counts. Dub does not trim.
- **Preview** (Off / On, default On; PREVIEW on the SEQ page): a touched note on the SEQ page plays once, with
  its whole gesture, on a free voice.
- **MPC Jump** (Reset / Ignore, default Reset; IGNORE JUMPS on the SETUP page, lit = Ignore): see
  [The MPC loop](#the-mpc-loop).
- **Undo**: removes the last take or Dub pass (at most 8 steps). While you record, Undo throws the take away.
  A change of Bit clears the Undo history.
- **Seq Status**: the recorder's status line (see below).

### How recording works

- Rec or Dub while the MPC is stopped: the button is lit (armed), and the recording starts at the loop start
  when the MPC plays.
- Dub during Rec: Rec stops (this sets the length), and Dub starts at once.
  Rec during Dub: Dub stops, and Rec starts at once.
- Dub: a note held across the loop end is cut there and continues as a new note from step 1.
- Dub: when you move a fader, its old moves are replaced from that point until Dub stops. The rest of its lane
  stays.
- A fader you move overrides its recorded lane until the loop starts again.
- The MPC stops during Rec or Dub: the recording stops and the take stays.
- See [The MPC loop](#the-mpc-loop).
- A change of Bit during Rec: Rec stops at once, and the take stays in the old bit. During Dub: Dub stops at the bar
  line where the new bit starts, and the take stays in the old bit. An armed Rec or Dub starts with the new bit.

### The MPC loop

- **MPC Jump Reset** (default): when the MPC sequence loops back, or you locate, gestureSeq puts its loop back on the
  bar grid of the song. Rec and Dub continue. If the MPC loops back before gestureSeq's loop end, the end of the
  bit never plays: the status shows "MPC loop cut the bit" until the next REC, DUB or STOP. Make the MPC
  bit at least as long as the gestureSeq bit.
- **MPC Jump Ignore**: gestureSeq runs its own loop from MPC Play to MPC Stop. Loop-backs and locates do not move it.
  Each MPC Play starts the loop at step 1.

### Bit notes

Notes 60-91 on MIDI channel 1 of gestureSeq's track select bits 1-32. While the MPC plays, the bit
starts at that note. Thus the MPC sequence can switch the gestureSeq bits.

The seqSwitch plugin also selects the bit. A seqSwitch command acts as a bit note on channel 1, in both Input
modes. The bit notes work as before. See [seqSwitch](../seqSwitch/README.md).

### Voices

Live notes and recorded notes share the 1-4 voices. A live note takes the voice of the oldest recorded note.
A recorded note never takes a voice: when no voice is free, it does not play.

### Status line

- "REC armed: starts with the MPC"
- "DUB armed: starts with the MPC"
- "Max length: recording stopped" (Rec reached 1024 steps)
- "Memory full: recording stopped" (all 32 bits together hold at most 262144 notes, expression events and
  fader moves)
- "MPC loop cut the bit" (see [The MPC loop](#the-mpc-loop))
- "Memory full: not pasted" (for 3 s: PASTE, DUP or a PASTE on the BITS page would go over the memory limit; nothing is pasted)
- When the memory is nearly full, the oldest UNDO steps are removed first.

## SEQ page

SEQ is the first tab. The roll shows the notes of the edited bit as bars, without their expression. Each row is
one pad key of the scale (keys that a .kbm does not map are left out). The row labels show octave.degree (degree from
1); the root rows are white and bold. The first view puts the root key on row 4 from the bottom.

**Header**

- SEQ, NOTE n/m (the first selected note / the notes on the page), DEG (the pad key of the first selected note).
- **<** n/m **>**: the page.
- **ALL** (select all notes of the bit), **COPY**, **PASTE**, **DEL**, **UNDO**, **DUP**: as in scalaSeq. COPY and
  PASTE take the notes with their whole gestures.
- **SELECT** / **ERASE**: the touch tool for the roll.

**Selection**

Every note control changes exactly the selected notes. The knobs show the first selected note (teal). With nothing
selected the note knobs show "-" and do nothing, and COPY, DEL and DUP do nothing.

**Touch**

- SELECT: a tap on a note adds it to the selection or takes it out (with PREVIEW on, the note also plays once).
  A drag on empty roll draws a box that selects the notes in it; a tap on empty roll clears the selection.
- Drag a note to move it in time and by rows. A selected note moves the whole selection: the other notes follow when
  you lift the finger. SNAP moves whole steps (each note keeps its offset), FREE moves 1/96 step. Moves stop at step 1
  and the last step. Moved notes may overlap other notes.
- ERASE: a touch on a note deletes it; a drag deletes the notes along the row.
- PASTE: touch PASTE, then touch the roll where the notes go.
- Drag the row labels up or down to scroll the rows. Drag the ruler sideways to scroll the steps, up or down to zoom.
- A drag stops when the bit changes under the finger (end of a Dub pass that recorded something, UNDO, Steps). The
  note stays where it is.

**Q-Links** (one column per bank)

- Column 1: **Note** (the notes on the page, 1-64, in time order; selects one note), **Deg** (the pad key, 0-127),
  **Move** (the step on the page, 1-64; whole steps, the notes keep their offsets; stops at step 1 and the last step),
  **PROB** (0-100 % in steps of 5, default 100 %; the chance that the note plays, rolled on each loop pass).
- Column 2: **Seq** (Bit), **Steps**, **Page**.
- Column 3: **Rate**, **Zoom** (Steps/Page), **Nudge** (-48 to +48: the offset from the note's nearest step, in
  1/96 steps; no wrap).

**Right panel**

- COPY, PASTE and CLEAR of a whole bit are on the [BITS page](#bits-page).
- **PREVIEW** (yellow = on): Preview, see [Parameters](#parameters).
- **TRIM** (yellow = on): Beg Trim, see [Parameters](#parameters).
- **REC** (red), **DUB** (orange), **PLAY** (green), **STOP**. An armed REC or DUB is dim; a running one is full colour.
- **SNAP** / **FREE**: Snap.

**Display**

- The bar brightness shows PROB: 100 % full; 70-95 %: 75 %; 35-65 %: 50 %; 0-30 %: 30 %.
- The red line is the playhead. It moves at most 15 times each second. The ruler shows the recorder status in amber at its right end.
- At most 64 notes on a page are drawn; the ruler shows "+N" for the others.
- Recorded notes appear when they are stored: Rec at its end, Dub at the end of each pass.

## BITS page

Push the SEQ function key a second time for the BITS page.

- The header shows BIT and the edited bit. Q-Link 13 turns Bit.
- 32 tiles, one for each bit. The playing bit is amber. A bit that waits for the bar line is blue.
- Touch a tile: it selects that bit, as the Bit knob does. While the MPC plays, the new bit starts at the next bar line.
- **COPY**: copies the edited bit (its notes and fader lanes, one touch). All gestureSeq instances use the same copy.
- **PASTE** and **CLEAR** are modes. Touch one to switch it on (lit); this switches the other off. Touch it again to
  switch it off. The project keeps the mode.
  - PASTE on: a touch on a tile puts the copy into that bit. The tile is green for 1 s.
  - CLEAR on: a touch on a tile clears that bit (notes and fader lanes) and keeps its Steps. The tile is red for 1 s.
  - The playing bit and the edited bit do not change. A paste or clear of the edited bit is an UNDO step; of another
    bit, it is not.
  - A touch on the bit that REC or DUB records into does nothing.

## Requirements

- An Akai MPC with MPC OS 3.11.0.12. The plugin runs only on standalone hardware.
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.
- A LinnStrument, set up for MPE (from its own menu or from a computer):
  - Left split: MIDI mode Channel Per Note, main channel 1, per-note channels 2-16 (gestureSeq accepts any of them).
  - Bend Range 24. gestureSeq reads X with a range of 24 pads.
  - Right split (optional): 8 faders, CC 1 (bottom row) to CC 8 (top row), channel 1.
- The scale files in `/storage/Scales` on the MPC (see [Scales](#scales)).
- For the parameter assignments: paramBridge (an add-in for the MPC app). Install it as the [root README](../README.md#parambridge) tells. Without it, gestureSeq sends MIDI only.

## Setup on the MPC

1. Preferences → MIDI / Sync → Input Ports → LinnStrument: set **Track** on, so that tracks can select it as their MIDI input. Set **Global** off. With Global on, the MPC sends the LinnStrument to the current track (MPC user guide); the effect on gestureSeq's setup is not measured.
2. Put gestureSeq on a track (for example track 1).
   - Input Direct (default): gestureSeq finds the LinnStrument itself. The status line shows "Direct: no LinnStrument" until it is connected.
   - Input Track: set the track's MIDI input to the LinnStrument, channel All, and set MIDI Monitor to **In**. With MIDI Monitor Auto, the track gets MIDI only while it is armed (measured on the MPC One G2).
3. Make one target track for each voice (default: 3 voices on tracks 2-4). For example, use keygroup tracks with the same sample, or OPx-4 tracks with the same preset. On each target track set:
   - MIDI Input Port: gestureSeq MIDI Out.
   - MIDI Input Channel: 1 for voice 1, 2 for voice 2, and so on.
   - MIDI Monitor: In.
4. In Preferences → Hardware → Global Pitch Bend, set the bend range (24 recommended). Set Bend Up and Bend Down in gestureSeq to the same values.
5. Set Curve: Symmetric for keygroups, OPx-4 for OPx-4.
6. Set First Track to the track of voice 1 (only for paramBridge assignments), and MPEtoOneTrk on the SETUP page off.

## Pages

The tabs: SEQ (with BITS), TUNE, EXPR, FADERS (with CC OUT), MATRIX, SETUP.

The MPC One G2 has 4 Q-Link knobs in one column. On each page, the Q-Link button selects a bank: bank 1 is the top row of controls, bank 2 the next row, and so on. The top knob controls the leftmost control of the row, the next knob the second control, and so on. A frame shows the selected row. Touching a control selects its row.

- SEQ: see [SEQ page](#seq-page).
- TUNE: bank 1 Root, Root Tune, Scale, Mapping; bank 2 Pattern, Primes, Harm, Subharm; bank 3 Bottom-Left, Row Offset.
- SETUP: bank 1 Voices, First Track, Velocity, Smooth; bank 2 Bend Up, Bend Down, Curve, Input.
- EXPR: banks 1-4 = rows X, Y, Z, R (Min, Max of slot 1, Min, Max of slot 2).
- FADERS: banks 1-4 = the four fader rows. CC OUT: bank 1 F1-F4 CC, bank 2 F5-F8 CC.
- MATRIX: banks 1-4 = the four rows of the page (SOURCE, AMT, TARGET, VIA AMT).

### TUNE

- **SCALE** list: the built-in 12-EDO and the .scl files in `/storage/Scales`. Touch a row to choose it. Drag to scroll, or turn the Scale knob.
- **MAPPING** list: Linear and the .kbm files in `/storage/Scales`. The Mapping knob selects an entry.
- Bank 1: **Root** (0-127, the key of scale degree 0, Linear only), **Root Tune** (-100 to +100 cents, Linear only), **Scale** and **Mapping** (select an entry of the lists).
- Bank 2, the LinnStrument pad lights (ported from the Max patch linn.lights.js):
  - **Pattern**: root, ji (colour by prime limit), kite (Kite's colour notation), factors (primes 3 / 5 / 7 as red / green / blue), steps (step sizes), consonance (odd limit), harmonics (the root's harmonic series). Default ji.
  - **Primes**: the highest prime for ji, kite and factors (3, 5, 7, 11, 13; default 7). Shows only for these patterns.
  - **Harm**: harmonics 1-16 or 16-32. **Subharm**: also the subharmonic series. Show only for harmonics.
- Bank 3, the pad layout: **Bottom-Left** (MIDI note of the bottom-left pad; Auto = the root on row 4, column 1) and **Row Offset** (pads between rows, in scale steps; set to the step count nearest a fourth when you choose a scale).
- **SEND**: sends to the LinnStrument the MIDI setup of both splits (Channel Per Note, main channel 1, per-note channels 2-16, Y = CC 74, Z = channel pressure), bend range 24, the row layout, and the light pattern into custom light slot 2, then shows and saves it. The columns of a split with CC faders stay dark (gestureSeq reads the split from the LinnStrument first).
- **DEFAULT**: switches the LinnStrument back to its own note lights (light slot 2 keeps the last pattern).
- The text right of the buttons: the colours of the pattern (2 lines), and under the buttons the result of the last send.
- The pads show the scale degree that gestureSeq plays for each pad, also with a .kbm mapping. Root colour: magenta.
- While gestureSeq runs, it reads the LinnStrument's split about one time each second. When the split changes and light slot 2 shows, it paints the lights again (not saved).

### SETUP

- Bank 1: **Voices** (1-4, default 3), **First Track** (1-32, default 2: the track of voice 1, for paramBridge), **Velocity** (1-200 %), **Smooth** (Off, 1-50 ms, default 20: the paramBridge targets glide to each new value in steps of 10 ms, CV Out targets in steps of an audio block; below 20 ms no glide; the MIDI output is not smoothed).
- Bank 2: **Bend Up**, **Bend Down** (1-24 semitones, must be equal to the targets' bend range), **Curve** (Symmetric for keygroups, OPx-4 for OPx-4), **Input** (Direct or Track, default Direct; see [How it works](#how-it-works)).
- **SEND CONFIG**: sends the LinnStrument global settings stored in `Content/LinnStrument/linnstrument-globals.json` (65 settings, not the split), then saves them in the LinnStrument.
- **FADERS**: turns the LinnStrument's right split into 8 CC faders, or off again. Lit while the LinnStrument shows the faders.
- **IGNORE JUMPS**: MPC Jump (lit = Ignore). See [The MPC loop](#the-mpc-loop).
- **REL CC 119** (default on, lit = On): the plugin sends the release velocity of each note also as CC 119, on the voice's channel,
  before the note-off. A plugin on an MPC track gets the velocity 64 for each note-off, but CC 119 comes through. G1 Native uses it.
  Only with Input Direct. A note that is stopped or that loses its voice sends no CC 119.
- **MPEtoOneTrk** (default on, lit = On): all voices play one MPE instrument on one track, for example G1 Native. Set First Track to
  this track, and its MIDI Input Channel to All. Then all targets (EXPR, FADERS, MATRIX) go to this track only. X, Y and Z come from
  the last note that you played, and stay when you let it go. R comes from the last note that you let go. The MIDI output is the same.
  Off: one track for each voice, as in [Setup on the MPC](#setup-on-the-mpc). The targets go to each voice track.
- The config status (the result of SEND CONFIG and FADERS) is on its own line under the buttons.
- The status lines: the voice tracks and their names, or a problem:
  - "Voices on tracks 2-4" / "Solina x3"
  - "All voices on track 1" / "G1 Native" (MPEtoOneTrk on)
  - "Direct: no LinnStrument" (Input Direct: the LinnStrument is not found, or the connection failed)
  - "paramBridge not loaded: MIDI only"
  - "No /storage/Scales: 12-EDO only"

### EXPR

Four rows: X, Y, Z, R. Each row has two assignment slots (for example X1 and X2). Each slot has:

- **ASSIGN**: opens the assign panel for the slot ("MOD n TARGET", n = the slot's row on the MATRIX page). The button is amber when the slot has a target.
- The name of the target parameter under the button ("-" = no target).
- **Min** and **Max** faders (0-1000): the target range. The fader shows the value as the target shows it. Max lower than Min inverts the direction.

The source values:

- X: the slide from the pad that you struck. The middle of the range is the struck pad. Min is 24 pads down, Max is 24 pads up.
- Y: CC 74, 0-127.
- Z: channel pressure, 0-127.
- R: the release velocity, 0-127. gestureSeq writes it when the note stops and keeps it until the next note-off on that voice. Only with Input Direct; with Input Track, R writes nothing.

### FADERS

Press FADERS one time for faders 1-4, two times for faders 5-8. Each fader has two slots (for example F3.1 and F3.2), as on EXPR. A fader moves its targets on all voice tracks.

Press FADERS a third time for **CC OUT**: F1 CC .. F8 CC, the CC number that each fader sends to the voice channels (Off, 0-119; default: fader n sends CC n). Off: the fader sends no MIDI, but its slots still move their targets. Use this when CC 1-8 have a function on the target (for example CC 7 = volume).

### Assign panel

The title shows the MATRIX row of the slot, for example "MOD 1 TARGET" for X1 and "MOD 23 TARGET" for R1. "from 0"
next to the title: the rows on one target add up from 0 (see [MATRIX](#matrix)).

- **PARAM** list: the parameters of the track of voice 1. Touch a row to assign it. "[none]" removes the target.
  - Plugin tracks: the parameters that the plugin reports as automatable. "no targets": the plugin has none.
  - Drum tracks: TARGET Prog shows the program parameters. TARGET A01-H16 shows the parameters of that pad.
  - Keygroup tracks: TARGET Prog shows the program parameters. TARGET KG 1-KG 128 shows the parameters of that keygroup.
  - With paramBridge 0.8.0 or later, these lists show only the parameters that paramBridge allows for the track type.
  - Built-in MPC synths: "built-in: use LEARN".
  - CV tracks: CV Out 1 to CV Out 8. The two outputs of a socket are together: 1 and 5, 2 and 6, 3 and 7, 4 and 8. LEARN also works.
  - Other tracks (MIDI, audio): use LEARN.
  - "touch POPULATE": the names are not read yet.
- **TARGET** (drum and keygroup tracks, and tracks with insert effects): a pad (A01-H16), a keygroup (KG 1-KG 128),
  Prog, or an insert effect: Insert 1 to Insert 4 with the name of the effect. The list shows the inserts of the track of
  voice 1. With MPEtoOneTrk off, each voice uses the same insert on its own track. If a voice's track has a different
  effect in that insert, gestureSeq sends nothing for this voice. With MPEtoOneTrk on, only the insert on the track First
  Track is used. Insert effects need paramBridge 0.9.0 or later.
- **LAYER** (drum and keygroup tracks, TARGET not Prog): Pad or Keygroup (the parameters of the pad or keygroup),
  Layer 1-8 (the parameters of that layer), or All Layers (one target that writes the parameter on all 8 layers). A
  layer target shows as "L2 Level", an All Layers target as "All Layers Level". When the slot has a layer parameter of
  the shown pad or keygroup, LAYER also moves the slot to the new layer. TARGET and LAYER need paramBridge 0.8.0 or later.
- **SEARCH**: touch the field right of PARAM. A keyboard opens over the left part of the panel (123 for digits, DEL,
  SPACE, CLEAR). The PARAM list shows only the parameters whose name contains the text, in any letter case. "no match":
  no parameter contains the text. DONE closes the keyboard. The panel forgets the text when it closes.
- **LEARN**: touch it, then move a parameter on one of the voice tracks. The slot gets that parameter. On built-in MPC synths (TubeSynth ...) paramBridge has no parameter names: the slot shows "Param" and the parameter number (for example "Param 30").
- **UNLINK**: removes the target of the slot (as "[none]"). Min and Max stay.
- **POPULATE**: reads the track and parameter names again (for example after you change a plugin).
- The status text shows the target, "no target", or "LEARN: move a parameter".
- **X** closes the panel. Drag the PARAM list to scroll it, or turn knob 1 (one row) or knob 2 (one page, 9 rows) of a Q-Link bank. While the panel is open, the Min and Max knobs of the first slot of each row scroll the list, and their values on the page do not show the real Min and Max. The slot still uses its real Min and Max, and the knobs show them again when the panel closes.

### MATRIX

The MATRIX page is a copy of the MPC's own Mod Matrix page (Track Edit > MOD MATRIX). It has 32 rows on 8 pages.

- The buttons 1-8 at the top select the page (4 rows). The number is orange when the page has a used row (a SOURCE
  or a TARGET), else green. The strip at the left of each row is orange for a used row, else green.
- The columns of a row: SOURCE, AMT, TARGET, DIR, MIN, MAX, VIA SOURCE, AMT, SHAPER, AMT.
- Rows 1-24 are the slots: rows 1-6 are X1, X2, Y1, Y2, Z1, Z2; rows 7-22 are F1.1 to F8.2; rows 23-24 are R1 and R2.
  A row starts with the source of its slot. Its TARGET is the target of the slot, and its MIN and MAX are the Min and
  Max of the slot (MATRIX shows them as 0-100). Rows 25-32 are free.
- **SOURCE** and **VIA SOURCE**: None; Expression (Bend X, Slide Y, Press Z); Note (Velocity, Release R, Note); Faders
  (Fader 1-8). Bend X, Slide Y, Press Z, Release R and the faders are the values of EXPR and FADERS. Velocity is the
  strike velocity (0-127). Note is the note number from the LinnStrument (0-127). Recorded notes and fader lanes write
  the same sources as live play.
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
- The rows on one target add up from 0, and the sum stays in the range of the target ("from 0" under TARGET). A row
  with the default settings (AMT 100, DIR unipolar, Linear, no VIA SOURCE) sends Min + (Max - Min) x the source, as
  the slot did before. Smooth glides the sum.
- Q-Links: bank n is row n of the page. Knob 1 SOURCE, knob 2 AMT, knob 3 TARGET (one step selects the next or the
  previous parameter of the row's PARAM list), knob 4 VIA AMT.
- While the assign panel is open on MATRIX, the row's knobs drive the panel: knob 1 scrolls PARAM by one row, knob 2 by
  one page, knob 3 turns TARGET, knob 4 turns LAYER.

## Voices

- A new note uses a free voice. The free voice that stopped first gets the note. Its release tail had the most time to fade (a new bend also bends the tail on that track).
- When all voices are in use, the oldest note stops and the new note takes its voice.
- With Voices 1, the last note plays (monophonic).
- All Notes Off (CC 120 or 123) stops all voices.

## Scales

All Scala plugins of blackdingus read the scales from one shared folder on the MPC: `/storage/Scales`. Put .scl
and .kbm files there. gestureSeq reads the list when it loads.

- The first entry of the Scale list is the built-in 12-EDO. A file named 12-edo.scl in the folder is not shown a
  second time. The first entry of the Mapping list is Linear.
- A list shows at most 64 entries (the built-in entry included).
- The Scale knob selects one entry for each step. A value after the last entry selects the last entry.
- The project stores the scale and the mapping. A project keeps its tuning if you rename or delete the file.
  If the file is not in the folder, the cell shows the stored name and no row of the list is lit.
- The package has example files in the folder `Scales`. Copy them to `/storage/Scales` (see INSTALL.txt):

| File | Description |
|---|---|
| 12-edo.scl | 12 equal divisions of the octave. |
| 22edo.scl | 22 equal divisions of the octave. |
| 31-edo.scl | 31 equal divisions of the octave. |
| ji_7.scl | 7-limit just intonation interpretation of 7-tET (Manuel Op de Coul). |
| 31edo.kbm | Scale degree 0 on MIDI note 60, 261.63 Hz. |

## paramBridge

paramBridge is an add-in for the MPC app. Install it as the [root README](../README.md#parambridge) tells. gestureSeq loads it from `/data/mpc-addins/paramBridge/param_bridge.so` when it starts.

With paramBridge, X, Y, Z, R and the 8 faders can move parameters of the voice tracks (EXPR, FADERS and MATRIX pages).

Without paramBridge:

- The EXPR and FADERS assignments do nothing.
- gestureSeq still plays the notes (with the release velocity in the note-off, Input Direct), the pitch bend, Y, Z and the fader CCs as MIDI.

- gestureSeq writes a target at most one time each 10 ms (100 times per second), and only when the value changes. With Smooth, a new value is reached in steps over the Smooth time. CV Out targets are faster: after every audio block, when the voltage changes by 1 mV or more.
- A slot writes nothing until its source sends a value (a note for X, Y, Z; a note-off for R; a fader move for the faders). Thus loading a project does not change the target parameters.

## Parameters and automation

These parameters can be automated (77): Velocity, Root, Root Tune, Bend Up, Bend Down, Curve, Voices, First Track, Scale, Mapping, X/Y/Z/R 1-2 Min and Max, F1.1-F8.2 Min and Max, F1-F8 CC, Smooth, Pattern, Primes, Harm, Subharm, Bottom-Left, Row Offset, Input, Bit, Steps, Rate.
All other parameters are saved with the project, but are not in the MPC's automation list. The MATRIX rows are saved with the project. Of their settings, only the Min and Max of rows 1-24 (the slots) can be automated.

## CPU

- The plugin does no work for each audio sample.
- For each MIDI event, it reads a table and interpolates between two values.
- A control thread does the rest each 10 ms: scale changes, the lists, the pages.
- A send thread does the paramBridge writes each 10 ms, and those of CV Out targets after every audio block. Thus a slow paramBridge call of the control thread (LEARN, POPULATE, the lists: up to about 1 s) does not stop the writes.

## Build and test

From `sdk/plugins`:

```sh
python3 ../tools/build.py gestureSeq
python3 gestureSeq/skin/make_skin.py
python3 ../tools/build.py gestureSeq
sh gestureSeq/tests/run.sh
../.sdk-tools/host_sim gestureSeq/build/native/gestureseq.dylib test
```

The skin in `skins/` is hand-written by `skin/make_skin.py`. Run it after each change to `ui.json` or to the parameters. It needs `build/params.json`, so build one time before you run it.

The host simulator reports silence. This is correct, because the plugin makes no sound.

`tests/run.sh` tests:

- Slides: one pad is one scale step, a slide ends on the pitch of the target pad, half pads interpolate.
- The clamp at the bend range of the target.
- The order at note-on (bend, CC 74, pressure, then the note), the voice rules, stealing, mono, faders and their output CC (and Off), All Notes Off.
- paramBridge writes (with a fake paramBridge): one write per target each 10 ms, Min and Max, voice tracks, faders on all voice tracks, the status line.
- The SCALE list (a touch picks a scale), the state, and the missing scale folder.
- Input Direct (with a test queue in place of ALSA): track notes ignored, the track's All Notes Off, the release velocity in the note-off, R writes (one, then held), no R with Input Track, the status line, a scalaMPE 0.1.0 state (22 slots).
- The recorder (`tests/test_engine.cpp`, 24 tests): Rec, the length and the replay timing; Dub and Undo; Dub at
  the loop end; Rec to Dub; live notes before recorded notes; the MPC stop; armed Rec; Snap; bit notes; the
  state and broken state data; Undo during Rec; the fader lanes; the maximum length; full memory; a locate; a jump
  during Dub; a Bit change during Dub; MPC Jump; Rec and Dub at once; Beg Trim.
- The SEQ page (`tests/test_seqpage.cpp`, 10 groups): selection, knobs, touch, header and panel buttons, Preview.

## License

MIT. The test scales come from the author's LinnStrument project. ji_7.scl is from the Scala archive (Manuel Op de Coul).
