# Known issues

## Release velocity

- The MPC sends every note-off to the plugin with velocity 64. The real release velocity of the LinnStrument does not arrive (measured on the MPC One G2, MPC OS 3.10.1, 2026-12-01). scalaMPE sends note-offs with velocity 0.

## Release tails and the bend

- A voice keeps its output channel. A new note on that voice sends a new bend, and the release tail of the previous note on the same track follows it (measured with Scala Retuner: within about 150 ms). scalaMPE gives a new note to the free voice that stopped first, so the tail had the most time to fade. With Voices 1 the bend jump cannot be avoided.

## Not tested on the MPC

- The pages, the lists and the assign panel (built from the percSeq parts, which work on the MPC One G2).
- The CPU use of paramBridge writes with 3 voices and dense pressure.
- The LinnStrument Bend Range 24 against the plugin's fixed 24 pads.

## Q-Link list scroll

- The Scale and Mapping cells (TUNE bank 3) scroll the lists with the same method as percSeq. In percSeq the Q-Link scroll sometimes moved several rows for one step, and sometimes backwards. The cause is not known. A finger drag on the list works.

## Faders as MIDI

- By default the faders go to the targets as CC 1-8. On some targets these CCs have a function: CC 6 (Data Entry), CC 7 (Volume), CC 8 (Balance). Set other numbers, or Off, on the CC OUT page. Not tested on keygroup and OPx-4 targets.

## Targets that step

- Some plugins apply parameter changes in audible steps. With OP3000 (Stampman3000) as target, FM Bite and Feedback stepped also with Smooth at 50 ms; with LIVEWIRED LW37 the same moves were smooth (user test, 2026-12-02). scalaMPE writes a target at most each 10 ms (measured: about 60 writes per second without Smooth, about 92 with Smooth 20 ms).

## LinnStrument setup from the MPC

- scalaMPE talks to the LinnStrument through the ALSA sequencer port; the raw MIDI device is busy while the MPC app runs.
- The replies of the LinnStrument (split read, faders state) come in through scalaMPE's track input (works on the MPC One G2). Without them, SEND paints all columns and says "split not read: all lit".
- The split read about once a second sends a few messages to the LinnStrument and its replies come in on the scalaMPE track (MIDI channel 1). If the track records, the MPC may record them. Not tested.
- DEFAULT does not save: after a power cycle the LinnStrument shows the saved lights again.

## Other

- The MIDI channel 1 of the LinnStrument: only CC 1-8 (faders), CC 120 and CC 123 are used. Other messages on channel 1 are ignored.
- The scale list is read when the plugin loads. After you add files to `/storage/Scales`, load the plugin again.
- The display parameters (lists, names, status) show in the parameter and automation lists of the MPC.
- The output port is not part of the official SDK host contract. A future MPC OS can change this behavior.
