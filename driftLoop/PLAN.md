# driftLoop: plan

driftLoop is a free-running (not tempo-synced) looper instrument for the MPC One G2, for live performance.
It is loosely based on the Max patch `oual_qroccss` (Philip Meyer, 2024, after an anonymous 2007 original).
All decisions below are the user's (2026-11-29); see also `.claude/memory/looper-plugin-2026-11-29.md`.

UX and UI are the most important part: this is a LIVE PERFORMANCE TOOL.

## MVP (barebones player): decisions

### Identity
- Name `driftLoop`, manufacturer `blackdingus`, uid `BxDl`. Instrument, 0 inputs, 2 outputs.
- Separate plugin in the repo `sdk/plugins` (biomassa/mpc-plugins). Branch: not decided yet (decide at commit time).

### Voices and pads
- 4 voices. Pads 1-4 (bottom row) play voices 1-4: note = Pad 1 Note (default 37) + 0..3.
- The other 12 pads are free for later creative uses (see Later).
- Per voice: Latch / Hold switch (default Latch). Latch: tap on, tap off. Hold: sounds while held.
- Per voice: Ghost / Restart re-entry (default Ghost). Ghost: the loop keeps running silently and the pad only
  opens a gate. Restart: start from the loop start (the end when reversed).
- MIDI channel: Omni (default) or 1-16.

### Playback per voice
- Sample from `Content/Samples` (WAV), picked from a finger-scroll list panel with the file names (the MPC's
  MenuOverlay opens empty for plugins). List in alphabetical order. The project stores the file name; a missing
  file shows its name in grey and plays silence.
- Start, Length (moving Start keeps the length). Minimum loop length 50 ms.
- Speed: continuous, +-2400 cents (1/4x .. 4x) for every scale. Snap On/Off per voice pulls the speed to the
  degrees of the tuning (degree 0 = original speed). Shown as cents + ratio: `+386.3c x1.250`.
- Direction: Fwd / Rev / Ping-pong.
- Rand Pos: at each wrap, start and end jitter separately (as the patch, so the length changes too).
  100 % = +- the loop's own length. No accumulation: always around the set start/end.
- Crossfade: one setting for all voices, 0-200 ms, default 20 ms; also rounds the ping-pong turns (user 2026-11-29,
  was a fixed 10 ms).
- Level (dB) and Pan.
- One tuning for all voices (`Content/Scales`, scalaSeq's 4 files; default 12-edo). Reuse `common/scala.h`.
- Master volume (parameter 0).

### Pages
- PLAY: split.
  - Header: `V2  sample-name  +386.3c x1.250` in the focused voice's colour.
  - Top ~40 %: waveform of the focused voice (Loopop-style film-strip columns driven by hidden parameters),
    start/end markers, out-of-loop shade, playhead. Touch: grab the nearest marker (start or end) and drag;
    touch inside the loop and drag = move the whole loop. Whole sample by default + Zoom around the loop.
  - Bottom ~60 %: the field with 4 voice markers. x = pan, y = level (top = loud, bottom = silent).
    Drag a marker to move it. Markers: numbered circles 1-4, colours 1 amber, 2 cyan, 3 magenta, 4 lime;
    bright when playing, dim when off; the focused voice has a ring; same colour on its waveform.
  - Edit focus = last touched voice (pad or marker).
- VOICE: all settings of the focused voice, in blocks that match the PLAY Q-Link banks.
- SETUP: Tuning, Pad 1 Note, Master, MIDI channel.

### Q-Links on PLAY (focused voice)
- (user 2026-11-29, proposal B) 1-4: Start, Length, Level, Pan. 5-8: Speed, Snap, Direction, Zoom.
- 9-12: Rand Pos, Sample, Pad (Latch/Hold), Re-entry. 13-16: Master, Crossfade, 2 free.
- ENV pages: Q-Link 1 = Rate.

### Parameters and automation
- Real per-voice parameters are saved and automatable. "Focused voice" mirror parameters drive the Q-Links
  and the pages (the MPC fixes one parameter per Q-Link per page). Unknown, to test: whether the MPC records
  automation for the voice parameter when a mirror is turned.

### New instance
- Voices 1-4 get test WAVs 1-4 (generated material, no licence issues), loop = whole sample, speed 0c,
  Snap off, Fwd, Latch, Ghost, all off until a pad. Field: side by side in the middle (pan -21, -7, +7, +21) at the
  bottom (level -60 dB, silent) (user 2026-11-29).
- Pads: per-voice note (V1-V4 Note, default 72 74 76 77 as measured) + LEARN on SETUP (user 2026-11-29).

### Envelope (user 2026-11-29)
- Per voice, pages ENV1-ENV4, look of the MPC's envelope editor (filled area, line, round handles), no ADSR phases.
- 2-16 points over each loop pass; Rate 1/8, 1/4, 1/2, 1, 2, 4, 8 envelope passes per loop pass.
- Tap empty = add, drag = move, double tap = remove; first and last points move up/down only. New = flat 100 %.
- LOOP / FREE per voice (default LOOP); FREE = own time per pass 0.05-30 s (default 2 s). Under the canvas: LOOP/FREE,
  7 rate pads (or TIME), PAD ATTACK, PAD RELEASE.

### Pan envelope (user 2026-11-29)
- PAN sub-page per ENV page; bipolar through the centre; offset around the field pan (+-100, clamped); own points,
  LOOP/FREE, Rate, Time; off for stereo samples (dimmed + STEREO SAMPLE: PAN ENV OFF). New = flat at the centre.
- ENV/PAN controls as selectable slots; Q-Links 1 Rate/Time (one knob following LOOP/FREE), 2 Pad Attack,
  3 Pad Release, 4 Loop/Free. Canvas 320 px. VOICE: Speed bipolar fader, Rand Pos fader.

### Pad attack / release (user 2026-11-29)
- Per voice, 0-10 s, default 100 ms / 500 ms, exponential-like (ramp^3), on the ENV pages (Q-Links 5 / 6 there).

### Level (user 2026-11-29)
- Field height = fader law, gain = height^2 (middle -12 dB).

## Later: pitch shifting with time kept
- User asked (2026-11-29) about the MPC's algorithms "Super" (Pro pack) and "Pro Ten". Found read-only in /usr/bin/MPC
  3.10.1: zplane elastique (CElastiqueProV3, CElastiqueV3, SOLO, eff), SuperPoweredTimeStretchProcess, AkaiLib,
  AIR, SESP, Resampler time-stretch classes, all linked into the app. No SDK route; using them would mean calling
  undocumented internals of the MPC app (licensed third-party code, breaks with each firmware). Alternative: an
  open-source stretcher compiled into driftLoop, with a per-plugin selector.
  User decision 2026-11-29: own open-source stretcher (licence and CPU on the G2 to be checked), selector per plugin:
  Varispeed (now) / Stretch. Not the MPC internals.
- User 2026-11-29: "use some good sounding open source stretcher"; candidates Signalsmith Stretch (MIT, header-only,
  real-time; best for 0.75x-1.5x per its README) and Bungee (granular real-time; licence likely MPL-2.0, to verify).
  Rubber Band excluded (GPL). Decision: TRY BOTH: test renders of the same loops + CPU on the MPC, user picks by ear.

## Later (implement gradually)

- Live input: a small capture effect on the source track feeds the instrument (like the MPC's built-in AIR
  Mother Ducker + its input plugin). Needs a test: effect -> shared buffer -> instrument (same process).
  Retrospective capture ("grab the last N seconds") is the performance-friendly form. The waveform must then
  update while recording (to test).
- Effects from the patch (not literal): drive, crush, sample-rate reduction, AM, small reverb.
- DONE in 0.1.x: amplitude envelope per voice (ENV1-4). Later maybe: envelopes for pitch or pan.
- The other 12 pads, creative uses (ideas discussed): per-voice actions (reroll, reverse while held, freeze
  while held, capture into the voice), gestures over all voices (scatter, collapse, drift / phasing, mute or
  solo), snapshot / scene pads (tap = recall, hold = store; jump or glide; morph by Q-Link). Velocity scaling.
- Pad pressure: the host passes aftertouch to instruments (host-contract.md); whether the G2 pads send it is
  to be measured.
- Reactivity to incoming MIDI (user 2026-11-29), for example notes retrigger loops.
- Global offset and spread knobs (transpose / jitter / length over all voices; random fan-out, phasing).
- Scenes and morphing.
- Q-Links 14-16 on PLAY are kept free for these.
