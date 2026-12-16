// finger_list.h - the finger-scrolled list of the blackdingus skins (first built in percSeq's ASSIGN page).
//
// SPDX-License-Identifier: MIT
//
// A list on the screen is: N rows of value labels (the plugin fills their texts), one amber "picked" row,
// one touch pad (an XYPad with ResetOnGestureEnd on both handles) over the rows, a thin position bar made
// of pieces 1, 2, 4 .. 512 px high, and a Q-Link knob that scrolls one row per step.
//
// Touch (measured on the MPC One G2 with percSeq): the MPC resets X, then Y, when the finger lifts. Less than
// half a row of movement is a tap (it picks the row under the finger); more is a drag (the list moves in
// whole rows). The pad runs kPadB px below the last row so no touch on a row reads 0.
//
// This header has no threads and no host calls: the plugin reads the parameters, calls these functions and
// writes the results back. Not real-time critical (no allocation either).

#ifndef BLACKDINGUS_FINGER_LIST_H
#define BLACKDINGUS_FINGER_LIST_H

#include <algorithm>
#include <cmath>

namespace flist {

constexpr float kPitch = 56;      // row pitch in px (34 px text, 52 px rows, 4 px gaps)
constexpr float kPadB = 16;       // the touch pad runs this far below the last row
constexpr int kBarPieces = 10;    // position bar pieces: 1, 2, 4 .. 512 px

inline float padHeight(int rows, float pitch = kPitch) { return rows * pitch - 4 + kPadB; }

struct List
{
    int rows = 1;        // rows on the screen
    float pitch = kPitch;   // row pitch in px (driftMod's MATRIX picker: 80, as the MPC's side panel)
    int count = 0;       // entries
    int scroll = 0;      // first shown entry
    // touch state
    bool down = false, moved = false;
    float y0 = 0;
    int s0 = 0;
    float lastX = -1, lastY = -1;

    int maxScroll() const { return std::max(0, count - rows); }
    void clampScroll() { scroll = std::max(0, std::min(maxScroll(), scroll)); }
    // keep entry e on the screen
    void show(int e)
    {
        if (e < 0) return;
        if (e < scroll) scroll = e;
        else if (e >= scroll + rows) scroll = e - rows + 1;
        clampScroll();
    }

    // The pad's normalised X / Y (y = 1 at the top). Returns the picked entry (a tap), or -1.
    // *scrolled is set when a drag moved the list.
    int touch(float x, float y, bool* scrolled)
    {
        if (scrolled) *scrolled = false;
        if (x == lastX && y == lastY) return -1;
        lastX = x; lastY = y;
        const bool rest = (x == 0.0f && y == 0.0f), half = (x == 0.0f || y == 0.0f);
        const float ph = padHeight(rows, pitch);
        const float py = ph - std::max(0.0f, std::min(1.0f, y)) * ph;   // px from the top of the pad
        if (!down)
        {
            if (rest || half) return -1;   // the second value of a press has not arrived yet
            down = true; moved = false; y0 = py; s0 = scroll;
            return -1;
        }
        if (rest)
        {
            down = false;
            if (moved) return -1;
            const int r = (int)std::floor(y0 / pitch);
            if (r < 0 || r >= rows) return -1;
            const int e = scroll + r;
            return e < count ? e : -1;
        }
        if (half) return -1;   // the lift has begun
        const float d = y0 - py;   // > 0: the finger moved up
        if (std::fabs(d) >= (pitch - 4) * 0.5f) moved = true;
        if (!moved) return -1;
        const int s = std::max(0, std::min(maxScroll(), s0 + (int)(d / pitch)));
        if (s != scroll) { scroll = s; if (scrolled) *scrolled = true; }
        return -1;
    }

    // The Q-Link scroll knob: it rests at 0.5; a step up or down moves one row. Returns true if the knob
    // moved (the caller writes 0.5 back).
    bool knob(float v)
    {
        if (v == 0.5f) return false;
        scroll += v > 0.5f ? 1 : -1;
        clampScroll();
        return true;
    }

    // The position bar: for piece p (0 = 1 px .. 9 = 512 px), x = 1 shown / 0 parked, y = 1 - top / height.
    void bar(float x[kBarPieces], float y[kBarPieces]) const
    {
        const float H = rows * pitch - 4;
        int len = 0, top = 0;
        if (count > 0)
        {
            len = std::max(6, (int)std::lround(H * std::min(rows, count) / count));
            top = std::max(0, std::min((int)H - len, (int)std::lround(H * scroll / count)));
        }
        int off = top;
        for (int p = kBarPieces - 1; p >= 0; --p)
        {
            const bool on = ((len >> p) & 1) != 0;
            x[p] = on ? 1.0f : 0.0f;
            y[p] = on ? 1.0f - off / H : 0.0f;
            if (on) off += 1 << p;
        }
    }
};

} // namespace flist

#endif
