# scalaCV

scalaCV is an instrument plugin for Akai MPC standalone hardware (MPC OS 3.11.0.12). It changes MIDI notes and pitch bend into pitch, gate and velocity voltages on the CV outputs of the MPC. Use it with scalaSeq, percSeq or Scala Retuner: the pitch voltage follows their Scala tunings.

scalaCV needs paramBridge. It sets the "CV Out 1" to "CV Out 8" parameters of a CV track through paramBridge.

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## How it works

- The plugin makes no sound.
- It receives notes and pitch bend on its track, for example from the port "scalaSeq MIDI Out".
- For each voice it calculates three values: Pitch, Gate and Velocity.
- You assign these values to the 8 CV outputs (CV 1 to CV 8).
- scalaCV writes the values into the parameters "CV Out 1" to "CV Out 8" of a CV track. The CV track sends them to the jacks.

Why not a Melodic CV track: a Melodic CV track ignores pitch bend. The seqs and Scala Retuner make their Scala pitches with pitch bend. scalaCV adds the bend to the pitch voltage.

### Pitch

- 1 V per octave. The Base Note gives 0 V.
- Pitch = (note - Base Note + bend in semitones) / 12 V.
- Bend in semitones = bend value / 8192 × Bend Range, up and down.
- The range of the jack is 0 V to 5 V. A pitch below 0 V gives 0 V, a pitch above 5 V gives 5 V.

### Gate

- A note-on sets the gate high. When all notes of the voice are off, the gate goes low.
- A new note while another note of the voice is held: the gate goes low for one audio block (about 2.9 ms), then high again (retrigger).
- When you release the newest note and an older note is still held, the voice goes back to the older note. The gate stays high.
- A note shorter than one audio block still gives a gate of one block.
- When you remove scalaCV or close the project, the gates that scalaCV drives go to 0 V.

### Velocity

- Velocity 1-127 gives 0 V to 5 V. It follows the Gate -> Vel curve; with Gate -> Vel OFF it is linear.

### Voices

- MONO: one voice. Notes from all MIDI channels go to voice 1. The last note wins.
- CHAN: 4 voices. MIDI channel 1 plays voice 1, channel 2 voice 2, channel 3 voice 3, channel 4 voice 4. scalaCV ignores channels 5-16. Each voice works as MONO within its channel.
- In MONO, outputs that you assign to voice 2, 3 or 4 do not change. They keep their last value.

## Requirements

- An Akai MPC with CV outputs and MPC OS 3.11.0.12. Tested on the MPC One G2.
- Preferences → Enhancements (Beta) → Enable Enhancements and External Plugin Support set to on.
- paramBridge 0.3.6 or later (see the [repository README](../README.md#parambridge)). paramBridge 0.8.0 works only on MPC OS 3.11.0.12; paramBridge 0.5.0 and older work only on 3.10.1.12. Without paramBridge, Status shows NO PARAMBRIDGE and the outputs do not change. scalaCV tries to load paramBridge again at each track check.
- A CV track in the project.

## Setup on the MPC

1. Add a CV track. Set its MIDI input to a port that sends no notes. Notes on the CV track itself can change the same CV outputs (not measured).
2. Add a plugin track with scalaCV.
3. In the Track Settings of the scalaCV track, set Input Port to the port of the source, for example "scalaSeq MIDI Out". Set Input Channel to Any and MIDI Monitor to In.
4. Set CV Track to the CV track, or leave AUTO (the first CV track of the project).
5. Check that Found shows the CV track and that Status shows OK.
6. Assign the outputs: CV 1 to CV 8. The default is CV 1 = V1 PITCH and CV 5 = V1 GATE.
7. Set Base Note to the note that gives 0 V.

### Settings of the source

scalaCV reads the pitch bend as value / 8192 × Bend Range, up and down. Set the source to the same range:

- scalaSeq and Scala Retuner: Curve Sym, Bend Up and Bend Down equal to the Bend Range of scalaCV (default ±24).
- The OPx-4 curve of the source does not give the correct pitch on the CV output.

## Parameters

| Parameter | Values | Default | What it does |
|---|---|---|---|
| CV 1 to CV 8 | OFF, V1 PITCH, V1 GATE, V1 VEL ... V4 VEL | CV 1 = V1 PITCH, CV 5 = V1 GATE, others OFF | The value that goes to the CV output. OFF: scalaCV does not write to this output. |
| Voices | MONO, CHAN | MONO | One voice from all channels, or one voice for each of the MIDI channels 1-4. |
| Base Note | 0-127 (C-2 to G8) | 36 (C1) | The note that gives 0 V. |
| Bend Range | ±1 to ±48 semitones | ±24 | The pitch bend range of the source. |
| Gate -> Vel | OFF, LIN, LOG, EXP | OFF | OFF: the gate is 5 V. LIN, LOG, EXP: the gate level follows the velocity with this curve. The curve also sets the Velocity outputs. |
| CV Track | AUTO, 1-32 | AUTO | The CV track that scalaCV writes to. AUTO: the first CV track of the project. |
| Found | (shows) | | The CV track that scalaCV found, or NONE. |
| Status | (shows) | | OK, NO PARAMBRIDGE or NO CV TRACK. |

The note names are the MPC note names: 0 = C-2, 60 = C3, 127 = G8.

Curves (v = velocity / 127):

- LIN: v.
- EXP: 10^((v - 1) × 2), a range of 40 dB.
- LOG: 1 + log10(v) / 2, the mirror of EXP. Below 0 it gives 0.

## Page and Q-Links

One page, CV. The Q-Link groups are rows:

- Row 1: CV 1 to CV 4.
- Row 2: CV 5 to CV 8.
- Row 3: Voices, Base Note, Bend Range, Gate -> Vel.
- Row 4: CV Track, Found, Status.

Touch a CV field or the CV Track field to open its list, then touch a value.

## Timing

- The CV outputs of the MPC change once for each audio block (2.9 ms at 128 frames, measured).
- scalaCV sends a value only when it changes by 1 mV or more. The gate is sent at each change. At 1 V per octave, 1 mV is about 1.2 cents, so the pitch at the jack is within about 1.2 cents of the tuning.
- scalaCV checks the CV track once per second, on a thread of its own. Found and Status show the result. AUTO looks at tracks 1-128.

## Parameters and automation

These parameters can be automated (13): CV 1-8, Voices, Base Note, Bend Range, Gate -> Vel, CV Track.
All other parameters are saved with the project, but are not in the MPC's automation list.

## Build and test

From the SDK root:

```
python3 tools/build.py plugins/scalaCV
python3 plugins/scalaCV/skin/make_skin.py
python3 tools/build.py plugins/scalaCV
sh plugins/scalaCV/tests/run.sh
.sdk-tools/host_sim plugins/scalaCV/build/native/scalacv.dylib test --wav plugins/scalaCV/build/test.wav
```

- The first build makes `build/params.json`. `skin/make_skin.py` makes the skin from it. The second build copies the skin.
- `tests/run.sh` builds and runs the unit tests (voltages, voices, gates, the calls to a test paramBridge).
- On Linux the native file is `scalacv.so`.

## Project layout

- `plugin.json`: name, manufacturer, uid (`BxCv`).
- `src/ScalaCV.cpp`: the plugin (parameters, MIDI, the thread that writes to paramBridge).
- `src/cv_logic.h`: voices, gates and voltages, without threads (unit tested).
- `src/cv_wake.h`: wakes the writer thread from the audio thread.
- `ui.json` and `skin/make_skin.py`: the page.
- `tests/`: the unit tests.

## License

MIT. See LICENSE in the repository root.
