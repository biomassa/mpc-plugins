# Changelog

This file records all notable changes to driftLoop.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.8.1] - 2026-12-22

### Fixed

- MSEG pages: a touch on a control of the first row (TIME, SYNC, PAD TRIG and, with EDIT on, VALUE, POSITION, MARK) did
  not move the Q-Link frame to its column.

## [0.8.0] - 2026-12-21

### Added

- BITS: 32 bits, as in driftMod and the sequencers of blackdingus. A bit holds the settings of the 4 voices, the MSEG
  marks, the voices that play and the gestures. The samples, SETUP, the REC page settings, MONITOR and MON LEVEL are
  the same in all bits.
- BITS page: the third page of the PLAY key. The header shows BIT n, COPY, PASTE and CLEAR. 32 tiles in 4 rows of 8
  show the bits: the playing bit is amber, a bit that waits is blue. Q-Link 13 selects the bit.
- Touch a tile (or turn BIT) to switch to that bit. While the MPC plays, the switch occurs at the next bar line. While
  the MPC is stopped, it occurs at once. A seqSwitch command switches at its own time.
- At a switch, the LATCH voices of the new bit start as from a pad hit. Voices that are not on in the new bit stop.
  A switch never starts a HOLD voice. A gesture that played when the bit was stored plays again from its start.
- COPY copies the playing bit. All driftLoops share the copy. The copy is lost when the MPC app starts again.
- PASTE and CLEAR are modes. Touch PASTE (it lights): each touch on a tile pastes the copy into that bit, without a
  switch to it. Touch PASTE again to stop. CLEAR works the same way and sets the bit to the default settings. Only one
  of the two modes is on at a time. A touch on the playing bit changes it at once.
- After a paste the tile flashes lime for 1 s, after a clear red. A paste with no copy does nothing and gives no flash.
- The project saves all 32 bits. A project saved with an older version loads into bit 1. Bits 2-32 then have the
  default settings.
- New parameters at the end: Bit (automatable) and the display parameters of the BITS page.
- When the MPC has not enough memory, driftLoop shows a message and does not stop the MPC app: "<name>: not enough
  memory" (sample load; the voice keeps its sample), "REC: not enough memory" (REC goes off), "take not saved: not
  enough memory".

### Changed

- Automation and Q-Link turns no longer step the sound: Master and the effect settings (Morph, Filt Drive, Drive, Drive
  Tone, Dirt Mix, Crush, AM Depth, Dly Feedback, Dly Mix, Dly Tone, Saturation, Dly Width, Reso Width, Reso Bal, Reso
  Mix, Beads Reverb) move smoothly across each audio block. Wow, Flutter and Rec Feedback move over 50 ms. Dly Tone
  still switches from low-pass to high-pass at its centre.
- Sample playback uses cubic interpolation (was linear). Measured on the MPC One G2: at most 0.05 % of one core more
  for each voice.
- PLAY: after a voice change, the waveform is complete in 0.7 s or less (was 1.2 s, measured on the MPC One G2).
  driftLoop sends up to about 1200 display changes per second (was 600). While a waveform column waits, the waveform
  goes first. The MSEG picture is drawn only while an MSEG page is shown, and again when the page opens.
- PLAY: the circles, the playheads, the start and end lines and the modulated values change 30 times per second (was
  15).
- PLAY: with MOD on Start or Length, the start and end lines and the dark area stay at the knob values. They no longer
  follow the modulation. Measured on the MPC One G2: the MPC's screen thread used 47.8 % of one core with the moving
  lines, 9.1 % now.
- AMP ENV, PAN ENV, ENV 1, ENV 2 and MSEG 1-2: while your finger is on the editor, the curve is not shown. The points
  and marks move with your finger. The curve comes back when you lift your finger. Each move redrew the curve on the
  MPC and made its screen slow.
- The MSEG playhead changes 20 times per second (was up to about 100).
- MSEG pages: the MODE name is smaller and the ONCE / LOOP buttons are lower, so the buttons do not cover the name.
- A voice that is off and has its delay On: the delay stops after its echoes die out. It starts again when the voice
  plays.
- When the last driftLoop In closes, its shared memory is released. driftLoop then connects to the next driftLoop In
  that you insert.
- A project load stops REC on all voices. A take that runs stops with its fade and is saved.
- Labels and the text of the OFF buttons are white (were grey). The text in the pictures uses the font Titillium Web.
- Small buttons have a larger touch area (48 px). Their pictures do not change.
- driftLoop has 3234 parameters (was 3253). 567 parameters can be automated (was 566): Bit is added.

### Fixed

- A Restart pad hit on a STRETCH voice after a sample change or a project load could read a sample that was already
  freed (a crash risk), or use the loop of the old file.
- The title of the DEST list on the MSEG pages read past the end of a list (a wrong title or a crash risk). It now
  shows MSEG 1 DEST n or MSEG 2 DEST n.
- Playing gestures could stop the waveform and the MOD pictures from being drawn.
- REC stayed on after a project load and started again on the sample of the new project.
- An LFO with RESET On could start again while the MPC played and its tempo went down (for example with tempoDrift).
- After a project load, a value of the focused voice could change to the value of a knob that was still shown.
- A knob turn at the same time as a switch of its partner was lost (STRETCH: Speed / Pitch; STEREO / MONO: Reso Width
  / Reso Bal; SYNC: Rate or Time / division; the LFO SHAPE: its control on the PW fader). The turn now goes to the new
  partner.
- After a voice change, the SAMPLE field could keep the name of the voice before.
- A click when Beads Reverb starts from 0 (the dry sound dropped for a moment).
- Gesture playback during a project load, and the MSEG marks during a project load, were not protected against a
  change from another thread.

### Removed

- 29 parameters that no page used: E1-E4 and P1-P4 Head, Touch X and Touch Y, P1-P4 Stereo, and the last page probe.
  The parameters after them have new numbers.

## [0.7.0] - 2026-12-14

### Added

- MSEG 1 and MSEG 2 for each voice: two multi-segment modulators. The MOD key shows them after ENV 2.
- An MSEG has up to 16 marks. Each mark has a value and a shape (JUMP, LIN, EXP, LOG) that tells how the value
  arrives at the mark. Touch the editor to add or select a mark. Drag a mark to move it.
- MSEG page header: the MSEG's On / Off button, BIPOLAR / UNIPOLAR, CLEAR, EDIT, DELETE, SNAP (OFF, 1/4, 1/8, 1/16,
  1/32; touch for the next value), V1-V4 and RUN.
- The MSEG line has the colour of the focused voice. The line that arrives at the selected mark is white.
- The MSEG settings are as on the MOD ENV pages: TIME or a tempo division (SYNC), MODE ONCE / LOOP, PAD TRIG, and 4 slots
  with DEST and AMOUNT. MS1 Time, MS2 Time and the MSEG amounts are MOD destinations.
- EDIT: row 3 shows VALUE, SHAPE, POSITION and MARK of the selected mark. The Q-Links of row 3 follow EDIT.
- VALUE moves 0.1 % for each Q-Link click, 1 % when you turn fast. UNIPOLAR: 0 % to 100 % from the left end of the knob.
  BIPOLAR: -100 % to +100 % from the centre.
- POSITION moves the mark 0.1 % of the pass for each click, 1 % when you turn fast. With SNAP on, the mark stops on
  each grid line that it passes. The knob shows where the mark is.
- A new MSEG has one flat mark at 0 (BIPOLAR: at the centre). When you change the polarity of a curve that is still
  flat, the mark moves to the new 0.
- RUN FREE / PLAY for each LFO, MOD envelope and MSEG: a header button right of V1-V4. On the envelope and MSEG pages
  it shows only in LOOP mode. PLAY: the source runs only while the MPC plays. While the MPC is stopped it gives 0
  (no modulation). An LFO waits at PHASE and starts there on Play (the random, noise and chaos shapes continue). A LOOP
  envelope or MSEG waits at its start.
- New parameters for the MSEGs (settings per voice, mirrors and the editor) and for RUN.

### Changed

- AMOUNT 100 % moves the destination over its full range for a UNIPOLAR source (a UNIPOLAR LFO, a MOD envelope or an
  MSEG in UNIPOLAR). A BIPOLAR source moves it by half the range in each direction, as before.
- 1200 parameters fewer: the picture columns of AMP ENV and PAN ENV for each voice are now inside the plugin. No page
  showed them. The picture of the focused voice does not change. driftLoop has 3253 parameters.
- The parameter order changed. A project that was saved with 0.6.1 or older does not load its settings correctly.
- 566 parameters can be automated (was 510): the MSEG Time, Div, Sync and Amt 1-4 of each voice are added.

## [0.6.1] - 2026-12-12

### Fixed

- With SYNC ON, an LFO that is OFF now shows the SYNC division in its picture, not the free RATE. The picture no longer
  changes with the tempo.

## [0.6.0] - 2026-12-11

### Changed

- Fewer parameters can be automated: 510 (was 997). The setup, the pad notes, the sample choice, Pad, Re-entry, the
  MOD destinations, the points of the MOD envelopes and some switches are no longer in the MPC's automation list. They
  are still saved with the project. The list is in the README (Parameters and automation).

## [0.5.0] - 2026-12-10

### Added

- 12 new LFO shapes, after Smooth Rnd: Perlin, Fractal, Drift, Lorenz, Roessler, Logistic, Turing, Henon, Exp Ramp,
  Shark, Bounce, Stepped. They are the shapes of driftMod (shared code). Projects keep their shapes.
- One control value for each shape and each LFO: ROUGH (Fractal), PULL (Drift), CHAOS (Lorenz, Roessler, Logistic,
  Henon), CHANGE (Turing), CURVE (Exp Ramp, Shark), DECAY (Bounce), STEPS (Stepped). Square keeps PW.
- New parameters at the end: V1 L1 Rough to V4 L2 Steps (88, automatable), L1 SP Name, L2 SP Name, Shape List.

### Changed

- LFO pages: SHAPE is a field. Touch it to open a panel with the 19 shapes. Touch a shape to select it; the panel
  closes. The Q-Link steps through the shapes.
- LFO pages: the PW fader shows the control of the shape. Its name line shows PW, ROUGH, PULL, CHAOS, CHANGE, CURVE,
  DECAY or STEPS. For a shape without a control it shows '-' and does nothing. A double tap opens the editor with the
  title SHAPE PRM.
- The MOD destinations L1 PW and L2 PW are now L1 Shape Prm and L2 Shape Prm. They move the control of the LFO's
  shape (PW for Square). For a shape without a control they do nothing.
- Each LFO has its own random noise and chaotic start point, new each time the plugin loads. Two voices with the same LFO settings
  move differently.

## [0.4.0] - 2026-12-07

### Changed

- The tunings come from the shared folder `/storage/Scales` on the MPC, as in the other Scala plugins of blackdingus.
  The plugin has no scale files of its own now.
- The Tuning list starts with the built-in 12-EDO. A file named 12-edo.scl in the folder is not shown a second time.
- The Tuning knob selects one list entry for each step (1-64). A value after the last entry selects the last entry.
- SETUP page: the TUNING list (9 rows) is in column 3. Touch a row to select it. Drag to scroll. The Tuning cell shows
  the name of the tuning in use; a double tap on it does nothing.
- The project stores the tuning (its name and the scale), so a project keeps its tuning if you rename or delete the
  file. Before, the project stored only the position in the list.

### Added

- New parameters at the end: Tuning Name, Tuning Row 1-9, Tuning Sel 1-9, Tuning Touch X, Tuning Touch Y,
  Tuning Bar X0-X9 / Y0-Y9.

### Removed

- `Content/Scales` (12-edo, 22edo, 31-edo, ji_7). The package has these files in the folder `Scales`.

## [0.3.1] - 2026-12-06

### Changed

- At most 6 display changes go to the MPC each 10 ms (was: up to 90 picture columns and all other values in one
  pass each 30 ms). The waveform, MOD ENV and LFO pictures take longer to draw completely. In gestureSeq, a burst of
  display changes made audible clicks (measured on the MPC One G2).

## [0.3.0] - 2026-12-01

### Added

- Beads granular effect per voice, from Mutable Instruments Beads (MIT, Emilie Gillet; files in `third_party/mutable-instruments`), after AM and before level / pan. Page FX 4 (BEADS on / off): Grain Time, Time Rnd, Grain Size, Size Rnd, Grain Shape, Shape Rnd, Grain Pitch (-24 to +24 st, snaps with the voice's Snap), Pitch Rnd, Density (Clock left, Random right), Feedback, Beads Mix, Reverb, Media (DIGI, VINT, CLEAN, DIRTY at Beads' own rates, with rate conversion), Beads Out (Stereo / Mono), Freeze (toggle), Seed (Off / On / Locked, default Locked). Grain Time default 0 % (grains at once). Beads Mix 0 % keeps the dry at its full level (Beads itself: 0.75). The dry stays clean; Beads rings out after the voice stops. Measured on the MPC One G2: 1 voice 0.9-3.3 % of a block on average (2.2-5.8 % worst), 2 voices 1.8-6.8 % (3.2-10.8 % worst).
- MOD per voice: LFO 1, LFO 2, ENV 1, ENV 2 (all Off by default; Off = no CPU), each with 4 destination slots (DEST + AMOUNT -100 to +100 %, around the knob). 70 destinations in 6 groups, picked in the list panel. LFO: Rate 0.01-50 Hz or Sync (1/64 to 8 bars, triplet / straight / dotted), 7 shapes, PW, Phase, Reset at the MPC's play start and loop wrap. ENV: drawn shape, ONCE / LOOP, Time 0.01-30 s or Sync, started by the voice's pad and its row-3 pad (Pad Trig). A playing gesture sets the centre of the parameters it plays; MOD adds on top of it. Function key MOD (between ENV and EFFECTS) with 4 sub-pages. As with the MPC's own LFOs, knobs, values, PLAY markers and circles show the modulated value; a turn sets the centre. LFO pages show the LFO's shape and have a BIPOLAR / UNIPOLAR button (default Bipolar). AMOUNT 100 % = half the destination's range. A violet ring on the PLAY field marks a voice whose Level or Pan is modulated.
- LEARN takes 16 pads: the voice pads, the gesture pads, then row 3 (E1-E4 Note, MOD envelope triggers) and row 4 (R1-R4 Note, REC). New defaults E1-E4 Note 86, 88, 89, 91 and R1-R4 Note 93, 95, 96, 98, measured on the MPC One G2 (plugin track).
- Live recording per voice (REC page, the second page of PLAY). The input comes from the new effect driftLoop In on an audio track (shared memory). REC button and pads 13-16. MODE LOOP (the write head runs through the whole buffer; FEEDBACK 0-100 %, default 75 %) and ROLLING (the region trails the write head; Start = how far back, Length = the region). SYNC (next bar while the MPC plays), INPUT (IN 1, IN 2, STEREO; default IN 1), BUF LEN (1-60 s, default 30 s), FADE (1-50 ms, default 5 ms: the dip where a play head crosses the write head lasts 2 x FADE; no dip without a crossing), CLEAR. A LOOP take is saved as a 32-bit float WAV in /storage/driftLoop Recordings (LiveLoop-YYYYMMDD-HHMMSS-VoiceN.wav) and becomes the voice's file; the next take overwrites it. Buffers (60 s, 21 MB per voice) are reserved at a voice's first REC.
- MONITOR and MON LEVEL per voice (REC page, MON LEVEL default -12 dB): the voice plays its live input through its effects, level and pan (also while the voice is off). driftLoop In is silent while driftLoop runs.
- RELOAD (REC page header): the voice plays again the file it played before REC (not a take). A running take is not saved, and the voice's take file is deleted (unless another voice plays it; older takes stay). The original is saved with the project; CLEAR keeps it (and makes a played normal file the original).
- Pad colours: row 1 the voice colour while the voice plays, row 2 orange (gesture recording) / green (gesture playback), row 3 the voice colour while a MOD envelope runs (LOOP: while On; ONCE: after a trigger), row 4 red (recording), blinking (waiting), dim red (live recording held). Only the driftLoop whose window is on screen paints (a hidden heartbeat label on every page). Unofficial: the MPC's own pad colour message, measured on the MPC One G2.
- A tap on a circle whose gesture plays back selects its voice (it still cannot be dragged).
- MOD ENV 1 / 2: BIPOLAR / UNIPOLAR (default UNIPOLAR; Bipolar works like PAN ENV around the centre line) and CLEAR (back to the default line) in the top bar. A new envelope is a flat line at 100 % (was a rise-fall).
- Speed (VARI) goes down to 0: the left 10 % of the knob slows from 1/4x to 0 (stop). The cents part (1/4x to 4x) is on the rest of the knob.

### Changed

- PLAY Q-Links and VOICE page: column 2 is Speed (Pitch in STRETCH), Time, Direction, Zoom; Snap and Stretch moved to column 4 (Master, Crossfade, Snap, Stretch).
- Start and Length knobs (Q-Links, VOICE page): with the waveform zoomed in, a turn moves them 1 / Zoom as far (the steps match the view).
- REC page Q-Links work in rows (top row first); the other pages stay in columns.
- Function keys: PLAY (sub-pages PLAY and REC), VOICE, ENV (sub-pages AMP ENV and PAN ENV), MOD (LFO 1, LFO 2, ENV 1, ENV 2), EFFECTS (FX 1-4), SETUP (sub-pages SETUP and LEARN). At most 6 keys at the top level, so the function keys do not scroll. The key shows the name of the open sub-page.
- Control names on all pages except PLAY: 34 px, bright white (were 24-26 px, grey); value texts 4 px larger.
- The Mutable Instruments files are in `third_party/mutable-instruments` (was `third_party/mi-rings`), with one stmlib copy for Rings and Beads.
- SETUP: Tuning, MIDI Ch, Master, Crossfade (column 1), Stop Kills (column 2). LEARN: the 16 pad notes, one column per pad row (V, G, E, F); the LEARN button is at the top left.

### Fixed

- Clicks ("zipping") when Start or Length moves across the play head, for example with MOD on Start. A head that is before the loop, within one loop length, now plays on into the loop. Otherwise it goes to the loop with a crossfade (the Crossfade time); jumps that come faster than the crossfade overlap smoothly. A loop crossfade that starts late (the end moved toward the head) is shorter and starts at its beginning. VARI and STRETCH.

## [0.2.0] - 2026-11-29

### Added

- Effects per voice: a resonator (see below), a resonant filter, Drive, Crush, SRR (sample-rate reduction), AM and a tape delay. Order: amp envelope and pad attack / release -> Resonator -> Filter -> Drive -> Crush -> SRR -> AM -> level / pan -> delay -> Master. Each effect has an On / Off button; Off = no effect and no CPU. A switch fades over 10 ms. All effects are Off in a new instance.
  - Filter: a saturating state variable filter. Morph (LP - BP - HP), Cutoff (20 Hz - 20 kHz), Resonance (self-oscillates at the top), Filt Drive.
  - Drive (gain 1-40x), Drive Type (Soft, Hard, Fold), Drive Tone (tilt around 1 kHz), Dirt Mix (dry / wet of Drive, Crush, SRR and AM).
  - Crush (16 to 1 bit), Dither. SRR (44.1 kHz to 50 Hz), SRR Jitter.
  - AM Depth, AM Rate (0.1 Hz - 12 kHz, default 12 Hz), AM Shape (Sine, Square, Random), AM Track (the rate follows the voice's speed, or its pitch in STRETCH).
  - Tape delay, stereo, per voice: Dly Time (10 ms - 2 s, glides like tape), Dly Feedback (0-110 %), Dly Tone, Dly Mix (dry / wet), Wow, Flutter, Saturation, Ping-pong (the first echo starts on the voice's side), Dly Width (0 % = mono echoes, 100 % = full width). Delay Off: the echoes ring out (feedback limited to 90 %), then the delay stops computing.
  - When a voice goes off, its effects fade out over 10 ms (a self-oscillating filter too). The delay echoes go on.
  - Measured on the MPC One G2 (driftLoop's code in a test program): 4 voices with every effect On take 3.4 % of a 128-frame block (VARI) and 9.7 % (STRETCH); without effects 0.8 % and 8.5 %.
- Resonator per voice, from Mutable Instruments Rings (MIT, Emilie Gillet; files in `third_party/mi-rings`): the voice's sound excites a resonator, first in the voice's chain (before the Filter). Models MODAL (60 modes), SYMP (8 sympathetic strings, chords from Structure) and STRING (Karplus-Strong with dispersion). Reso Pitch C0-C8 (default C3; Snap to the tuning with the voice's Snap), Structure, Brightness, Damping, Position, Reso Width (stereo: odd modes left, even right) or Balance (Mono: between output 1 and 2; its own value), Reso Mix. RESO and STEREO / MONO buttons on FX 1; V1-V4 there are smaller, between DRIVE and RESO. Rings' own output limiter. Measured on the MPC One G2: 4 STRETCH voices with every effect and Reso Modal on: 15.1 % of a block on average, 18.5 % worst.
- Pitch in STRETCH: -2400 to +2400 cents (was -1200 to +1200). The Speed knob drives it 1:1.
- PLAY header reset buttons: VARI "1x" (right of the speed text) brings Speed back to 0 c; STRETCH "P 1x" (left of the text) brings Pitch back to 0 c and "T 1x" (right of the text) brings Time back to 1x. The value glides back over 1 s (evenly in cents; Time evenly per doubling, from Freeze evenly on the knob). Knob moves during the glide are ignored. A button is lit in the voice's colour while its value is at 1x / 0 c. A gesture recording records the glide.
- A project load starts the voices again that were playing (Latch voices; Hold voices stay off). Project state version 5 (versions 1-4 still load; nothing starts then).
- EFFECTS function key (before SETUP) with 3 sub-pages: FX 1 (Filter, Drive), FX 2 (Crush / SRR, AM), FX 3 (Delay). The key shows the name of the open sub-page. On / Off buttons above the blocks; V1-V4 buttons at the top right.
- Segment switches (Drive Type, AM Shape; on VOICE: Pad, Direction, Stretch, Re-entry) have their words in the button pictures. Reason: the generator's Text captions do not draw on the MPC One G2 (the buttons were empty).

- Stretch per voice: VARI (varispeed, as before) or STRETCH (pitch and time apart, with the Bungee library, MPL-2.0). In STRETCH the Speed knob is Pitch (-1200 to +1200 cents, Snap as before; Speed and Pitch are separate values) and Time sets how fast the loop moves (0 = Freeze to 4x, 1x at the centre of the knob). A change of mode while the voice sounds crossfades over 20 ms.
- STRETCH reads the loop as a continuous signal (the loop engine with its crossfade, Rand Pos and ping-pong), so loop wraps do not dip. Measured: direct jumps dipped 9-16 dB at wraps near the sample start.
- The gesture recorder also records Time. Project state version 4 (version 1-3 projects still load).
- PLAY header in STRETCH: pitch and time, for example `+386.3c  T 0.50x`.
- A mono sample uses a mono Bungee stretcher, a stereo sample a stereo one.
- Only one STRETCH voice starts per audio block. Measured on the MPC One G2: 4 starts in one block took 87-95 % of a 128-frame block; now 14 %.
- Each STRETCH voice computes its grains in its own block of four. Measured on the MPC: the worst block with 4 voices went from 30 % to 10 %.
- Local SDK changes, kept as patches in `tools/sdk-patches/` with `apply.sh`: `tools/build.py` reads an optional `build` block in `plugin.json` (C++ standard, include folders, defines, extra sources); `framework/mpc_plugin.h` has a `formatName()` hook (a parameter name that changes at run time).

### Changed

- Function keys: PLAY, VOICE, AMP ENV, PAN ENV, EFFECTS, SETUP.
- The engines (VARI, STRETCH) now give the voice before level and pan; level, pan and Master come after the effects. Output with the effects Off is the same as before (checked on rendered test scenes), except in the 20 ms crossfade of a VARI / STRETCH change: there the two engines' pan gains are mixed (difference up to -70 dB).
- Pages: AMP ENV and PAN ENV show the envelopes of the focused voice, in its colour; they replace ENV1-ENV4 and PAN1-PAN4. Function keys: PLAY, VOICE, AMP ENV, PAN ENV, SETUP. The envelopes stay per voice (saved and automatable as before).
- V1-V4 buttons at the top left of VOICE, AMP ENV and PAN ENV change the focused voice.
- Playheads: an 8 x 8 px square that moves in its own strip under the waveform (PLAY) and under the envelope (AMP ENV, PAN ENV): white while the voice plays, grey while it is off. 15 updates per second. Reason, measured on the MPC One G2: the playheads over the waveform and the envelope made the MPC redraw the whole area under them; the MPC's UI thread used 40 % (PLAY) and 77 % (ENV page) of one core, 2.5 % on VOICE. driftLoop now sends about 45 display updates per second (was about 270).
- Q-Links on PLAY and the VOICE page: 5-8 Speed (Pitch), Time, Snap, Stretch; 13-16 Master, Crossfade, Direction, Zoom.
- driftLoop builds with C++20.

### Removed

- The diagnostic log (/tmp/driftloop.log on the MPC: MIDI events, state lines).

### Fixed

- STRETCH starts at low Pitch with high Time: Bungee read up to 6144 frames before the pre-filled part (silence there, a softer start; already at -1200 c with Time 4x). The pre-fill now follows Bungee's measured look-back (2048 + 512 x Time / pitch ratio frames, at least 4096).
- Tape delay: the read position could round to one frame past the end of the delay line (float precision), which read memory outside the line and could put NaN into the feedback loop (the echoes then went silent). Found as a test that failed in 3 of 14 runs; the read index is now computed in double and kept inside the line.
- During a state load the gesture state display (G1-G4 State) no longer overwrites the value being restored (host simulator round trip failed in 6-8 of 30 runs after the effects were added; 0 of 60 now).

## [0.1.0] - 2026-11-29

### Added

- A free running looper with gesture recorder
- 4 voices on pads 1-4 (Pad 1 Note, default 37). Per voice: Latch / Hold, Ghost / Restart, sample, Start, Length, Speed (+-2400 cents, Snap to the tuning), Direction (Fwd, Rev, Ping), Rand Pos, Level, Pan.
- 10 ms crossfade at the loop wrap. Shortest loop 50 ms.
- PLAY page: header (voice, sample, speed, direction buttons), waveform of the focused voice with start / end lines that you drag, field with the 4 voices (pan / level) that you drag, sample list.
- VOICE and SETUP pages. Q-Links for the focused voice. The mirror parameters of the focused voice cannot be automated.
- Stop Kills (SETUP, default Off): Off = Stop does not switch the loops off.
- 4 synthesised test samples and the 4 tunings of scalaSeq.
- CLEAR on every ENV and PAN page: a tap resets the shape (amp: flat at 100 %, pan: flat at the centre); Rate, Loop / Free, Time and Pad Attack / Release stay.
- Gesture recorder: pads 5-8 (G1-G4 Note, default 79, 81, 83, 84 as measured). Hold = record the voice's circle (pan, level) and Speed every 10 ms (up to 60 s, red ring); release = loop playback (dashed ring, touches on that circle ignored; Speed only if it changed); double tap = clear. Saved in the project (state version 3). LEARN now takes 8 pads.
- Pan envelope per voice (PAN1-PAN4, sub-pages of ENV1-ENV4): bipolar offset around the field pan, its own points, LOOP / FREE, Rate and Time; off for stereo samples.
- Envelope LOOP / FREE per voice (default LOOP). FREE: own Time per pass, 0.05-30 s (default 2 s).
- Pad Attack and Pad Release per voice (0-10 s, default 0.10 s / 0.50 s, exponential-like curve), on the ENV pages and Q-Links 5 / 6 there.
- Units in the value texts (s, ms, dB): the MPC does not add them.
- Crossfade (SETUP, VOICE, Q-Link 14): 0-200 ms for all voices, default 20 ms (was a fixed 10 ms). It also rounds the ping-pong turns.
- Envelope per voice (pages ENV1-ENV4): 2-16 points over each loop pass, Rate 1/8-8 passes per loop. Tap = add a point, drag = move, double tap = remove.
- Diagnostic log (temporary): every MIDI event and the state each second go to /tmp/driftloop.log on the MPC (RAM).

### Changed

- Pads: each voice has its own note (V1 Note - V4 Note, default 72, 74, 76, 77) and LEARN on SETUP. Pad 1 Note is gone. Reason (measured on the MPC One G2, 2026-11-29): pads 1-4 on a plugin track sent 72, 74, 76, 77 (a scale layout), so Pad 1 Note + 0..3 never matched and the pads played nothing.
- PLAY: the playhead of the focused voice is always shown: a light tint of the voice colour while the voice plays, grey while it is off.
- Q-Links: page 1 Start, Length, Level, Pan; page 2 Speed, Snap, Direction, Zoom; page 3 Rand Pos, Sample, Pad, Re-entry; page 4 Master, Crossfade. The VOICE page has the same layout.
- A new instance puts the voices side by side in the middle (pan -21, -7, +7, +21), at the bottom of the field (level -60 dB, silent).
- Ping-pong with Rand Pos: a new start takes effect at the end turn and a new end at the start turn, so the play position does not jump.
- Level: the field height works like a mixer fader (gain = height squared: middle = -12 dB). Before, the height was linear in dB from -60 dB, so the lower half was not heard. New parameter ids (v1gain ...).
- Sample on VOICE and Q-Link 10: a list, not a knob. The SAMPLE field opens the list panel; Q-Link 10 (Sample List) opens it and then scrolls it.
- ENV pages: Rate is a row of pads under the envelope (the header shows only the voice).
- VOICE: Speed is a bipolar fader, Rand Pos a fader (were knobs).
- ENV pages: RATE / TIME, PAD ATTACK and PAD RELEASE are selectable controls (touch, Q-Link, data wheel, overlay), not only finger drags. One RATE / TIME knob follows LOOP / FREE. The envelope area is 320 px high.
- Samples: a folder browser over all drives (plus the plugin's own samples) instead of the Content/Samples list. Files load when picked (not all at start), are shared between voices, are freed when unused, and are limited to 5 minutes. Projects store paths (state version 2; 0.1.0 projects still load).

### Changed (CPU)

- A voice that is off (gate closed, release done) no longer computes audio: only its position moves on (wraps, Rand Pos, envelope phases), so Ghost re-entry works as before. Measured before: stopping the voices saved about 1 % of a core of the 6 % that 4 voices take.

### Fixed

- Host simulator state round trip failed about 1 run in 4: the display redrew while the state was saved. The display now also holds still for 300 ms after a save.
- Sample list: a picked file loaded, but the header and the VOICE field kept the old name. The pick now also changes the value of the focused voice's mirror Sample parameter, so the MPC re-reads the name.
- Envelope + crossfade clicked: the envelope position jumped at the wrap and was applied to the whole crossfade mix. Now each head of a crossfade gets its own envelope value (the ending one the end of the shape, the incoming one its start). Test: the largest sample step with a ramp envelope was 7-11x the flat one, now below 1.5x for Fwd, Rev and Ping.
- Crossfade made pauses: the next loop faded in from the audio before its start, which is silence when the loop starts at the beginning of the sample (a 200 ms crossfade gave a 200 ms hole). The crossfade now stays inside the loops: the end fades into the start of the next pass and play continues after the faded-in part; ping-pong turns fade between the two directions inside the loop. Test: the quietest 10 ms at the wraps was 18 % of the mean level, now above 30 % for Fwd, Rev and Ping.
- Display parameters after the waveform (Learn, the voice notes, Stop Kills) were not reported to the MPC, so the screen did not follow a LEARN.
- After a project load, a mirror parameter could overwrite the loaded value of the focused voice. The plugin now holds still while a state is restored (a burst of more than 40 outside parameter writes in 5 ms, or the extra state), then waits 300 ms and takes the mirrors from the voice.
