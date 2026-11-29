# Mutable Instruments Rings resonator (MIT)

driftLoop's resonator effect uses these files from Emilie Gillet's Mutable Instruments code:

- `rings/` from github.com/pichenettes/eurorack (commit f4cfa76): `dsp/resonator.*` (modal), `dsp/string.*` (string), `dsp/limiter.h`, `dsp/dsp.h`,
  `resources.*` (lookup tables). Licence: MIT (`LICENSE-rings`, also in every file's header).
- `stmlib/` from github.com/pichenettes/stmlib (commit d18def8): `stmlib.h`, `dsp/dsp.h`, `dsp/filter.h`, `dsp/delay_line.h`,
  `dsp/parameter_interpolator.h`, `dsp/cosine_oscillator.h`, `dsp/units.*`, `utils/random.*`. Licence: MIT (`LICENSE-stmlib`).

Changes: `rings/dsp/dsp.h`: kSampleRate 48000 -> 44100 (the MPC runs at 44.1 kHz). Everything else is unchanged.
