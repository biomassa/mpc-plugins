# Mutable Instruments code: Rings resonator and Beads granular processor (MIT)

driftLoop's resonator and granular effects use these files from Emilie Gillet's Mutable Instruments code:

- `rings/` from github.com/pichenettes/eurorack (commit f4cfa76): `dsp/resonator.*` (modal), `dsp/string.*` (string), `dsp/limiter.h`, `dsp/dsp.h`,
  `resources.*` (lookup tables). Licence: MIT (`LICENSE-rings`, also in every file's header).
- `beads/` from the same repository and commit: `dsp/` (the granular processor, delay / beat-repeat mode, reverb, wow and flutter,
  limiters; not the synth mode) and `resources.*`. Licence: MIT (the same licence as Rings, `LICENSE-rings`, and every file's header).
- `stmlib/` from github.com/pichenettes/stmlib (commit d18def8): `stmlib.h`, `dsp/` (dsp, filter, delay_line, parameter_interpolator,
  cosine_oscillator, units, hysteresis_filter, hysteresis_quantizer, rsqrt, sample_rate_converter), `utils/` (dsp, gate_flags, random).
  Licence: MIT (`LICENSE-stmlib`). One copy for Rings and Beads; the files are the same as upstream.

Built with `-DTEST` (portable C instead of the Cortex-M assembly in stmlib).

Changes:
- `rings/dsp/dsp.h`: kSampleRate 48000 -> 44100 (the MPC runs at 44.1 kHz).
- `beads/dsp/granular_processor.h`: `Reset(bool clear = true)`, so the buffer can keep its bytes.
- `beads/dsp/processor.h`, `processor.cc`: added `Configure(media, mono, clear)` and `ProcessWet()` (the granular part of `Process()` only:
  no dry signal, no limiters, no reverb; driftLoop does those at 44.1 kHz). The original functions are unchanged.

Everything else is unchanged.
