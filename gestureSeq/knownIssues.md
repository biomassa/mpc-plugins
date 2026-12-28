# Known issues

## Scales

- The list is read when the plugin loads. After you add files to `/storage/Scales`, load the plugin again.
- Files after entry 64 are not in the list.
- Only `/storage/Scales` is read. Scale files on a USB drive or an SD card are not read.
- Not measured on the MPC: one Q-Link detent selects exactly one entry. Without fixed steps, one detent moves 1/128
  of the range (measured with gestureSeq Steps). These knobs have 64 fixed steps in the skin. In gestureSeq, a knob
  with 32 fixed steps moved one value for each detent (seen on the MPC, not logged).

## seqSwitch

- Not tested on the MPC: the switch by a seqSwitch command. Tested in the unit tests only.

## Recorder

- The first time a Dub note plays back, at the very start of the next pass, it can start up to about 10 ms late.
  From the pass after that it plays on time.
- When all voices are in use, recorded notes do not play. Set more Voices, or play fewer live notes.
- The CPU use is not measured on the MPC.
- The project size with full memory (262144 items) is not measured on the MPC.

## SEQ page

- Display changes go to the MPC at most 6 each 10 ms. A scroll, a zoom or a bit change moves many bars, so for
  a moment the screen can show a mix of old and new bars.
- gestureSeq has 2,057 parameters, and its skin has about 2,600 note-brightness pictures. The time to insert it on a
  track is not measured.
- Projects saved with 0.1.0: not tested. If the parameters come in shifted, remove gestureSeq and add it again.
- Degrees above 31 have no row label. Octaves outside -2 to 12 have no octave number.
- The ruler numbers go to step 64.
- With a .kbm whose keys do not rise in pitch, all rows have the same height.
- UNDO during a Dub also removes the edits made during that Dub.
- The CPU use of the page with very large bits is not measured (each change goes through all notes).

## Live latency

- Measured on the MPC One G2 (gestureSeq, 4 voice tracks, driftLoop): gestureSeq sends a live note 0.04-2.9 ms
  (median 1.3 ms) after it reads it. The note waits for the next audio block (128 frames, 2.9 ms). The MPC then needs
  about 6 ms until the voice track plays, and its audio output about 9 ms.

## Voice tracks

- MPEtoOneTrk off: a target goes to the same parameter number on each voice track. The plugin does not check that the tracks have the
  same instrument. If scalaMPE or gestureSeq itself is on one of them, its own controls move.

## Release velocity

- REL CC 119: a voice track whose instrument has a function on CC 119 gets it too. Set REL CC 119 off then.
- Input Track: the MPC sends every note-off to the plugin with velocity 64 (measured on the MPC One G2, MPC OS 3.10.1). gestureSeq sends note-offs with velocity 0, and R writes nothing.
- Input Direct gets the real release velocity (measured with a test plugin: the same events as the track input, plus the release velocity; about 1 ms earlier than the track input).

## Release tails and the bend

- A voice keeps its output channel. A new note on that voice sends a new bend, and the release tail of the previous note on the same track follows it (measured with Scala Retuner: within about 150 ms). gestureSeq gives a new note to the free voice that stopped first, so the tail had the most time to fade. With Voices 1 the bend jump cannot be avoided.

## Not tested on the MPC

- The pages, the lists and the assign panel (built from the percSeq parts, which work on the MPC One G2).
- The CPU use of paramBridge writes with 3 voices and dense pressure.
- The LinnStrument Bend Range 24 against the plugin's fixed 24 pads.
- Not known: what the MPC does with automation recorded before 0.4.0 on a parameter that can no longer be
  automated. Not tested on the MPC.

## Input Direct

- The connection: gestureSeq's input port is not open for connections from other programs, and gestureSeq connects the LinnStrument to it itself. The test plugin used an open port, and the MPC app connected to it as a MIDI output. The closed port is not tested on the MPC.
- gestureSeq looks for the LinnStrument two times each second. Its input thread waits for messages (it wakes at least
  each 20 ms to check). The CPU use is not measured on the MPC.
- Not measured: the time from the LinnStrument message to gestureSeq after the change to waiting (the measurement was
  made with the 1 ms poll).
- With Input Direct: is the setting Preferences → MIDI / Sync → Input Ports → LinnStrument → Track necessary? Unknown (the test plugin was measured with Track on).
- When the LinnStrument disconnects while notes are held, their note-offs do not arrive and the voices keep playing until All Notes Off, a voice steal or a change of Input.
- The EXPR page with four rows (layout not seen on the MPC).
- Two gestureSeq instances with Input Direct both read the LinnStrument. Not tested.

## Q-Link list scroll

- One turn of a list or TARGET Q-Link without a pause moves at most about 64 steps from the middle of its range. Then stop for 1 second and turn again.

## Faders as MIDI

- By default the faders go to the targets as CC 1-8. On some targets these CCs have a function: CC 6 (Data Entry), CC 7 (Volume), CC 8 (Balance). Set other numbers, or Off, on the CC OUT page. Not tested on keygroup and OPx-4 targets.

## Targets that step

- Some plugins apply parameter changes in audible steps. With OP3000 (Stampman3000) as target, FM Bite and Feedback stepped also with Smooth at 50 ms; with LIVEWIRED LW37 the same moves were smooth (user test with scalaMPE). gestureSeq writes a target at most each 10 ms (measured: about 60 writes per second without Smooth, about 92 with Smooth 20 ms).

## LinnStrument setup from the MPC

- gestureSeq talks to the LinnStrument through the ALSA sequencer port; the raw MIDI device is busy while the MPC app runs.
- The replies of the LinnStrument (split read, faders state) come in through gestureSeq's input: with Input Track the track input (works on the MPC One G2), with Input Direct the ALSA input (not tested on the MPC). Without them, SEND paints all columns and says "split not read: all lit".
- The split read about once a second sends a few messages to the LinnStrument. With Input Track its replies come in on the gestureSeq track (MIDI channel 1). If the track records, the MPC may record them. Not tested.
- DEFAULT does not save: after a power cycle the LinnStrument shows the saved lights again.

## Other

- The MIDI channel 1 of the LinnStrument: only CC 1-8 (faders), CC 120 and CC 123 are used. Other messages on channel 1 are ignored.
- The display parameters (lists, names, status) show in the parameter and automation lists of the MPC.
- The output port is not part of the official SDK host contract. A future MPC OS can change this behavior.
- While the assign panel is open, the Min and Max knobs of the first slot of each row (X1, Y1, Z1, R1, F1.1-F8.1) rest in the middle and show 500. The slot still sends its real range. The knob pop-up shows its Min or Max name.
- Some effects change their parameters while they run (for example when you load another effect in a slot of vastFX). A target keeps the number of the parameter. It can then control a different parameter and still show the old name. Touch POPULATE and pick the target again.
- With MPEtoOneTrk off, each voice sets the picked CV output on its own CV track. The MPC then sends the values of all these tracks for the same output. What the jack does with them is not measured. Set MPEtoOneTrk on for CV.
