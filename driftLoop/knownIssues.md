# Known issues

## Scales

- The list is read when the plugin loads. After you add files to `/storage/Scales`, load the plugin again.
- Files after entry 64 are not in the list.
- Only `/storage/Scales` is read. Scale files on a USB drive or an SD card are not read.
- Not measured on the MPC: one Q-Link detent selects exactly one entry. Without fixed steps, one detent moves 1/128
  of the range (measured with gestureSeq Steps). These knobs have 64 fixed steps in the skin. In gestureSeq, a knob
  with 32 fixed steps moved one value for each detent (seen on the MPC, not logged).

## Not tested on the MPC

- **Status (0.8.1):** tested on the MPC One G2 by the author, in the unit tests and in the host simulator. The items below were open when they were written; some may be answered by now.
- The waveform uses 240 film-strip columns driven by parameters, as Loopop's Grain Synth does on the MPC One G2. Seen and measured in driftLoop on the MPC One G2: after a voice change, the waveform is complete in 0.7 s or less.
- Not known: does the MPC record automation of a voice parameter (V2 Speed ...) when you turn its mirror (Speed) on a Q-Link? The plugin writes the voice parameter and tells the host.
- The mirror parameters (Start, Speed ... without a voice number) cannot be automated. Not known: do the MPC's Q-Links still drive a parameter that cannot be automated? Test this first on the MPC.
- driftLoop sends at most 12 display changes to the MPC for each 10 ms pass (about 1200 per second, for all of driftLoop). While a waveform column waits, the waveform goes first: the other values get at most 2 of the 12. This is a precaution after percSeq 1.0.0 (crackles with 51-252 reports per action; that cause is not proven) and after a measurement with gestureSeq on the MPC One G2 (each report costs the MPC's audio thread about 70 microseconds).
- Not known: does the drag on the speed text (a transparent knob with a horizontal drag) work on the MPC?
- Not known: how the Q-Link sidebar of the MPC covers the right part of the waveform and the field.
- CPU measured on the MPC One G2 (2026-11-29, MPC audio threads over 10 s, 4 voices playing): about 20 % of one core with driftLoop, 13.9 % with driftLoop removed, so driftLoop takes about 6 % of one core (the G2 has 8 cores). Measured with the voices still computing while off (19.0 % when stopped); since then a voice that is off only moves its position (not measured on the MPC yet).

- Measured on the MPC One G2 (2026-11-29): the pads send polyphonic aftertouch (pressure per pad) while held. driftLoop does not use it yet.

- The envelope line is drawn from 150 columns of 8 px, so slopes show small steps (the MPC's own envelope draws a smooth line). Finer columns need more parameters.
- Not known on the MPC: the double tap timing (350 ms) on envelope points.
- Host simulator: "instrument produced silence" (WARN) is expected: new voices are at the bottom of the field (silent).

- Not known on the MPC: whether touching an ENV page slot (bound with WithName[...]) banks the Q-Links to it.
- Parameters: 3,234 (percSeq 1,973, Loopop's Grain Synth about 3,900).
- Measured on the MPC One G2: controls bound to parameter numbers 4385 and higher did nothing; numbers up to 3916
  worked. The numbers between are not measured. driftLoop stays below 3916.

- Pad colours: the SDK cannot set the pad lights. driftLoop writes the MPC's own pad colour message to the panel (see "Behaviour to know").
- Not known on the MPC: the double tap timing (350 ms) on the gesture pads.

## MSEG

- A project that was saved with 0.6.1 or older does not load its settings correctly (the parameter order changed in
  0.7.0).
- Not measured on the MPC: the CPU of the MSEGs. A source that is Off costs nothing.

## Stretch (not tested on the MPC)

- CPU of STRETCH was measured on the MPC One G2 with driftLoop's code in a test program beside the MPC app (see README, CPU), not inside the MPC app. Measure it in the app after the install.
- A STRETCH start prepares 93 ms of the loop and starts Bungee: about 0.33 ms (14 % of a block) on the MPC. Only one voice starts per block, so the 4th of 4 pads hit together starts 8.7 ms late.
- Pitch up makes more Bungee grains (256 output frames per grain at +1200 c, 1024 at -1200 c). Measured at +1200 c with 4 voices: 8 % average, 10.5 % worst block.
- A mono sample uses a mono stretcher. On the Mac this saves about 16 % of a STRETCH voice's work (12.6 against 15.0 microseconds per block), not half. Not measured on the MPC. Each voice keeps a mono and a stereo stretcher (about 0.3 and 0.45 MB).
- Not known: does the MPC's own Q-Link pop-up show "Pitch" or "Speed" in STRETCH? The plugin reports "Pitch", but the MPC reads names again only on a display update. The VOICE page shows the right name (two labels).
- Heap allocations in the audio thread in STRETCH: none in 24,000 test blocks with random Pitch, Time, pad restarts and mode changes (macOS, a malloc counter with a control). One early test run counted 1 allocation while the test itself also wrote parameters in the counted time; the test now counts process() only.
- In silent parts of a sample, STRETCH output has noise at about -168 dB (rounding in Bungee's FFT). You cannot hear it.
- VOICE page: the segment captions are in the button pictures now (2026-11-29). Earlier tries: Text labels did not draw on the MPC One G2; Name labels on top of the buttons drew but took the touches (measured 2026-11-29).
- Not known on the MPC: does a touch on the name of the Speed / Pitch field (two labels on top) still select the field?
- The MPC's own bar (Slider ColourBar) does not draw on the MPC One G2, as Plotter and Meter. The playheads are small squares (pictures) in their own strip.
- Not measured on the MPC yet: the UI-thread cost of the new pages and lines. Before: PLAY 40 %, ENV page 77 %, VOICE 2.5 % of one core.

## Effects (not tested on the MPC)

- CPU of the effects was measured with driftLoop's code in a test program beside the MPC app (README, CPU), not inside the app.
- Measured on the MPC One G2: the generator's segment captions (Text labels) were empty. The segment switches now have their words in the pictures (not seen on the MPC yet). The words of AM Shape (SINE, SQUARE, RANDOM) are small (14 px) to fit the 80 px buttons.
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

## Beads (not tested on the MPC)

- CPU was measured with driftLoop's Beads code in a test program beside the MPC app (README, CPU), not inside the app.
- Grain Time reads back in the buffer: at 50 % half the buffer, 2 s (Digital), 4 s (Vintage), 5.5 s (Clean tape), 8 s (Dirty tape), twice that with Beads Out Mono. Directly after BEADS On, the grains are silent until the buffer holds that much sound. The default 0 % gives grains at once.
- When BEADS starts after an Off or a Media / Beads Out change, it first clears its buffer (768 KB in 12 pieces of 64 KB, one per audio block: about 35 ms at 128 frames per block). Meanwhile the dry sound plays at Beads' dry level.
- A Media or Beads Out change: no grains for 10 ms plus 12 audio blocks (fade, buffer clear, start).
- After the voice stops, Beads runs until all was quiet for the whole buffer (4-33 s, by Media and Beads Out). While it runs, it uses CPU.
- Beads' monophonic grain mode and its synth mode are not in driftLoop.

## MOD (not tested on the MPC)

- The modulation is computed once per audio block (2.9 ms at 128 frames). Fast LFOs (above about 20 Hz) on Level, Pan, Speed or Cutoff move in steps and can sound grainy.
- Modulation of a source's Rate, Shape Prm, Time or of a slot's Amount uses the value of the previous block.
- The larger labels (34 px names) were not checked on the MPC: long names may be cut.
- CPU of MOD was not measured on the MPC.
- A voice change redraws the MOD ENV, LFO and MSEG pictures in the new colour while their page is shown, or when their page opens. driftLoop knows the page shown from a hidden label on each page: the MPC asks for its text while the page is shown (measured on the MPC One G2, also on a second visit to a page). The columns go to the MPC in portions (at most 12 display changes each 10 ms, for all of driftLoop).
- Every modulated value on screen is one display update 30 times per second (the MPC's UI thread spends about 1.65 ms per update, measured): many modulated destinations on the focused voice make the MPC's UI busier.
- LFO picture: above about 15 Hz (more than 31 cycles in 2 s) the 62 columns cannot show every cycle; the shape looks irregular. Step Rnd / Smooth Rnd draw about 31 columns per second.
- The waveform drag picks the start / end line at its knob position, not at its modulated position.
- Not tested on the MPC: the 12 new LFO shapes, the SHAPE panel and the name line of the PW fader.
- CPU of the new shapes was not measured on the MPC. Lorenz and Roessler do the most work (up to 64 calculation steps
  for each block and LFO at high rates).
- The PW fader fills from its centre for every shape (as for PW before), also for controls that go from 0 % to 100 %.
- The editor that opens on a double tap on the PW fader has the fixed title SHAPE PRM (the MPC cannot change it with
  the shape).
- LFO picture: the noise and chaotic shapes draw about 31 columns per second (as Step Rnd and Smooth Rnd).
- MPC automation of an LFO's SHAPE recorded before 0.5.0 selects other shapes now (the list has 19 shapes). Record it again.
- Lorenz with RESET On: after a play start, the curve can stay near the curve of the play start before. RESET does not repeat the Lorenz shape, but in about 1 of 10 runs of a unit test (on a computer, Rate 2 Hz, AMOUNT 100 % on Level) the two curves did not differ by more than 10 % of the Level range in the first 0.87 s after Play. The cause is not known. Not measured on the MPC. No workaround is known.

## Behaviour to know

- Not known: what the MPC does with automation recorded before 0.6.0 on a parameter that can no longer be automated
  (for example V1 L1 Dest 1). Not tested on the MPC.
- Stop (all notes off) does nothing while Stop Kills is Off (the default).
- When you remove driftLoop from its track, driftLoop first saves the takes that still wait to be saved, and finishes a file load that runs. The MPC can wait until this is done. The time was not measured.
- A drag on the waveform (PLAY or REC page) makes the MPC draw the 240 waveform columns again for each move. This makes the MPC's screen busier. Estimated (not measured on these pages): about 31 ms of the MPC's screen thread for each move.
- Each instance loads its own copy of a file (copies are shared only between the voices of one instance).
- Loading a long file takes a moment; touches on the page wait until it is loaded.
- Not tested on the MPC: browsing the SD card and USB drives (/media/...).
- Rand Pos does not move the loop while you edit Start or Length with Rand Pos above 0: the edit takes effect at the next wrap.
- Live recording, not yet tested on the MPC:
  - INPUT: that a driftLoop In track with the input In 1/2 gives In 1 on the left channel and In 2 on the right channel. Not measured.
  - Whether driftLoop can make the folder `/storage/driftLoop Recordings` and write the takes there, and whether the MPC's clock gives the right date and time in the file names.
  - The delay before the first REC of a voice starts (driftLoop reserves and clears 21 MB, and copies the voice's file). Not measured.
  - STRETCH: the crossing fade uses the write head at the start of the block (the STRETCH signal is made in advance). A crossing can click. Not measured.
  - CPU of recording and ROLLING. Not measured.
  - A project load while REC is on: the unit tests check that the load ends REC on all voices. Not tested on the MPC.
- PLAY page in ROLLING: the start and end lines are hidden and there is no region bar (no space under the PLAY waveform). The REC page shows the region.
- Speed has a longer range now (the stop zone). Projects keep their Speed values (in cents), and saved gestures are converted. MPC automation of a voice's Speed and MOD depth on Speed use the knob position: old automation plays slightly different speeds, and MOD on Speed is about 11 % deeper than before.
- MONITOR latency: the input is 256 frames (5.8 ms) behind, plus the MPC's own latency. Not measured on the MPC.
- Pad colours are not part of the SDK: driftLoop writes the MPC's own pad colour message to the panel (measured on the MPC One G2, OS 3.10.1). A firmware update can change or break this. Tested on the MPC One G2 only.
- Pad colours: after driftLoop's window closes, the pads keep their last colours until the MPC repaints them. It takes up to about 1.2 s until another driftLoop's window takes over the pads.
- Inserting driftLoop on a new track while another driftLoop is already loaded takes 10-15 s, and the audio of all tracks can stop for a few seconds. Measured on the MPC One G2: driftLoop's own start-up takes about 30 ms; the MPC app's main thread then works at 100 % for about 15 s, and the MPC did not call the plugins' audio for up to 3.8 s. The first driftLoop after an app start loads in about 0.5 s; percSeq (about 1,150 parameters at that time) loads in about 1 s also when other percSeqs are loaded. Probable cause (not proven): the MPC's work for a new instance grows with the number of parameters of the instances of the same plugin (driftLoop had about 3,750 parameters at the time of the measurement; it has 3,234 now). Insert all driftLoops before you perform.

## Audio export

- Not tested on the MPC: audio export at 48, 88.2 or 96 kHz. The MPC plays at 44.1 kHz, but for an export it prepares the plugins again at the export rate (MPC SDK, host behaviour). The BEADS section uses fixed values for 44.1 kHz (reverb, limiters, resamplers, timing), so its sound can be wrong in such an export. Export at 44.1 kHz until this is tested.
