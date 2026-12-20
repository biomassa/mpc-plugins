// Tests of common/search_kbd.h (the ASSIGN panels' search keyboard; user 2026-12-16).
#include <cstdio>
#include <string>
#include "../search_kbd.h"

static int fails = 0, checks = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)

// the pad's normalised X / Y of panel pixel (x, y) (y = 1 at the top)
static void at(float x, float y, float& nx, float& ny)
{
    nx = (x - skbd::kPadX) / (float)skbd::kPadW;
    ny = 1.0f - (y - skbd::kPadY) / (float)skbd::kPadH;
}
// a tap in the middle of key i: down (X then Y arrive one by one, as on the MPC), then the lift (X, then Y reset)
static bool tap(skbd::Keyboard& k, int i)
{
    const skbd::KeyBox b = skbd::keyBox(i);
    float x, y; at(b.x + b.w * 0.5f, b.y + b.h * 0.5f, x, y);
    bool lit = false, ch = false;
    ch |= k.touch(x, 0.0f, &lit);
    ch |= k.touch(x, y, &lit);
    ch |= k.touch(0.0f, y, &lit);
    ch |= k.touch(0.0f, 0.0f, &lit);
    return ch;
}

int main()
{
    // every letter key types its letter
    {
        skbd::Keyboard k;
        const char* letters = "QWERTYUIOPASDFGHJKLZXCVBNM";
        bool all = true;
        for (int i = 0; i < 26; ++i) { k.reset(); tap(k, i); all = all && k.text == std::string(1, letters[i]); }
        CHECK(all, "each letter key types its letter");
    }
    // 123 swaps the top row to digits and back
    {
        skbd::Keyboard k;
        tap(k, 27);   // 123
        CHECK(k.digits, "123 shows the digits");
        tap(k, 0); tap(k, 9);
        CHECK(k.text == "10", "the top row types digits (1 ... 0)");
        tap(k, 10);
        CHECK(k.text == "10A", "rows 1-2 stay letters");
        tap(k, 27);
        tap(k, 0);
        CHECK(!k.digits && k.text == "10AQ", "ABC: letters again");
    }
    // DEL, SPACE, CLEAR
    {
        skbd::Keyboard k;
        tap(k, 2); tap(k, 28); tap(k, 3);
        CHECK(k.text == "E R", "SPACE types a space");
        tap(k, 26);
        CHECK(k.text == "E ", "DEL removes the last character");
        CHECK(tap(k, 29) && k.text.empty(), "CLEAR empties the text");
        CHECK(!tap(k, 26) && !tap(k, 29), "DEL / CLEAR on an empty text change nothing");
    }
    // the 24-character limit
    {
        skbd::Keyboard k;
        for (int n = 0; n < 30; ++n) tap(k, 0);
        CHECK((int)k.text.size() == skbd::kMaxText, "at most 24 characters");
    }
    // the key lights while the finger is on it; the lift types the key under the finger; off the keys: nothing
    {
        skbd::Keyboard k;
        const skbd::KeyBox q = skbd::keyBox(0), w = skbd::keyBox(1);
        float x, y; bool lit = false;
        at(q.x + 5, q.y + 5, x, y); k.touch(x, 0.0f, &lit); k.touch(x, y, &lit);
        CHECK(lit && k.lit == 0 && k.text.empty(), "Q lights while touched, nothing typed yet");
        at(w.x + 5, w.y + 5, x, y); k.touch(x, y, &lit);
        CHECK(lit && k.lit == 1, "the finger moves to W: W lights");
        k.touch(0.0f, y, &lit); k.touch(0.0f, 0.0f, &lit);
        CHECK(k.text == "W" && k.lit == -1, "the lift on W types W and the light goes out");
        at(q.x + q.w + 1, q.y + 5, x, y);   // the gap between Q and W
        k.touch(x, 0.0f, &lit); k.touch(x, y, &lit); k.touch(0.0f, y, &lit); k.touch(0.0f, 0.0f, &lit);
        CHECK(k.text == "W", "a touch in a gap types nothing");
    }
    // matching: contains, any case
    {
        CHECK(skbd::matches("V1 Cutoff", "CUT") && skbd::matches("Filter Cutoff Mod", "cut") && skbd::matches("x", ""),
              "contains, any case; an empty text matches everything");
        CHECK(!skbd::matches("Swing", "ST") && skbd::matches("Max Steps", "ST") && !skbd::matches("St", "STEP"),
              "no match when the text is not in the name");
    }
    // review C-6: a new keyboard has room for kMaxText characters, so typing never allocates (no reserve by the caller)
    {
        skbd::Keyboard k;
        const char* before = k.text.data();
        const size_t cap = k.text.capacity();
        for (int i = 0; i < skbd::kMaxText + 3; ++i) tap(k, 0);   // 'Q' 27 times: stops at kMaxText
        CHECK(cap >= (size_t)skbd::kMaxText && k.text.data() == before && (int)k.text.size() == skbd::kMaxText,
              "a full search text without a reallocation");
    }
    std::printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
