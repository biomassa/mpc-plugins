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
- User decision 2026-11-29: BUNGEE (Basic, MPL-2.0) for the Stretch mode, picked by ear on the test renders.
  MPC benchmark (one stereo voice): mean 1.9-2.1 % of a block, max 6-8 %, note-on preroll 0.6-0.7 ms.
  Needs the plugin build at C++20. Selector design: to be decided.

### Stretch mode (Bungee), user decisions 2026-11-29
- Engine: Bungee Basic (MPL-2.0). Only the needed source files (Bungee + Eigen/pffft parts + licence files) are
  committed in driftLoop/third_party/bungee. build.py patched: optional C++ standard per plugin (plugin.json), driftLoop
  = C++20, other plugins stay C++17. User allowed ignoring SDK restrictions where needed.
- Per-voice switch "Stretch" (values VARI / STRETCH; first chosen as Off/On). Off = varispeed as now, no Bungee work. Switching while playing: fixed 20 ms
  crossfade between the engines.
- Stretch On: the Speed knob becomes "Pitch" (name changes with the mode), +-1200 cents, Snap as now. Speed (+-2400,
  Off) and Pitch (+-1200, On) are SEPARATE stored values per voice; the same Q-Link / slot shows the active one.
- New per-voice "Time": 0-4x, 0 = Freeze; 1x at the knob centre (left half 0-1x linear, right half 1x-4x); default 1x;
  value text "0.50x", "Freeze" at 0. Direction still sets Fwd/Rev/Ping.
- Q-Links PLAY/VOICE 5-8 = Speed/Pitch, Time, Snap, Stretch; Direction and Zoom move to 15 and 16.
- VOICE page: Time = fader with the 1x mark at the centre (bipolar look, like Speed).
- VOICE page: Stretch = two segment buttons; the parameter's values are VARI / STRETCH (name 'Stretch').
  Layout: col 2 Speed/Pitch, Time, Snap, Stretch; col 4 Master, Crossfade, Direction, Zoom.
- PLAY header with Stretch On: "+386.3c  T 0.50x" (drag edits pitch); Off: as now.
- Gesture recorder also records Time (played back only if it changed).
- Loop wraps / Rand Pos jumps / ping-pong turns in Stretch: method chosen by me from measured renders (clicks, CPU),
  numbers reported to the user. CHOSEN (2026-11-29, research/stretch/src/wraptest.cpp, out-wrap/results.txt): C =
  Bungee reads a virtual signal (the loop engine at the original rate into a ring, pre-filled before the start).
  Direct jumps (B1/B2) dipped 9-16 dB at wraps near the sample start; C stayed at the material's own level (2-5 dB);
  same CPU. Pre-fill fixed Freeze spikes (7.6/10.2 -> 2.1/1.5).
- Time right half (user 2026-11-29): equal travel per doubling (3/4 = 2x, end = 4x).
- BUILT 2026-11-29 (not installed): see CHANGELOG [Unreleased].

### Pages and playheads (user decisions 2026-11-29 night)
- AMP ENV and PAN ENV (two tabs) for the focused voice replace ENV1-4 / PAN1-4. Function keys: PLAY, VOICE, AMP ENV,
  PAN ENV, SETUP. The envelope in the voice colour.
- V1-V4 buttons at the top left of AMP ENV, PAN ENV and VOICE (focused = filled voice colour, dark text; others dark
  grey, text in their colour). Size 100 x 32 (my choice, told).
- Only the focused voice's envelope playheads update; all playheads 15 x per second.
- Playheads: an 8 x 8 px square in its own strip under the waveform / the envelope, pure white while the voice plays,
  grey while off. (Measured: a playhead over the film-strip area made the MPC's UI thread redraw it: PLAY 40 %,
  ENV 77 % of a core. The MPC's Slider ColourBar draws nothing on the G2.)
- VOICE segment captions: the generator's Text labels (Name labels on top of buttons took the touches).

### Effects (user decisions 2026-11-29, late night)
- Reverb from the patch: NOT now (user unsure); in the Later list. Tape delay is new (not in the patch).
- Everything PER VOICE (4 x): resonant filter, Drive, Crush, SRR, AM, tape delay (+ the Rings resonator, see below). Edited for the focused voice
  (mirror parameters, as VOICE / ENV pages); the per-voice parameters are the saved, automatable ones.
- Chain per voice (user 2026-11-29, revised; Resonator added first, see below): amp envelope + pad attack/release -> Filter -> Drive -> Crush -> SRR ->
  AM -> level/pan -> tape delay (stereo, after pan) -> master. (Envelope first: same in VARI and STRETCH.)
- User: "i need filter and delay to sound great especially".
- Filter: saturating SVF (tanh in the resonance path; user 2026-11-29). Delay: no test renders, tested on the MPC
  (user). My technical choices (told): cubic read of the delay line, DC block in the loop, smoothed controls.
- Dly Mix = dry/wet (100 % = echoes only). Ping-pong: the voice (L+R) feeds the left line, echoes always alternate.
  At voice off (release done) the voice's effects fade out over 10 ms and stop (a self-oscillating filter too); the
  delay echoes ring out on their own. Texts: Drive Tone '+6.0 dB'/'Flat', Dly Tone 'LP 4.20 kHz'/'Flat'/'HP 250 Hz',
  AM Rate '0.10 Hz'/'1.20 kHz', amounts '25%', Crush '8.0 bit', SRR '11.0 kHz'; switches 'Filter On' ... 'Delay On'
  ('V1 Filter On' ...). (user 2026-11-29)
- Delay Off caps the loop gain at 90 % (the tail always dies, then no CPU); Dly Time glides ~0.3 s (user 2026-11-29).
- After the first MPC test (user 2026-11-29): segment switches (Drive Type, AM Shape; VOICE Pad, Direction, Stretch,
  Re-entry) get their words in the button pictures (Text labels do not draw on the G2); On = filled amber + dark text, Off
  = dark grey + grey text. AM Rate default 12 Hz. New 'Dly Width' 0-100 % (default 100 %) for normal and ping-pong
  echoes, FX 3 Q-Link column 3 top (MPC Q-Link 9). Ping-pong: the first echo starts on the voice's side (centre = left).
  Function key keeps the sub-page names FX 1 / FX 2 / FX 3 (the MPC shows the current sub-page's name).
- Project load restores which voices were playing (user 2026-11-29): Latch voices that were on start again (Pad Attack
  fade; STRETCH starts one per block). Hold voices stay off (their pad is not held). State version 5.
- PLAY header reset buttons (user 2026-11-29, built + installed, user: "all seems great"): VARI '1x' right of the speed text (Speed -> 0 c);
  STRETCH 'T 1x' right of the time value (Time -> 1x) and 'P 1x' left of the pitch value (Pitch -> 0 c). Tap = glide
  back over 1 s (focused voice). Look like FWD/REV/PING, lit in the voice's colour while the value is at 1x / 0 c.
  A running gesture recording records the glide like any change. Glide even in cents (Speed, Pitch) and per doubling
  (Time; from Freeze evenly on the knob). Knob / header moves during the 1 s glide are ignored (glide finishes first).
- Pitch in STRETCH: +-2400 c (was +-1200; user 2026-11-29: "it's not a hifi machine!"); same knob scale as Speed.
  The STRETCH pre-fill follows Bungee's measured look-back (2048 + 512 x Time / pitch ratio frames).
- The diagnostic log is removed from the plugin (user 2026-11-29); the test samples stay (user).
  Dirt Mix = dry/wet of Drive..AM.
- Own design (patch only as inspiration). Controls (names <= 12 chars; value texts '1.20 kHz', '350 ms', '8.0 bit',
  '11.0 kHz', '25%', Morph 'LP 100%' style):
  FILTER: Morph (knob; LP left, BP centre, HP right), Cutoff (knob, 20 Hz-20 kHz log), Resonance (fader, self-
  oscillates at the top), Filt Drive (fader, gain 1-8x, tanh).
  DRIVE: Drive (fader, gain 1-40x), Drive Type (switch Soft/Hard/Fold; Fold = sine wavefolder), Drive Tone (bipolar
  knob, tilt +-12 dB at 1 kHz), Dirt Mix (fader).
  CRUSH/SRR: Crush (fader, 16 -> 1 bit, continuous), Dither (fader, TPDF 0-1 LSB), SRR (knob, 44.1 kHz -> 50 Hz log),
  SRR Jitter (fader, hold length random up to +-100 %).
  AM: AM Depth (fader), AM Rate (knob, 0.1 Hz-12 kHz log), AM Shape (switch Sine/Square/Random; Random = new level
  each cycle), AM Track (switch Off/On; rate x the voice's playback ratio).
  DELAY A: Dly Time (knob, 10 ms-2 s, glides like tape), Dly Feedback (fader, 0-110 %), Dly Tone (bipolar knob;
  left LP 18k->1k, right HP 20->1000 Hz, in the feedback loop), Dly Mix (fader).
  DELAY B: Wow (fader; 0.4-0.9 Hz drifting, up to +-8 ms), Flutter (fader; 5-9 Hz, up to +-0.6 ms), Saturation
  (fader; tanh in the loop), Ping-pong (switch Off/On; echoes alternate L/R).
- On/Off per effect (6): Filter, Drive, Crush, SRR, AM, Delay. Default Off. Off = skipped (no CPU). Switching
  crossfades 10 ms. Delay Off stops the input; echoes ring out, then the delay stops computing.
- Defaults (no effect): Morph LP, Cutoff 20 kHz, Resonance 0, Filt Drive 0, Drive 0, Crush 16 bit, SRR 44.1 kHz,
  AM Depth 0, Dirt Mix 100 %; Delay Mix 0, Time 350 ms, Feedback 40 %, Tone centre, Wow 15 %, Flutter 10 %,
  Saturation 30 %, Ping-pong Off.
- Pages: EFFECTS function key before SETUP with 3 sub-pages FX 1 (Filter | Drive), FX 2 (Crush/SRR | AM),
  FX 3 (Delay A | Delay B); blocks in Q-Link columns 1-2, columns 3-4 empty. Faders for 0-100 % amounts, knobs for
  Cutoff, Morph, SRR, AM Rate, Dly Time, tones; switches for choices.
- On/Off = touch buttons (100 x 32, text in the picture: FILTER, DRIVE, CRUSH, SRR, AM, DELAY; On = filled amber +
  dark text, Off = dark grey + grey text) above their blocks at y 1 (CRUSH + SRR both above the Crush/SRR block,
  DELAY above Delay A). On FX pages the V1-V4 buttons move to the top right (x ~700).

### Resonator (Mutable Instruments Rings, MIT; user decisions 2026-11-29; built + installed 2026-11-29)
- Per voice, on the FX 1 page; the voice's sound excites it (like Rings' audio input).
- Models: Modal, Sympathetic strings, String (Rings' three main models), a Model switch per voice. Modal CPU is measured on
  the MPC first.
- Chain: first, before the Filter (envelope -> Resonator -> Filter -> Drive ...).
- Pitch: a note knob, Snap to the Scala tuning when the voice's Snap is On (independent of the loop's speed).
- Stereo: odd modes / strings L, even R, with a Width control; a switchable Mono mode where Width becomes a Balance between
  output 1 (odd) and output 2 (even).
- CPU measured on the MPC (Rings code, 4 voices, 128-frame block): Modal 64 modes 3.8 % mean / 5.5 % worst; 32 modes 2.0 %;
  String 0.9 %; Sympathetic 8 strings 3.8 %.
- FX 1 columns 3-4 (user 2026-11-29): col 3 Reso Model (3-way: MODAL / SYMP / STRING), Reso Pitch, Structure, Brightness;
  col 4 Damping, Position, Reso Width (in Mono shown 'Reso Bal': 'Odd 70%' / 'Even 70%' / 'Equal'), Reso Mix. Header
  buttons: RESO (on/off) above col 3, a STEREO / MONO button above col 4 (reads STEREO amber / MONO grey; tap switches).
  FX 1 only: V1-V4 as 56 x 32 buttons between the DRIVE and RESO headers (x 464-700); RESO at x 706.
- Reso Pitch C0-C8 (16 Hz-4.2 kHz), default C3, text 'C3 +12c'; Snap (voice Snap On) to the Scala degrees around C.
- Defaults = Rings': Modal, Structure 25 %, Brightness 50 %, Damping 30 %, Position 80 % (String) / 99.9 % (Modal),
  Width 100 %, Stereo, Mix 100 %. Off by default.
- Width and Balance are separate stored values (user); the stereo setting is 'Reso Out' Stereo / Mono.

## Later (implement gradually)

- Live input: a small capture effect on the source track feeds the instrument (like the MPC's built-in AIR
  Mother Ducker + its input plugin). Needs a test: effect -> shared buffer -> instrument (same process).
  Retrospective capture ("grab the last N seconds") is the performance-friendly form. The waveform must then
  update while recording (to test).
- Effects from the patch: drive, crush, SRR, AM being built 2026-11-29 (see Effects); the small reverb (allpass 65/67/85 ms after a
  1200 Hz resonator) is open: user unsure what to do with it (2026-11-29).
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
