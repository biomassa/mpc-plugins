# Known issues

## Not tested on the MPC

- **Status (0.1.0, 2026-11-29):** tested in the unit tests and the host simulator only.
- The waveform uses 240 film-strip columns driven by parameters, as Loopop's Grain Synth does on the MPC One G2. Not yet seen in driftLoop on the MPC.
- Not known: does the MPC record automation of a voice parameter (V2 Speed ...) when you turn its mirror (Speed) on a Q-Link? The plugin writes the voice parameter and tells the host.
- The mirror parameters (Start, Speed ... without a voice number) cannot be automated (user 2026-11-29). Not known: do the MPC's Q-Links still drive a parameter that cannot be automated? Test this first on the MPC.
- The waveform sends at most 60 column reports to the MPC for each 30 ms pass (a full redraw takes about 120 ms). This is a precaution after percSeq 1.0.0 (crackles with 51-252 reports per action; that cause is not proven).
- Not known: does the drag on the speed text (a transparent knob with a horizontal drag) work on the MPC?
- Not known: how the Q-Link sidebar of the MPC covers the right part of the waveform and the field.
- CPU measured on the MPC One G2 (2026-11-29, MPC audio threads over 10 s, 4 voices playing): about 20 % of one core with driftLoop, 13.9 % with driftLoop removed, so driftLoop takes about 6 % of one core (the G2 has 8 cores). Measured with the voices still computing while off (19.0 % when stopped); since then a voice that is off only moves its position (not measured on the MPC yet).

- Measured on the MPC One G2 (2026-11-29): the pads send polyphonic aftertouch (pressure per pad) while held. driftLoop does not use it yet (see PLAN.md).
- The diagnostic MIDI log (/tmp/driftloop.log) is still in the build. Remove it when the pads work.

- The envelope line is drawn from 150 columns of 8 px, so slopes show small steps (the MPC's own envelope draws a smooth line). Finer columns need more parameters (now about 1,090).
- Not known on the MPC: the double tap timing (350 ms) on envelope points.
- Host simulator: "instrument produced silence" (WARN) is expected: new voices are at the bottom of the field (silent).

- Not known on the MPC: whether touching an ENV page slot (bound with WithName[...]) banks the Q-Links to it.
- Parameters: about 1,870 (percSeq about 1,150, Loopop's Grain Synth about 3,900).

- Pad colours: a plugin cannot set the pad lights. Set them in the MPC's Pad Color mode (user guide p. 337).
- Not known on the MPC: the double tap timing (350 ms) on the gesture pads.

## Behaviour to know

- Stop (all notes off) does nothing while Stop Kills is Off (the default).
- Each instance loads its own copy of a file (copies are shared only between the voices of one instance).
- Loading a long file takes a moment; touches on the page wait until it is loaded.
- Not tested on the MPC: browsing the SD card and USB drives (/media/...).
- Rand Pos does not move the loop while you edit Start or Length with Rand Pos above 0: the edit takes effect at the next wrap.
