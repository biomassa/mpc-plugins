// dm_matrix.h - driftMod's MATRIX: the shared row maths (common/mod_matrix.h) and driftMod's sources.
#ifndef DRIFTMOD_MATRIX_H
#define DRIFTMOD_MATRIX_H
#include "../../common/mod_matrix.h"
namespace dmx {
using namespace mmx;
// SOURCE / VIA SOURCE: 0 None, 1..16 modulator m = index - 1 in pad order (MSEG 1-8, ENV 1-4, LFO 1-4)
constexpr int kSources = 17;
} // namespace dmx
#endif
