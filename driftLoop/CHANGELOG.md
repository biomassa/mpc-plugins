# Changelog

This file records all notable changes to driftLoop.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.2.0] - 2026-11-29

### Added

- Effects per voice (user 2026-11-29): a resonator (see below), a resonant filter, Drive, Crush, SRR (sample-rate reduction), AM and a tape delay. Order: amp envelope and pad attack / release -> Resonator -> Filter -> Drive -> Crush -> SRR -> AM -> level / pan -> delay -> Master. Each effect has an On / Off button; Off = no effect and no CPU. A switch fades over 10 ms. All effects are Off in a new instance.
  - Filter: a saturating state variable filter. Morph (LP - BP - HP), Cutoff (20 Hz - 20 kHz), Resonance (self-oscillates at the top), Filt Drive.
  - Drive (gain 1-40x), Drive Type (Soft, Hard, Fold), Drive Tone (tilt around 1 kHz), Dirt Mix (dry / wet of Drive, Crush, SRR and AM).
  - Crush (16 to 1 bit), Dither. SRR (44.1 kHz to 50 Hz), SRR Jitter.
  - AM Depth, AM Rate (0.1 Hz - 12 kHz, default 12 Hz), AM Shape (Sine, Square, Random), AM Track (the rate follows the voice's speed, or its pitch in STRETCH).
  - Tape delay, stereo, per voice: Dly Time (10 ms - 2 s, glides like tape), Dly Feedback (0-110 %), Dly Tone, Dly Mix (dry / wet), Wow, Flutter, Saturation, Ping-pong (the first echo starts on the voice's side), Dly Width (0 % = mono echoes, 100 % = full width). Delay Off: the echoes ring out (feedback limited to 90 %), then the delay stops computing.
  - When a voice goes off, its effects fade out over 10 ms (a self-oscillating filter too). The delay echoes go on.
  - Measured on the MPC One G2 (driftLoop's code in a test program): 4 voices with every effect On take 3.4 % of a 128-frame block (VARI) and 9.7 % (STRETCH); without effects 0.8 % and 8.5 %.
- Resonator per voice (user 2026-11-29), from Mutable Instruments Rings (MIT, Emilie Gillet; files in `third_party/mi-rings`): the voice's sound excites a resonator, first in the voice's chain (before the Filter). Models MODAL (60 modes), SYMP (8 sympathetic strings, chords from Structure) and STRING (Karplus-Strong with dispersion). Reso Pitch C0-C8 (default C3; Snap to the tuning with the voice's Snap), Structure, Brightness, Damping, Position, Reso Width (stereo: odd modes left, even right) or Balance (Mono: between output 1 and 2; its own value), Reso Mix. RESO and STEREO / MONO buttons on FX 1; V1-V4 there are smaller, between DRIVE and RESO. Rings' own output limiter. Measured on the MPC One G2: 4 STRETCH voices with every effect and Reso Modal on: 15.1 % of a block on average, 18.5 % worst.
- Pitch in STRETCH: -2400 to +2400 cents (was -1200 to +1200; user 2026-11-29). The Speed knob drives it 1:1.
- PLAY header reset buttons (user 2026-11-29): VARI "1x" (right of the speed text) brings Speed back to 0 c; STRETCH "P 1x" (left of the text) brings Pitch back to 0 c and "T 1x" (right of the text) brings Time back to 1x. The value glides back over 1 s (evenly in cents; Time evenly per doubling, from Freeze evenly on the knob). Knob moves during the glide are ignored. A button is lit in the voice's colour while its value is at 1x / 0 c. A gesture recording records the glide.
- A project load starts the voices again that were playing (Latch voices; Hold voices stay off). Project state version 5 (versions 1-4 still load; nothing starts then).
- EFFECTS function key (before SETUP) with 3 sub-pages: FX 1 (Filter, Drive), FX 2 (Crush / SRR, AM), FX 3 (Delay). The key shows the name of the open sub-page. On / Off buttons above the blocks; V1-V4 buttons at the top right.
- Segment switches (Drive Type, AM Shape; on VOICE: Pad, Direction, Stretch, Re-entry) have their words in the button pictures. Reason: the generator's Text captions do not draw on the MPC One G2 (the buttons were empty, user 2026-11-29).

- Stretch per voice (user 2026-11-29): VARI (varispeed, as before) or STRETCH (pitch and time apart, with the Bungee library, MPL-2.0). In STRETCH the Speed knob is Pitch (-1200 to +1200 cents, Snap as before; Speed and Pitch are separate values) and Time sets how fast the loop moves (0 = Freeze to 4x, 1x at the centre of the knob). A change of mode while the voice sounds crossfades over 20 ms.
- STRETCH reads the loop as a continuous signal (the loop engine with its crossfade, Rand Pos and ping-pong), so loop wraps do not dip. Measured: direct jumps dipped 9-16 dB at wraps near the sample start.
- The gesture recorder also records Time. Project state version 4 (version 1-3 projects still load).
- PLAY header in STRETCH: pitch and time, for example `+386.3c  T 0.50x`.
- A mono sample uses a mono Bungee stretcher, a stereo sample a stereo one (user 2026-11-29).
- Only one STRETCH voice starts per audio block (user 2026-11-29). Measured on the MPC One G2: 4 starts in one block took 87-95 % of a 128-frame block; now 14 %.
- Each STRETCH voice computes its grains in its own block of four. Measured on the MPC: the worst block with 4 voices went from 30 % to 10 %.
- Local SDK changes, kept as patches in `tools/sdk-patches/` with `apply.sh`: `tools/build.py` reads an optional `build` block in `plugin.json` (C++ standard, include folders, defines, extra sources); `framework/mpc_plugin.h` has a `formatName()` hook (a parameter name that changes at run time).

### Changed

- Function keys: PLAY, VOICE, AMP ENV, PAN ENV, EFFECTS, SETUP.
- The engines (VARI, STRETCH) now give the voice before level and pan; level, pan and Master come after the effects. Output with the effects Off is the same as before (checked on rendered test scenes), except in the 20 ms crossfade of a VARI / STRETCH change: there the two engines' pan gains are mixed (difference up to -70 dB).
- Pages (user 2026-11-29): AMP ENV and PAN ENV show the envelopes of the focused voice, in its colour; they replace ENV1-ENV4 and PAN1-PAN4. Function keys: PLAY, VOICE, AMP ENV, PAN ENV, SETUP. The envelopes stay per voice (saved and automatable as before).
- V1-V4 buttons at the top left of VOICE, AMP ENV and PAN ENV change the focused voice (user 2026-11-29).
- Playheads (user 2026-11-29): an 8 x 8 px square that moves in its own strip under the waveform (PLAY) and under the envelope (AMP ENV, PAN ENV): white while the voice plays, grey while it is off. 15 updates per second. Reason, measured on the MPC One G2: the playheads over the waveform and the envelope made the MPC redraw the whole area under them; the MPC's UI thread used 40 % (PLAY) and 77 % (ENV page) of one core, 2.5 % on VOICE. driftLoop now sends about 45 display updates per second (was about 270).
- Q-Links on PLAY and the VOICE page (user 2026-11-29): 5-8 Speed (Pitch), Time, Snap, Stretch; 13-16 Master, Crossfade, Direction, Zoom.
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
- CLEAR on every ENV and PAN page (user 2026-11-29): a tap resets the shape (amp: flat at 100 %, pan: flat at the centre); Rate, Loop / Free, Time and Pad Attack / Release stay.
- Gesture recorder (user 2026-11-29): pads 5-8 (G1-G4 Note, default 79, 81, 83, 84 as measured). Hold = record the voice's circle (pan, level) and Speed every 10 ms (up to 60 s, red ring); release = loop playback (dashed ring, touches on that circle ignored; Speed only if it changed); double tap = clear. Saved in the project (state version 3). LEARN now takes 8 pads.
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
- Q-Links (user 2026-11-29): page 1 Start, Length, Level, Pan; page 2 Speed, Snap, Direction, Zoom; page 3 Rand Pos, Sample, Pad, Re-entry; page 4 Master, Crossfade. The VOICE page has the same layout.
- A new instance puts the voices side by side in the middle (pan -21, -7, +7, +21), at the bottom of the field (level -60 dB, silent).
- Ping-pong with Rand Pos: a new start takes effect at the end turn and a new end at the start turn, so the play position does not jump.
- Level: the field height works like a mixer fader (gain = height squared: middle = -12 dB). Before, the height was linear in dB from -60 dB, so the lower half was not heard (user 2026-11-29). New parameter ids (v1gain ...).
- Sample on VOICE and Q-Link 10: a list, not a knob. The SAMPLE field opens the list panel; Q-Link 10 (Sample List) opens it and then scrolls it.
- ENV pages: Rate is a row of pads under the envelope (the header shows only the voice).
- VOICE: Speed is a bipolar fader, Rand Pos a fader (were knobs).
- ENV pages: RATE / TIME, PAD ATTACK and PAD RELEASE are selectable controls (touch, Q-Link, data wheel, overlay), not only finger drags. One RATE / TIME knob follows LOOP / FREE. The envelope area is 320 px high.
- Samples (user 2026-11-29): a folder browser over all drives (plus the plugin's own samples) instead of the Content/Samples list. Files load when picked (not all at start), are shared between voices, are freed when unused, and are limited to 5 minutes. Projects store paths (state version 2; 0.1.0 projects still load).

### Changed (CPU)

- A voice that is off (gate closed, release done) no longer computes audio: only its position moves on (wraps, Rand Pos, envelope phases), so Ghost re-entry works as before (user 2026-11-29). Measured before: stopping the voices saved about 1 % of a core of the 6 % that 4 voices take.

### Fixed

- Host simulator state round trip failed about 1 run in 4: the display redrew while the state was saved. The display now also holds still for 300 ms after a save.
- Sample list: a picked file loaded, but the header and the VOICE field kept the old name (user 2026-11-29: "does not get selected"). The pick now also changes the value of the focused voice's mirror Sample parameter, so the MPC re-reads the name.
- Envelope + crossfade clicked (user 2026-11-29): the envelope position jumped at the wrap and was applied to the whole crossfade mix. Now each head of a crossfade gets its own envelope value (the ending one the end of the shape, the incoming one its start). Test: the largest sample step with a ramp envelope was 7-11x the flat one, now below 1.5x for Fwd, Rev and Ping.
- Crossfade made pauses (user 2026-11-29): the next loop faded in from the audio before its start, which is silence when the loop starts at the beginning of the sample (a 200 ms crossfade gave a 200 ms hole). The crossfade now stays inside the loops: the end fades into the start of the next pass and play continues after the faded-in part; ping-pong turns fade between the two directions inside the loop. Test: the quietest 10 ms at the wraps was 18 % of the mean level, now above 30 % for Fwd, Rev and Ping.
- Display parameters after the waveform (Learn, the voice notes, Stop Kills) were not reported to the MPC, so the screen did not follow a LEARN.
- After a project load, a mirror parameter could overwrite the loaded value of the focused voice. The plugin now holds still while a state is restored (a burst of more than 40 outside parameter writes in 5 ms, or the extra state), then waits 300 ms and takes the mirrors from the voice.
