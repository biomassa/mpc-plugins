// search_kbd.h - the search keyboard of the blackdingus ASSIGN panels (user decisions 2026-12-16, mockup A).
//
// SPDX-License-Identifier: MIT
//
// The MPC's own keyboard overlay does not open on a plugin skin (measured with kbdProbe, 2026-12-16), so the panel
// draws its own: a QWERTY keyboard over the left part of the ASSIGN panel, one touch pad (an XYPad with
// ResetOnGestureEnd, as the finger lists) over it. The plugin works out the key from the touch position.
//
//   row 0  Q W E R T Y U I O P      (1 2 3 4 5 6 7 8 9 0 while 123 is on)
//   row 1   A S D F G H J K L
//   row 2    Z X C V B N M  DEL
//   row 3  123  SPACE  CLEAR
//
// A key lights (marker = key index + 1) while the finger is on it; the key acts when the finger lifts on the same
// key. Matching: the text is found anywhere in the name, any letter case.
//
// No threads, no host calls, no allocation in touch(): the plugin reads the pad's parameters, calls these
// functions and writes the results back.

#ifndef BLACKDINGUS_SEARCH_KBD_H
#define BLACKDINGUS_SEARCH_KBD_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

namespace skbd {

// geometry in panel pixels (the panel is 1280 x 628); the skin uses the same numbers (common/search_skin.py)
constexpr int kX = 20, kY = 150, kW = 58, kH = 64, kG = 4;      // key size and gap
constexpr int kRowOff[3] = {0, 31, 62};                          // rows 0-2 start this far right
constexpr int kPadX = kX, kPadY = kY, kPadW = 616, kPadH = 4 * kH + 3 * kG;   // the touch pad: all four rows
constexpr int kMaxText = 24;

enum Key { kNone = -1, kDel = 100, kDigits, kSpace, kClear };

// the key at pad pixel (px, py) from the pad's top-left: a letter / digit index 0-35 (see charOf), or a Key
struct KeyBox { int code, x, y, w, h; };
inline int keyCount() { return 10 + 9 + 7 + 1 + 3; }
inline KeyBox keyBox(int i)   // i = 0 .. keyCount() - 1, in panel pixels
{
    const int rowY[4] = {kY, kY + kH + kG, kY + 2 * (kH + kG), kY + 3 * (kH + kG)};
    if (i < 10) return {i, kX + kRowOff[0] + i * (kW + kG), rowY[0], kW, kH};
    if (i < 19) return {i, kX + kRowOff[1] + (i - 10) * (kW + kG), rowY[1], kW, kH};
    if (i < 26) return {i, kX + kRowOff[2] + (i - 19) * (kW + kG), rowY[2], kW, kH};
    if (i == 26) return {kDel, kX + kRowOff[2] + 7 * (kW + kG), rowY[2], 2 * kW + kG, kH};
    if (i == 27) return {kDigits, kX, rowY[3], 120, kH};
    if (i == 28) return {kSpace, kX + 124, rowY[3], 330, kH};
    return {kClear, kX + 458, rowY[3], 158, kH};
}
// the character of key index i (0-25) with the top row in letters or digits
inline char charOf(int i, bool digits)
{
    static const char* letters = "QWERTYUIOPASDFGHJKLZXCVBNM";
    static const char* nums = "1234567890";
    if (i < 10 && digits) return nums[i];
    return i >= 0 && i < 26 ? letters[i] : 0;
}
// the key index (0 .. keyCount() - 1) under panel pixel (x, y), or -1
inline int keyAt(float x, float y)
{
    for (int i = 0; i < keyCount(); ++i)
    {
        const KeyBox b = keyBox(i);
        if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) return i;
    }
    return -1;
}

// "contains, any case" (user 2026-12-16)
inline bool matches(const std::string& name, const std::string& text)
{
    if (text.empty()) return true;
    auto low = [](unsigned char c) { return (char)std::tolower(c); };
    for (size_t s = 0; s + text.size() <= name.size(); ++s)
    {
        size_t k = 0;
        while (k < text.size() && low((unsigned char)name[s + k]) == low((unsigned char)text[k])) ++k;
        if (k == text.size()) return true;
    }
    return false;
}

struct Keyboard
{
    std::string text;      // the search text (upper case, as typed)
    // review C-6: room for kMaxText characters from the start, so press() never allocates (callers may run on an
    // audio thread; they used to reserve it themselves)
    Keyboard() { text.reserve(kMaxText + 1); }
    bool digits = false;   // 123: the top row shows digits
    int lit = -1;          // key index under the finger, or -1
    bool down = false;
    float lastX = -1, lastY = -1;

    // The pad's normalised X / Y (y = 1 at the top; both 0 = the finger lifted). Returns true when the text or the
    // digits state changed. litChanged is set when the lit key changed (the marker parameter must be written).
    bool touch(float x, float y, bool* litChanged)
    {
        *litChanged = false;
        if (x == lastX && y == lastY) return false;
        lastX = x; lastY = y;
        const bool rest = (x == 0.0f && y == 0.0f), half = (x == 0.0f || y == 0.0f);
        if (rest)
        {
            const int k = lit;
            down = false;
            if (lit != -1) { lit = -1; *litChanged = true; }
            return k >= 0 && press(k);
        }
        if (half) return false;   // the first value of a press, or the lift has begun
        const float px = kPadX + std::max(0.0f, std::min(1.0f, x)) * kPadW;
        const float py = kPadY + (1.0f - std::max(0.0f, std::min(1.0f, y))) * kPadH;
        const int k = keyAt(px, py);
        down = true;
        if (k != lit) { lit = k; *litChanged = true; }
        return false;
    }
    bool press(int i)
    {
        const int code = keyBox(i).code;
        if (code == kDel) { if (text.empty()) return false; text.pop_back(); return true; }
        if (code == kDigits) { digits = !digits; return true; }
        if (code == kClear) { if (text.empty()) return false; text.clear(); return true; }
        if ((int)text.size() >= kMaxText) return false;
        if (code == kSpace) { text += ' '; return true; }
        const char c = charOf(code, digits);
        if (!c) return false;
        text += c;
        return true;
    }
    void reset() { text.clear(); digits = false; lit = -1; down = false; lastX = lastY = -1; }
};

} // namespace skbd

#endif
