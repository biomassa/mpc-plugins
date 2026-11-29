# Changelog

This file records all notable changes to driftLoop.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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

### Added

- CLEAR on every ENV and PAN page (user 2026-11-29): a tap resets the shape (amp: flat at 100 %, pan: flat at the centre); Rate, Loop / Free, Time and Pad Attack / Release stay.
- Gesture recorder (user 2026-11-29): pads 5-8 (G1-G4 Note, default 79, 81, 83, 84 as measured). Hold = record the voice's circle (pan, level) and Speed every 10 ms (up to 60 s, red ring); release = loop playback (dashed ring, touches on that circle ignored; Speed only if it changed); double tap = clear. Saved in the project (state version 3). LEARN now takes 8 pads.
- Pan envelope per voice (PAN1-PAN4, sub-pages of ENV1-ENV4): bipolar offset around the field pan, its own points, LOOP / FREE, Rate and Time; off for stereo samples.
- Envelope LOOP / FREE per voice (default LOOP). FREE: own Time per pass, 0.05-30 s (default 2 s).
- Pad Attack and Pad Release per voice (0-10 s, default 0.10 s / 0.50 s, exponential-like curve), on the ENV pages and Q-Links 5 / 6 there.
- Units in the value texts (s, ms, dB): the MPC does not add them.
- Crossfade (SETUP, VOICE, Q-Link 14): 0-200 ms for all voices, default 20 ms (was a fixed 10 ms). It also rounds the ping-pong turns.
- Envelope per voice (pages ENV1-ENV4): 2-16 points over each loop pass, Rate 1/8-8 passes per loop. Tap = add a point, drag = move, double tap = remove.
- Diagnostic log (temporary): every MIDI event and the state each second go to /tmp/driftloop.log on the MPC (RAM).

### Changed (CPU)

- A voice that is off (gate closed, release done) no longer computes audio: only its position moves on (wraps, Rand Pos, envelope phases), so Ghost re-entry works as before (user 2026-11-29). Measured before: stopping the voices saved about 1 % of a core of the 6 % that 4 voices take.

### Fixed

- Host simulator state round trip failed about 1 run in 4: the display redrew while the state was saved. The display now also holds still for 300 ms after a save.

- Sample list: a picked file loaded, but the header and the VOICE field kept the old name (user 2026-11-29: "does not get selected"). The pick now also changes the value of the focused voice's mirror Sample parameter, so the MPC re-reads the name.

- Envelope + crossfade clicked (user 2026-11-29): the envelope position jumped at the wrap and was applied to the whole crossfade mix. Now each head of a crossfade gets its own envelope value (the ending one the end of the shape, the incoming one its start). Test: the largest sample step with a ramp envelope was 7-11x the flat one, now below 1.5x for Fwd, Rev and Ping.

- Crossfade made pauses (user 2026-11-29): the next loop faded in from the audio before its start, which is silence when the loop starts at the beginning of the sample (a 200 ms crossfade gave a 200 ms hole). The crossfade now stays inside the loops: the end fades into the start of the next pass and play continues after the faded-in part; ping-pong turns fade between the two directions inside the loop. Test: the quietest 10 ms at the wraps was 18 % of the mean level, now above 30 % for Fwd, Rev and Ping.

- Display parameters after the waveform (Learn, the voice notes, Stop Kills) were not reported to the MPC, so the screen did not follow a LEARN.
- After a project load, a mirror parameter could overwrite the loaded value of the focused voice. The plugin now holds still while a state is restored (a burst of more than 40 outside parameter writes in 5 ms, or the extra state), then waits 300 ms and takes the mirrors from the voice.

## [0.1.0] - 2026-11-29

### Added

- First version: a barebones free-running looper (MVP). The user's decisions are in `PLAN.md`.
- 4 voices on pads 1-4 (Pad 1 Note, default 37). Per voice: Latch / Hold, Ghost / Restart, sample, Start, Length, Speed (+-2400 cents, Snap to the tuning), Direction (Fwd, Rev, Ping), Rand Pos, Level, Pan.
- 10 ms crossfade at the loop wrap. Shortest loop 50 ms.
- PLAY page: header (voice, sample, speed, direction buttons), waveform of the focused voice with start / end lines that you drag, field with the 4 voices (pan / level) that you drag, sample list.
- VOICE and SETUP pages. Q-Links for the focused voice. The mirror parameters of the focused voice cannot be automated.
- Stop Kills (SETUP, default Off): Off = Stop does not switch the loops off.
- 4 synthesised test samples and the 4 tunings of scalaSeq.
