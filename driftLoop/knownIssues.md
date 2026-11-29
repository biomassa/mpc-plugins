# Known issues

## Not tested on the MPC

- **Status (0.2.0, 2026-11-29):** tested on the MPC One G2 by the author, in the unit tests and in the host simulator. The items below were open when they were written; some may be answered by now.
- The waveform uses 240 film-strip columns driven by parameters, as Loopop's Grain Synth does on the MPC One G2. Not yet seen in driftLoop on the MPC.
- Not known: does the MPC record automation of a voice parameter (V2 Speed ...) when you turn its mirror (Speed) on a Q-Link? The plugin writes the voice parameter and tells the host.
- The mirror parameters (Start, Speed ... without a voice number) cannot be automated (user 2026-11-29). Not known: do the MPC's Q-Links still drive a parameter that cannot be automated? Test this first on the MPC.
- The waveform sends at most 60 column reports to the MPC for each 30 ms pass (a full redraw takes about 120 ms). This is a precaution after percSeq 1.0.0 (crackles with 51-252 reports per action; that cause is not proven).
- Not known: does the drag on the speed text (a transparent knob with a horizontal drag) work on the MPC?
- Not known: how the Q-Link sidebar of the MPC covers the right part of the waveform and the field.
- CPU measured on the MPC One G2 (2026-11-29, MPC audio threads over 10 s, 4 voices playing): about 20 % of one core with driftLoop, 13.9 % with driftLoop removed, so driftLoop takes about 6 % of one core (the G2 has 8 cores). Measured with the voices still computing while off (19.0 % when stopped); since then a voice that is off only moves its position (not measured on the MPC yet).

- Measured on the MPC One G2 (2026-11-29): the pads send polyphonic aftertouch (pressure per pad) while held. driftLoop does not use it yet (see PLAN.md).

- The envelope line is drawn from 150 columns of 8 px, so slopes show small steps (the MPC's own envelope draws a smooth line). Finer columns need more parameters (now about 1,090).
- Not known on the MPC: the double tap timing (350 ms) on envelope points.
- Host simulator: "instrument produced silence" (WARN) is expected: new voices are at the bottom of the field (silent).

- Not known on the MPC: whether touching an ENV page slot (bound with WithName[...]) banks the Q-Links to it.
- Parameters: 2,444 (percSeq about 1,150, Loopop's Grain Synth about 3,900).

- Pad colours: a plugin cannot set the pad lights. Set them in the MPC's Pad Color mode (user guide p. 337).
- Not known on the MPC: the double tap timing (350 ms) on the gesture pads.

## Stretch (not tested on the MPC)

- CPU of STRETCH was measured on the MPC One G2 with driftLoop's code in a test program beside the MPC app (see README, CPU), not inside the MPC app. Measure it in the app after the install.
- A STRETCH start prepares 93 ms of the loop and starts Bungee: about 0.33 ms (14 % of a block) on the MPC. Only one voice starts per block, so the 4th of 4 pads hit together starts 8.7 ms late.
- Pitch up makes more Bungee grains (256 output frames per grain at +1200 c, 1024 at -1200 c). Measured at +1200 c with 4 voices: 8 % average, 10.5 % worst block.
- A mono sample uses a mono stretcher (user 2026-11-29). On the Mac this saves about 16 % of a STRETCH voice's work (12.6 against 15.0 microseconds per block), not half. Not measured on the MPC. Each voice keeps a mono and a stereo stretcher (about 0.3 and 0.45 MB).
- Not known: does the MPC's own Q-Link pop-up show "Pitch" or "Speed" in STRETCH? The plugin reports "Pitch", but the MPC reads names again only on a display update. The VOICE page shows the right name (two labels).
- Heap allocations in the audio thread in STRETCH: none in 24,000 test blocks with random Pitch, Time, pad restarts and mode changes (macOS, a malloc counter with a control). One early test run counted 1 allocation while the test itself also wrote parameters in the counted time; the test now counts process() only.
- In silent parts of a sample, STRETCH output has noise at about -168 dB (rounding in Bungee's FFT). You cannot hear it.
- VOICE page: the segment captions are in the button pictures now (2026-11-29). Earlier tries: Text labels did not draw on the MPC One G2; Name labels on top of the buttons drew but took the touches (measured 2026-11-29).
- Not known on the MPC: does a touch on the name of the Speed / Pitch field (two labels on top) still select the field?
- The MPC's own bar (Slider ColourBar) does not draw on the MPC One G2 (user, 2026-11-29), as Plotter and Meter. The playheads are small squares (pictures) in their own strip.
- Not measured on the MPC yet: the UI-thread cost of the new pages and lines. Before: PLAY 40 %, ENV page 77 %, VOICE 2.5 % of one core.

## Effects (not tested on the MPC)

- CPU of the effects was measured with driftLoop's code in a test program beside the MPC app (README, CPU), not inside the app.
- Measured on the MPC One G2 (user, 2026-11-29): the generator's segment captions (Text labels) were empty. The segment switches now have their words in the pictures (not seen on the MPC yet). The words of AM Shape (SINE, SQUARE, RANDOM) are small (14 px) to fit the 80 px buttons.
- The ping-pong echoes are hard left and right at Dly Width 100 %; the first echo is the loudest, so its side sounds stronger.
- Delay Off with a long Dly Time: the feedback is limited to 90 %, so the echoes die, but slowly: to -90 dB takes about 100 echoes (12 s at 120 ms, about 3 minutes at 2 s). Until then the delay keeps computing (about 0.4 % of a block per voice).
- During the 20 ms crossfade of a VARI / STRETCH change, the voice's pan gains of the two engines are mixed before the effects (one effect chain per voice). The output differs from before by up to -70 dB there.
- AM Track in STRETCH follows Pitch, not Time.
- At high Resonance the filter can be louder than full scale. Measured offline (noise input with peaks at 0.9, Resonance 90-100 %,
  cutoff 50 Hz - 18 kHz): LP up to +5.9 dBFS, BP up to -0.4 dBFS, HP up to +8.1 dBFS; with Filt Drive 100 % up to +4.7 dBFS.
  Level and Master come after the filter. driftLoop has no output limiter.
- Not known on the MPC: the On / Off buttons and the V1-V4 buttons on the FX pages (pictures with text, as on VOICE).

## Resonator (not tested on the MPC)

- The resonator is quieter than the dry sound at its default settings (drone sample, dry peak about 0.44: Modal 0.10, Sympathetic 0.35, String 0.15 with Reso Mix 100 %). These are the levels of Rings (with its limiter). Raise Level or lower Reso Mix.
- The resonance stops with the voice: when the voice's release is done, its effects fade out over 10 ms, the resonator too (also at endless Damping).
- Position default 99.9 % (Rings' value for Modal, the default model). Rings uses 80 % for its string models; driftLoop keeps one value for all models.
- A model change fades out 10 ms, starts the model again from rest (as Rings does), and fades in.
- The resonator makes the voice stereo, so the effects after it run on two channels also for a mono sample.

## Behaviour to know

- Stop (all notes off) does nothing while Stop Kills is Off (the default).
- Each instance loads its own copy of a file (copies are shared only between the voices of one instance).
- Loading a long file takes a moment; touches on the page wait until it is loaded.
- Not tested on the MPC: browsing the SD card and USB drives (/media/...).
- Rand Pos does not move the loop while you edit Start or Length with Rand Pos above 0: the edit takes effect at the next wrap.
