#!/bin/sh
# Mutation check: each mutant breaks one behaviour in a temporary copy of the sources; the tests must FAIL on every
# mutant. Usage: sh tests/mutate.sh (from the project folder)
cd "$(dirname "$0")/.."
T="${TMPDIR:-/tmp}/driftmod_mut"
survived=0
# control: the unchanged sources must pass
c++ -std=c++17 -O1 -w -I../../framework -Isrc -o "${T}_ctl" tests/test_engine.cpp && "${T}_ctl" >/dev/null \
  && c++ -std=c++17 -O1 -w -I../../framework -Isrc -o "${T}_ctp" tests/test_plugin.cpp -lpthread && "${T}_ctp" >/dev/null \
  && echo "control:  unchanged sources pass" || { echo "CONTROL FAILED"; survived=1; }
rm -f "${T}_ctl" "${T}_ctp"
mutant() {   # file, from, to, label
    rm -rf "$T"; mkdir -p "$T/plugins/driftMod/src" "$T/plugins/driftMod/tests" "$T/plugins/common"
    cp src/* "$T/plugins/driftMod/src/"; cp tests/*.cpp "$T/plugins/driftMod/tests/"; cp ../common/*.h "$T/plugins/common/"
    case "$1" in common/*) f="$T/plugins/$1";; *) f="$T/plugins/driftMod/$1";; esac
    python3 - "$f" "$2" "$3" <<'PY' || { echo "NOT APPLIED: $4"; survived=1; return; }
import sys
p, a, b = sys.argv[1:4]
s = open(p).read()
if a not in s: sys.exit(1)
open(p, 'w').write(s.replace(a, b, 1))
PY
    M="$T/plugins/driftMod"
    if c++ -std=c++17 -O1 -w -I../../framework -I"$M/src" -o "$T/t" "$M/tests/test_engine.cpp" 2>/dev/null && "$T/t" >/dev/null \
       && c++ -std=c++17 -O1 -w -I../../framework -I"$M/src" -o "$T/p" "$M/tests/test_plugin.cpp" -lpthread 2>/dev/null && "$T/p" >/dev/null; then
        echo "SURVIVED: $4"; survived=1
    else
        echo "killed:   $4"
    fi
}
mutant src/dm_engine.h "else if (s.gate == kGateLatch) { open = !open; opens = open; }" "else if (s.gate == kGateLatch) { open = true; opens = true; }" "LATCH never closes"
mutant src/dm_engine.h "{ ph = s.x[sus]; st = kHold; }" "{ }" "SUSTAIN does not hold"
mutant src/dm_engine.h "if (s.mode == kLoop && st == kRun) st = kReleased;" "if (s.mode == kLoop && st == kRun) st = kEnded;" "LOOP release goes to last point"
mutant src/dm_engine.h "case kEnded: y = s.y[n - 1]; break;" "case kEnded: y = s.y[0]; break;" "ONE-SHOT end goes to first point"
mutant src/dm_engine.h "v += amt[k] * out[k / kSlots];" "v += 0.5f * amt[k] * out[k / kSlots];" "AMOUNT 100 % = half range"
mutant src/dm_engine.h "if (opens) velF = s.vel ? (float)velocity / 127.0f : 1.0f;" "if (opens) velF = 1.0f;" "LFO VEL ignored"
mutant src/dm_engine.h "const bool start = t.playing && !wasPlaying;" "const bool start = false;" "RESET on play start missing"
mutant src/dm_engine.h "void allNotesOff(const LfoSet& s) { if (s.gate == kGatePad) open = false; }" "void allNotesOff(const LfoSet& s) { open = false; (void)s; }" "Stop closes LATCH"
mutant src/dm_engine.h "else if (lfo[i].noteOn(velocity, ls[i]) && ls[i].restart) lfo[i].core.resetPhase();" "else lfo[i].noteOn(velocity, ls[i]);" "RESTART does not reset the phase"
mutant src/dm_engine.h "const float t = target > level ? s.onset : s.release;" "const float t = s.onset;" "RELEASE time ignored"
mutant common/mod_shapes.h "if (0.5f + 0.5f * rnd() < p) bit ^= 1;" "if (0.5f + 0.5f * rnd() < 0.5f) bit ^= 1;" "Turing CHANGE ignored"
mutant common/mod_shapes.h "const double s = 10.0, r = 20.0 + 15.0 * p, b = 8.0 / 3.0;" "const double s = 10.0, r = 28.0, b = 8.0 / 3.0;" "Lorenz CHAOS ignored"
mutant common/mod_shapes.h "case kSquare: return x < (0.05f + 0.9f * p) ? 1.0f : -1.0f;" "case kSquare: return x < 0.5f ? 1.0f : -1.0f;" "PW ignored"
mutant src/dm_engine.h "const float g = level * level * (3.0f - 2.0f * level);" "const float g = level;" "ONSET linear, not S-curve"
mutant common/mod_shapes.h "case kRoessler: return scaled((float)rx, kRosLo, kRosHi, p);" "case kRoessler: return clamp1((float)(rx / 12.0));" "Roessler not rescaled"
mutant src/dm_control.inc "for (int j = 0; j < kSlotsAll; ++j) if (j != slotIndex() && slots_[j].t.same(t)) { centre = slots_[j].centre; shared = true; break; }" "" "shared target does not share the centre"
mutant src/dm_control.inc "if (!used) pbSend(r.first, r.second);" "" "no centre restore when a target loses its slots"
mutant src/dm_control.inc "if (nowMs() - armedAt_ < 300.0) { learnIgnore_.push_back(key); return; }" "" "LEARN takes the noise of the first 0.3 s"
mutant src/dm_control.inc "if (vals[j] == lastVal_[j]) continue;" "" "sends without a change"
mutant src/dm_control.inc "if (t.on()) for (Slot& s : slots_) if (s.t.same(t)) s.centre = c;" "slots_[slotIndex()].centre = c; (void)t;" "CENTRE edits one slot only"
mutant src/dm_control.inc "if (++learnStep_ >= 2 * kN) { learnStep_ = 0; echo(up(uLearn), 0); }" "++learnStep_;" "note LEARN never stops"
mutant src/dm_control.inc "for (int j = 0; j < kSlotsAll; ++j) if (t[j].on() && covers(t[j], r.first)) used = true;" "for (int j = 0; j < kSlotsAll; ++j) if (t[j].on() && t[j].same(r.first)) used = true;" "restore overwrites a layer covered by All Layers"
mutant src/dm_control.inc "            buildLayers();   // the keygroup layer families" "            // buildLayers();   // the keygroup layer families" "layers only after POPULATE"
mutant src/dm_control.inc "            echoNorm(a2, 0.5f);" "            echoNorm(a2, getNormalised(real1 + 1));" "row-4 knob not parked (stuck at +100 %)"
mutant src/dm_engine.h "void reseed() { for (int i = 0; i < kN; ++i) lfo[i].core.setSeed(nextSeed()); }" "void reseed() { for (int i = 0; i < kN; ++i) lfo[i].core.setSeed(1); }" "all LFOs share one fixed seed"
mutant src/dm_engine.h "if (s.reset && (start || wrap)) lfo[i].core.resetPhase();" "if (s.reset && (start || wrap)) lfo[i].core.setSeed(nextSeed());" "RESET throws the chaos to a new start"
rm -rf "$T"
[ $survived -eq 0 ] && echo "MUTATION CHECK PASS" || echo "MUTATION CHECK: see above"
