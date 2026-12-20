// cv_logic.h: scalaCV's note handling and voltage maths, without threads or the MPC (unit tested).
//
// MIT licence, see LICENSE in the repository root.
//
// Notes come in as MIDI note + pitch bend (scalaSeq, percSeq, Scala Retuner send Scala pitches that way).
// Voices:
//   Mono: one voice; notes from every channel; the last note wins; a new note while another is held restarts the
//         gate (retrigger); on release the voice falls back to the newest note still held (no retrigger).
//   Chan: MIDI channel n plays voice n (channels 1-4; 5-16 are ignored); each voice as Mono within its channel.
// Each voice gives three values: Pitch (1 V/oct above the Base Note, bend added), Gate and Velocity.
// The CV outputs take 0..5 V, sent as 0..1.
#pragma once

#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>

namespace scv {

constexpr int kVoices = 4;
constexpr int kOutputs = 8;
constexpr int kStack = 16;           // held notes remembered per voice
constexpr int kChoices = 1 + 3 * kVoices;   // OFF, V1 PITCH, V1 GATE, V1 VEL, V2 PITCH ...
constexpr float kVolts = 5.0f;       // the jack's full scale (measured on the MPC One G2: 0..1 = 0..5 V)
constexpr float kMinStep = 0.001f / kVolts;   // 1 mV at the jack

enum Kind { kPitch = 0, kGate = 1, kVel = 2 };
enum Curve { kOff = 0, kLin, kLog, kExp };

// The output choice c (0 = OFF, 1..12) -> voice 0..3 and kind; false for OFF.
inline bool choiceVoice(int c, int& voice, int& kind)
{
    if (c < 1 || c >= kChoices) return false;
    voice = (c - 1) / 3;
    kind = (c - 1) % 3;
    return true;
}

inline std::string choiceName(int c)
{
    static const char* kinds[3] = {"PITCH", "GATE", "VEL"};
    int v, k;
    if (!choiceVoice(c, v, k)) return "OFF";
    char b[16];
    std::snprintf(b, sizeof b, "V%d %s", v + 1, kinds[k]);
    return b;
}

// Velocity 1..127 -> 0..1. Lin: v. Exp: 40 dB range, 10^((v-1)*2). Log: its mirror, 1 + log10(v)/2 (0 at the bottom).
inline float curve(int c, int vel)
{
    const float v = (vel < 0 ? 0 : vel > 127 ? 127 : vel) / 127.0f;
    switch (c) {
    case kExp: return std::pow(10.0f, (v - 1.0f) * 2.0f);
    case kLog: { if (v <= 0.0f) return 0.0f; const float y = 1.0f + std::log10(v) / 2.0f; return y < 0.0f ? 0.0f : y; }
    default: return v;   // Lin (and Off, for the Velocity outputs)
    }
}

// Pitch in volts above the Base Note -> the CV Out value 0..1 (clipped to 0..5 V).
inline float pitchValue(int note, int bend, int base, int bendRange)
{
    const float semis = (float)(note - base) + (float)bend / 8192.0f * (float)bendRange;
    const float n = semis / 12.0f / kVolts;
    if (!(n > 0.0f)) return 0.0f;
    return n > 1.0f ? 1.0f : n;
}

// MPC note names: 0 = C-2, 60 = C3, 127 = G8 (MPC user guide: "0-127 or C-2 to G8").
inline std::string noteName(int n)
{
    static const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (n < 0) n = 0;
    if (n > 127) n = 127;
    char b[8];
    std::snprintf(b, sizeof b, "%s%d", names[n % 12], n / 12 - 2);
    return b;
}

// One consistent reading of a VoiceOut (review CV-9).
struct VoiceSnap { int note = -1, chan = 0, vel = 0; bool gate = false; unsigned seq = 0, cut = 0; };

// What the audio thread publishes per voice; the sender thread reads it.
// Review CV-9: the fields change together under a sequence count (odd while written); snap() reads them as one.
struct VoiceOut {
    std::atomic<int> note{-1};       // -1 = never played
    std::atomic<int> chan{0};        // the channel of the note (its pitch bend)
    std::atomic<int> vel{0};
    std::atomic<bool> gate{false};
    std::atomic<unsigned> seq{0};    // +1 on every note-on (the sender restarts the gate)
    std::atomic<unsigned> cut{0};    // +1 on all notes off / a mode change (the sender drops a pending pulse)
    std::atomic<unsigned> ver{0};

    void begin() { ver.store(ver.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); std::atomic_thread_fence(std::memory_order_release); }
    void end() { ver.store(ver.load(std::memory_order_relaxed) + 1, std::memory_order_release); }
    VoiceSnap snap() const
    {
        VoiceSnap s;
        for (;;) {   // the audio thread writes a voice in well under a microsecond
            const unsigned v0 = ver.load(std::memory_order_acquire);
            s.note = note.load(std::memory_order_relaxed); s.chan = chan.load(std::memory_order_relaxed);
            s.vel = vel.load(std::memory_order_relaxed); s.gate = gate.load(std::memory_order_relaxed);
            s.seq = seq.load(std::memory_order_relaxed); s.cut = cut.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (!(v0 & 1u) && ver.load(std::memory_order_relaxed) == v0) break;
        }
        return s;
    }
};

// Audio thread only: held notes per voice, the mode, pitch bend per channel.
class Voices {
public:
    VoiceOut out[kVoices];
    std::atomic<int> bend[16];

    Voices() { for (auto& b : bend) b.store(0); }

    void setMono(bool mono)
    {
        if (mono == mono_) return;
        mono_ = mono;
        allOff();
    }
    bool mono() const { return mono_; }

    void allOff()
    {
        for (int v = 0; v < kVoices; ++v) { n_[v] = 0; out[v].begin(); out[v].gate.store(false); out[v].cut.fetch_add(1); out[v].end(); }
    }

    void noteOn(int ch, int note, int vel)
    {
        const int v = voiceOf(ch);
        if (v < 0) return;
        remove(v, ch, note);
        if (n_[v] == kStack) { for (int i = 1; i < kStack; ++i) held_[v][i - 1] = held_[v][i]; --n_[v]; }
        held_[v][n_[v]++] = {note, ch, vel};
        VoiceOut& o = out[v];
        o.begin();
        o.note.store(note); o.chan.store(ch); o.vel.store(vel);
        o.seq.fetch_add(1);
        o.gate.store(true);
        o.end();
    }

    void noteOff(int ch, int note)
    {
        const int v = voiceOf(ch);
        if (v < 0) return;
        const bool wasTop = n_[v] > 0 && held_[v][n_[v] - 1].note == note && held_[v][n_[v] - 1].ch == ch;
        remove(v, ch, note);
        if (!wasTop) return;
        VoiceOut& o = out[v];
        o.begin();
        if (n_[v] == 0) o.gate.store(false);
        else {
            const Held& h = held_[v][n_[v] - 1];   // fall back to the newest held note, gate stays on
            o.note.store(h.note); o.chan.store(h.ch); o.vel.store(h.vel);
        }
        o.end();
    }

    void pitchBend(int ch, int value) { bend[ch & 15].store(value); }

private:
    struct Held { int note, ch, vel; };
    Held held_[kVoices][kStack];
    int n_[kVoices] = {};
    bool mono_ = true;

    int voiceOf(int ch) const { return mono_ ? 0 : (ch >= 0 && ch < kVoices ? ch : -1); }

    void remove(int v, int ch, int note)
    {
        int w = 0;
        for (int i = 0; i < n_[v]; ++i)
            if (!(held_[v][i].note == note && held_[v][i].ch == ch)) held_[v][w++] = held_[v][i];
        n_[v] = w;
    }
};

// Sender thread: the gate of one voice as sent, with the retrigger and the shortest pulse (one round each).
// round(): the value to send this round for a gate that is on at `high` (0..1).
class GateSend {
public:
    float round(const VoiceOut& o, float high) { return round(o.snap(), high); }
    float round(const VoiceSnap& o, float high)
    {
        const unsigned c = o.cut;
        const unsigned s = o.seq;
        const bool on = o.gate;
        if (c != cut_) {   // all notes off: low now, no pending pulse; a note-on after it in the same block still counts
            cut_ = c;
            phase_ = 0;
            if (s == seen_ || !on) { seen_ = s; sentHigh_ = false; return 0.0f; }
            sentHigh_ = false;   // fall through: the new note starts from low
        }
        if (s != seen_) {
            seen_ = s;
            if (sentHigh_) { phase_ = 1; sentHigh_ = false; return 0.0f; }   // retrigger: low for one round
            phase_ = 0; sentHigh_ = true; return high;                       // a new note: high now, at least one round
        }
        if (phase_ == 1) { phase_ = 0; sentHigh_ = true; return high; }      // after the retrigger low: high
        sentHigh_ = on;
        return on ? high : 0.0f;
    }
    void reset(const VoiceOut& o) { seen_ = o.seq.load(); cut_ = o.cut.load(); phase_ = 0; sentHigh_ = false; }
    bool busy() const { return phase_ == 1; }
    float level(float high) const { return sentHigh_ ? high : 0.0f; }   // the gate as last stepped, at today's level   // review CV-5: the high after a retrigger low needs the next block

private:
    unsigned seen_ = 0, cut_ = 0;
    int phase_ = 0;
    bool sentHigh_ = false;
};

} // namespace scv
