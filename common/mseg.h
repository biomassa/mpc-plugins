// mseg.h - the multi-segment modulator (MSEG) shared by driftMod and driftLoop: marks, their curve, and the editor
// logic of an MSEG page (the marks editor of tempoDrift, made general). User decisions:
// ~/Dropbox/MPC/notes/mpc-plugins/mseg-decisions.md.
//
// SPDX-License-Identifier: MIT
//
// A pass of an MSEG runs from x = 0 to x = 1 (one LFO cycle, one envelope pass). Marks sit at x 0..1 (sorted, unique)
// with a value y 0..1 (UNIPOLAR: y; BIPOLAR: 2y - 1) and a SHAPE: how the value ARRIVES at the mark from the mark
// before (JUMP holds the value before, then jumps; LIN straight; EXP starts slowly; LOG starts quickly). The segment
// after the last mark goes to the first mark of the next pass (as tempoDrift's loop), so at x = 1 the value is the
// one the next pass starts with.
//
// The engine part (Marks, at) has no threads, no host calls and no allocation (audio thread). The editor part (Editor)
// runs on a plugin's control thread through a small host interface (see Editor).

#ifndef COMMON_MSEG_H
#define COMMON_MSEG_H

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>

namespace mseg {

constexpr int kMax = 16;   // marks per MSEG (user 2026-12-13)
enum Shape { kJump = 0, kLin, kExp, kLog, kShapes };
constexpr int kSnaps = 5;   // SNAP: Off, 1/4, 1/8, 1/16, 1/32 of the pass (default 1/16)
constexpr int kSnapDefault = 3;
inline int snapDiv(int snap) { static const int d[kSnaps] = {0, 4, 8, 16, 32}; return d[snap < 0 ? 0 : (snap >= kSnaps ? kSnaps - 1 : snap)]; }
inline const char* snapName(int snap) { static const char* n[kSnaps] = {"OFF", "1/4", "1/8", "1/16", "1/32"}; return n[snap < 0 ? 0 : (snap >= kSnaps ? kSnaps - 1 : snap)]; }

struct Mark { float x = 0.0f, y = 0.0f; int shape = kLin; };
struct Marks
{
    int n = 1;
    Mark m[kMax];
};

// a new or cleared MSEG: one flat mark at the start, at "no modulation" (user 2026-12-13): UNIPOLAR 0, BIPOLAR the centre
inline Marks flat(bool bipolar)
{
    Marks k;
    k.n = 1;
    k.m[0].x = 0.0f;
    k.m[0].y = bipolar ? 0.5f : 0.0f;
    k.m[0].shape = kLin;
    return k;
}
// the curve is still the new / cleared one of that polarity (driftLoop: a polarity switch moves only such a curve)
inline bool isFlat(const Marks& k, bool bipolar)
{
    const Marks f = flat(bipolar);
    return k.n == 1 && k.m[0].x == f.m[0].x && k.m[0].y == f.m[0].y && k.m[0].shape == f.m[0].shape;
}

// the shaped value from a to b at f 0..1 (as tempoDrift)
inline float shaped(float a, float b, float f, int shape)
{
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    switch (shape)
    {
        case kJump: return a;
        case kExp: return a + (b - a) * f * f * f;
        case kLog: { const float g = 1.0f - f; return a + (b - a) * (1.0f - g * g * g); }
        default: return a + (b - a) * f;
    }
}

// the value (y 0..1) at x 0..1 of the pass; marks sorted by x
inline float at(const Marks& mk, double x)
{
    const int n = mk.n < 1 ? 1 : (mk.n > kMax ? kMax : mk.n);
    if (n == 1) return mk.m[0].y;
    if (x < 0.0) x = 0.0;
    if (x > 1.0) x = 1.0;
    int k = n - 1;   // the last mark at or before x (or the last mark, wrapped)
    for (int j = 0; j < n; ++j)
        if (mk.m[j].x <= x) k = j;
        else break;
    const Mark& a = mk.m[k];
    const Mark& b = mk.m[(k + 1) % n];
    double from = a.x, to = b.x, p = x;
    if (to <= from) to += 1.0;   // the segment wraps over the pass end
    if (p < from) p += 1.0;      // x is before the first mark: inside the wrapped segment
    const float f = to > from ? (float)((p - from) / (to - from)) : 0.0f;
    return shaped(a.y, b.y, f, b.shape);
}

// keeps the marks valid: 1..kMax, x in [0, 1), y in 0..1, sorted, unique x
inline void tidy(Marks& mk)
{
    mk.n = mk.n < 1 ? 1 : (mk.n > kMax ? kMax : mk.n);
    for (int i = 0; i < mk.n; ++i)
    {
        Mark& a = mk.m[i];
        if (!std::isfinite(a.x)) a.x = 0.0f;
        if (!std::isfinite(a.y)) a.y = 0.0f;
        a.x = std::max(0.0f, std::min(0.9999f, a.x));
        a.y = std::max(0.0f, std::min(1.0f, a.y));
        a.shape = a.shape < 0 ? kLin : (a.shape >= kShapes ? kLin : a.shape);
    }
    std::sort(mk.m, mk.m + mk.n, [](const Mark& a, const Mark& b) { return a.x < b.x; });
    int w = 1;
    for (int i = 1; i < mk.n; ++i)
        if (mk.m[i].x > mk.m[w - 1].x + 1e-6f) mk.m[w++] = mk.m[i];
    mk.n = w;
}

// ---- the editor of an MSEG page (control thread) ---------------------------------------------------------------------
// One editor per plugin, shared by all its MSEG pages (user 2026-12-13): it shows the MSEG the plugin gives it.
// Display parameters (indices in Idx): the drawn line (kCols columns, two strips each, as tempoDrift), the markers
// (x, y, shape per mark; count), the selection ring, the touch pad, the playhead, and the row-3 controls VALUE,
// SHAPE, POSITION, MARK plus DELETE and CLEAR.
constexpr int kCols = 150, kLevels = 64;   // the line: 150 columns of 8 px (as driftMod's envelope canvas), 64 levels
constexpr float kW = 1200.0f, kHDefault = 252.0f, kPadM = 16.0f, kHit = 40.0f, kDragPx = 8.0f;   // the editor area (px)

struct Idx
{
    int hi0, lo0;          // kCols each: line top frame (see draw(); kLevels = empty), line bottom
    int x0, y0, s0;        // kMax each: marker x, y (0..1), shape
    int count;             // the number of marks (marker visibility)
    int sel, selX, selY;   // the selected mark (0 = none, 1..n) and its ring
    int touchX, touchY;    // the touch pad (ResetOnGestureEnd: 0 0 = lifted)
    int head;              // the playhead 0..1
    int value;             // VALUE knob: 0..1 = 0..100 % (UNIPOLAR) or -100..100 % (BIPOLAR)
    int shape;             // SHAPE: 0..3
    int pos;               // POSITION knob: 0..1
    int mark;              // MARK knob: 1..kMax (the selected mark)
    int del, clr;          // DELETE, CLEAR buttons
    int drag = -1;         // review C-2: 1 while a finger is on the editor (the skin hides the curve columns), or -1
    int countText;         // "MARK 3 / 5" (a text parameter)
};

// H: the plugin's host side, with
//   float getN(int i); void echoN(int i, float norm); void setDisp(int i, float plain); void setDispN(int i, float norm);
//   bool changed(int i); void textNotify(int i); double nowMs();
template <class H>
class Editor
{
public:
    // h: the editor area's height in px (the skin's); colours: line colours in the top strip (driftLoop: one per voice)
    Editor(H& h, const Idx& ix, float hPx = kHDefault, int colours = 1) : h_(h), ix_(ix), kH(hPx), colours_(colours) {}
    // the line colour (0..colours-1): driftLoop draws in the focused voice's colour
    void colour(int c) { c = std::max(0, std::min(colours_ - 1, c)); if (c != colour_) { colour_ = c; dirty_ = true; } }

    // A new MSEG is shown (another modulator, another page, a loaded project): the mirrors and the drawing follow.
    void show(int id) { if (id != shownId_) { shownId_ = id; select(0); dirty_ = true; mirrorsDirty_ = true; } }
    void redraw() { dirty_ = true; mirrorsDirty_ = true; }

    // One control tick for the shown MSEG. m: its marks (changed here by touches and knobs); bipolar: the polarity
    // (texts, CLEAR); snap 0..4. Returns true when m changed (the plugin stores and publishes it).
    bool pass(Marks& m, bool bipolar, int snap)
    {
        bip_ = bipolar;
        snap_ = snap;
        bool edit = false;
        // MARK knob and the selection
        if (h_.changed(ix_.mark))
        {
            const int k = std::max(1, std::min(m.n, (int)std::lround(1.0f + h_.getN(ix_.mark) * (kMax - 1))));
            select(k);
        }
        if (sel() > m.n) select(0);   // a selection past the last mark selects nothing (user 2026-12-13)
        const int s = sel();
        if (s != shownSel_) { shownSel_ = s; mirrorsDirty_ = true; dirty_ = true; }
        if (s >= 1 && s <= m.n)
        {
            Mark& k = m.m[s - 1];
            if (h_.changed(ix_.value)) { k.y = valueKnob(k.y); edit = true; }
            if (h_.changed(ix_.shape)) { k.shape = std::max(0, std::min(kShapes - 1, (int)std::lround(h_.getN(ix_.shape) * (kShapes - 1)))); edit = true; }
            if (h_.changed(ix_.pos))
            {
                const float x = posKnob(m, s - 1, k.x);
                if (x != k.x) { k.x = x; edit = true; }
                posBack(k.x);   // the knob shows the mark's place (no spring back, user 2026-12-13)
            }
        }
        else
        {
            // no mark selected: a turn is undone, the knobs stay where they were (user 2026-12-13)
            const int ks[3] = {ix_.value, ix_.shape, ix_.pos};
            for (int i = 0; i < 3; ++i)
                if (h_.changed(ks[i])) h_.echoN(ks[i], rest_[i]);
        }
        if (h_.changed(ix_.del) && h_.getN(ix_.del) >= 0.5f)
        {
            h_.echoN(ix_.del, 0.0f);
            if (s >= 1 && s <= m.n && m.n > 1)   // the last mark stays (an MSEG always has one)
            {
                for (int i = s - 1; i < m.n - 1; ++i) m.m[i] = m.m[i + 1];
                --m.n;
                select(std::max(1, s - 1));
                edit = true;
            }
        }
        if (h_.changed(ix_.clr) && h_.getN(ix_.clr) >= 0.5f)
        {
            h_.echoN(ix_.clr, 0.0f);
            m = flat(bip_);
            select(0);
            edit = true;
        }
        if (touch(m)) edit = true;
        if (edit) { tidy(m); dirty_ = true; mirrorsDirty_ = true; }
        if (mirrorsDirty_) { mirrorsDirty_ = false; mirrors(m); }
        if (dirty_) { dirty_ = false; draw(m); }
        // review C-2 (user 2026-12-19): while a finger is down the skin hides the 300 curve columns (each touch move made the
        // MPC redraw them: ~90 % of a core, measured); the columns are drawn again on release
        if (!t_.down && colsPending_) drawColumns(m);
        if (ix_.drag >= 0 && t_.down != dragShown_) { dragShown_ = t_.down; h_.setDisp(ix_.drag, t_.down ? 1.0f : 0.0f); }
        return edit;
    }

    // the playhead (x 0..1) or none
    void head(bool on, float x)
    {
        const float v = on ? std::max(0.0f, std::min(1.0f, x)) : 0.0f;
        if (std::fabs(v - h_.getN(ix_.head)) > 0.002f) h_.echoN(ix_.head, v);
    }

    // texts for the plugin's formatValue (any thread)
    bool text(int index, std::string& out) const
    {
        std::lock_guard<std::mutex> l(textM_);
        if (index == ix_.value) { out = valueText_; return true; }
        if (index == ix_.pos) { out = posText_; return true; }
        if (index == ix_.countText) { out = countText_; return true; }
        if (index == ix_.mark) { out = markText_; return true; }
        return false;
    }
    static std::string pct(float v, bool bip)
    {
        char b[24];
        std::snprintf(b, sizeof b, bip ? "%+.1f %%" : "%.1f %%", v);
        return b;
    }

private:
    H& h_;
    Idx ix_;
    const float kH;          // the editor area's height (px)
    const int colours_;      // line colours in the top strip
    int colour_ = 0;
    int shownId_ = -1, shownSel_ = -1, snap_ = kSnapDefault;
    bool bip_ = false, dirty_ = true, mirrorsDirty_ = true;
    mutable std::mutex textM_;
    std::string valueText_, posText_, countText_, markText_;
    struct Touch { float x = 0, y = 0, sx = 0, sy = 0; bool down = false, moved = false; int target = -1; };
    Touch t_;
    double lastClick_ = -1.0, lastPosClick_ = -1.0;
    float valPrev_ = -1.0f, posPrev_ = -1.0f;
    float rest_[3] = {0.5f, 1.0f / 3.0f, 0.0f};   // VALUE, SHAPE, POSITION where they stay while no mark is selected

    int sel() const { return (int)std::lround(h_.getN(ix_.sel) * kMax); }
    void select(int s) { h_.echoN(ix_.sel, (float)s / kMax); }
    void setText(std::string& s, const std::string& v, int idx)
    {
        bool ch;
        { std::lock_guard<std::mutex> l(textM_); ch = s != v; if (ch) s = v; }
        if (ch) h_.textNotify(idx);
    }
    float yOfValue(float pctv) const { return bip_ ? (pctv / 100.0f + 1.0f) * 0.5f : pctv / 100.0f; }
    float valueOfY(float y) const { return bip_ ? (2.0f * y - 1.0f) * 100.0f : y * 100.0f; }
    // the VALUE knob follows the polarity (user 2026-12-13): UNIPOLAR 0..100 %, BIPOLAR -100..100 %
    float valueNorm(float pctv) const { return bip_ ? (pctv + 100.0f) / 200.0f : pctv / 100.0f; }
    float pctOfNorm(float v) const { return bip_ ? v * 200.0f - 100.0f : v * 100.0f; }

    // VALUE knob (as tempoDrift's MARK knob, user 2026-12-13). MEASURED on the MPC: one Q-Link click moves a knob by
    // 1/128 of its range and lands on the 1/128 grid. A value on that grid is read as clicks: 0.1 % per click, 1 % when
    // the clicks come less than 60 ms apart; the knob then shows the new value. Any other value (a touch) is taken.
    float valueKnob(float y)
    {
        const float prev = valPrev_, v = h_.getN(ix_.value);
        valPrev_ = v;
        const float g = v * 128.0f;
        const float lo = bip_ ? -100.0f : 0.0f;
        if (std::fabs(g - std::round(g)) > 1e-3f || v == prev || prev < 0.0f)
            return yOfValue(std::max(lo, std::min(100.0f, pctOfNorm(v))));
        const double now = h_.nowMs();
        const bool fast = lastClick_ >= 0.0 && now - lastClick_ < 60.0;
        lastClick_ = now;
        const int n = std::max(1, (int)std::lround(std::fabs(v - prev) * 128.0f));
        const float step = (fast ? 1.0f : 0.1f) * (float)n * (v > prev ? 1.0f : -1.0f);   // per click, either polarity
        const float out = std::max(lo, std::min(100.0f, std::round((valueOfY(y) + step) * 10.0f) / 10.0f));
        h_.echoN(ix_.value, valueNorm(out));
        valPrev_ = h_.getN(ix_.value);
        return yOfValue(out);
    }
    // POSITION knob (user 2026-12-13): a click moves the mark 0.1 % of the pass (1 % when the clicks come less than
    // 60 ms apart); with SNAP on, the mark stops on each grid line it passes. A touch value is taken (snapped). The
    // mark stays between its neighbours.
    float posKnob(const Marks& m, int i, float x)
    {
        const float prev = posPrev_, v = h_.getN(ix_.pos);
        posPrev_ = v;
        const float g = v * 128.0f;
        float want;
        if (std::fabs(g - std::round(g)) > 1e-3f || v == prev || prev < 0.0f) want = snapped(v);
        else
        {
            const double now = h_.nowMs();
            const bool fast = lastPosClick_ >= 0.0 && now - lastPosClick_ < 60.0;
            lastPosClick_ = now;
            const int n = std::max(1, (int)std::lround(std::fabs(v - prev) * 128.0f));
            const float dir = v > prev ? 1.0f : -1.0f;
            want = x + (fast ? 0.01f : 0.001f) * n * dir;
            const int d = snapDiv(snap_);
            if (d > 0)   // the next grid line in the direction of the turn stops the mark
            {
                const float g = dir > 0.0f ? (std::floor(x * d + 1e-3f) + 1.0f) / d : (std::ceil(x * d - 1e-3f) - 1.0f) / d;
                if (dir > 0.0f ? want > g : want < g) want = g;
            }
            return clampFree(m, i, want);
        }
        return clampX(m, i, want);
    }
    void posBack(float x) { h_.echoN(ix_.pos, x); posPrev_ = h_.getN(ix_.pos); }
    float snapped(float x) const
    {
        const int d = snapDiv(snap_);
        if (d > 0) x = std::round(x * d) / d;
        return std::max(0.0f, std::min(0.9999f, x));
    }
    // mark i kept between its neighbours, not snapped
    float clampFree(const Marks& m, int i, float x) const
    {
        const float eps = 1e-4f;
        const float lo = i > 0 ? m.m[i - 1].x + eps : 0.0f;
        const float hi = i + 1 < m.n ? m.m[i + 1].x - eps : 0.9999f;
        if (lo > hi) return m.m[i].x;
        return std::max(lo, std::min(hi, x));
    }
    // the free range of mark i (between its neighbours; x stay unique and in order)
    float clampX(const Marks& m, int i, float x) const
    {
        const float eps = 1e-4f;
        const float lo = i > 0 ? m.m[i - 1].x + eps : 0.0f;
        const float hi = i + 1 < m.n ? m.m[i + 1].x - eps : 0.9999f;
        if (lo > hi) return m.m[i].x;
        const int d = snapDiv(snap_);
        float v = std::max(lo, std::min(hi, x));
        if (d > 0)
        {
            float s = std::round(v * d) / d;
            if (s < lo) s += 1.0f / d;
            if (s > hi) s -= 1.0f / d;
            if (s >= lo && s <= hi) v = s;
        }
        return v;
    }

    // tap = select a mark (within kHit px) or add one (snapped, on the curve); drag = move it (x and value)
    bool touch(Marks& m)
    {
        const float tx = h_.getN(ix_.touchX), ty = h_.getN(ix_.touchY);
        if (tx == t_.x && ty == t_.y) return false;
        t_.x = tx; t_.y = ty;
        const bool rest = tx == 0.0f && ty == 0.0f, both = tx != 0.0f && ty != 0.0f;   // one axis at 0 = the lift has begun
        bool pressed = false;
        if (!t_.down && both) { t_.down = true; pressed = true; }
        else if (t_.down && rest) { t_.down = false; t_.target = -1; return false; }
        else if (!(t_.down && both)) return false;
        const float px = std::max(0.0f, std::min(kW, tx * (kW + 2 * kPadM) - kPadM));
        const float py = std::max(0.0f, std::min(kH, ty * (kH + 2 * kPadM) - kPadM));   // from the bottom
        if (pressed)
        {
            t_.sx = px; t_.sy = py; t_.moved = false; t_.target = -1;
            int best = -1; float bd = 1e9f;
            for (int k = 0; k < m.n; ++k)
            {
                const float d = std::hypot(px - m.m[k].x * kW, py - m.m[k].y * kH);
                if (d < bd) { bd = d; best = k; }
            }
            if (best >= 0 && bd <= kHit) { t_.target = best; select(best + 1); return false; }
            if (m.n >= kMax) return false;
            const float x = snapped(px / kW);
            for (int k = 0; k < m.n; ++k) if (std::fabs(m.m[k].x - x) < 1e-4f) { t_.target = k; select(k + 1); return false; }   // taken
            const float y = at(m, x);   // a new mark sits on the curve (no jump in what plays)
            int ins = 0;
            while (ins < m.n && m.m[ins].x < x) ++ins;
            for (int k = m.n; k > ins; --k) m.m[k] = m.m[k - 1];
            m.m[ins].x = x; m.m[ins].y = y; m.m[ins].shape = kLin;
            ++m.n;
            t_.target = ins;
            select(ins + 1);
            return true;
        }
        if (std::hypot(px - t_.sx, py - t_.sy) > kDragPx) t_.moved = true;
        const int k = t_.target;
        if (k < 0 || k >= m.n || !t_.moved) return false;
        m.m[k].x = clampX(m, k, px / kW);
        m.m[k].y = std::max(0.0f, std::min(1.0f, py / kH));
        return true;
    }

    void mirrors(const Marks& m)
    {
        const int s = sel();
        const bool has = s >= 1 && s <= m.n;
        if (has)
        {
            const Mark& k = m.m[s - 1];
            h_.echoN(ix_.value, valueNorm(std::round(valueOfY(k.y) * 10.0f) / 10.0f));
            h_.echoN(ix_.shape, (float)k.shape / (kShapes - 1));
            h_.echoN(ix_.pos, k.x);
            h_.echoN(ix_.mark, (float)(s - 1) / (kMax - 1));
        }
        valPrev_ = h_.getN(ix_.value);
        posPrev_ = h_.getN(ix_.pos);
        rest_[0] = h_.getN(ix_.value); rest_[1] = h_.getN(ix_.shape); rest_[2] = h_.getN(ix_.pos);
        (void)h_.changed(ix_.value); (void)h_.changed(ix_.shape); (void)h_.changed(ix_.pos); (void)h_.changed(ix_.mark);
        char b[48];
        setText(valueText_, has ? pct(valueOfY(m.m[s - 1].y), bip_) : "-", ix_.value);
        if (has)
        {
            const int d = snapDiv(snap_);
            const float x = m.m[s - 1].x;
            if (d > 0 && std::fabs(x * d - std::round(x * d)) < 1e-3f) std::snprintf(b, sizeof b, "%d/%d", (int)std::lround(x * d), d);
            else std::snprintf(b, sizeof b, "%.1f %%", x * 100.0f);
        }
        setText(posText_, has ? std::string(b) : "-", ix_.pos);
        setText(markText_, has ? std::to_string(s) : "-", ix_.mark);
        setText(countText_, has ? "MARK " + std::to_string(s) + " / " + std::to_string(m.n) : "MARKS " + std::to_string(m.n), ix_.countText);
    }
    int level(float y) const { return (int)std::lround(std::max(0.0f, std::min(1.0f, y)) * (kLevels - 1)); }
    bool colsPending_ = false, dragShown_ = false;
    void draw(const Marks& m)
    {
        if (t_.down && ix_.drag >= 0) colsPending_ = true; else drawColumns(m);
        drawMarks(m);
    }
    void drawColumns(const Marks& m)
    {
        colsPending_ = false;
        const int s = sel();
        const bool has = s >= 1 && s <= m.n;
        // the selected mark's segment (the line arriving at it, from the mark before; wrapped for the first)
        const double segB = has ? m.m[s - 1].x : 0.0;
        const double segA = has ? m.m[s >= 2 ? s - 2 : m.n - 1].x : 0.0;
        int lv[kCols];
        for (int c = 0; c < kCols; ++c) lv[c] = level(at(m, (c + 0.5) / kCols));
        for (int c = 0; c < kCols; ++c)
        {
            const double x = (double)c / kCols;   // the column's left edge: a jump AT a mark belongs to that mark
            const bool lit = has && (m.n == 1 ? true : (segA < segB ? (x > segA && x <= segB) : (x > segA || x <= segB)));
            const int p = c > 0 ? lv[c - 1] : lv[kCols - 1];
            const int top = std::max(lv[c], c > 0 ? p : lv[c]), bot = std::min(lv[c], c > 0 ? p : lv[c]);
            // top strip frame: colour * (kLevels + 1) + level, or colours * (kLevels + 1) + level when lit (white)
            h_.setDisp(ix_.hi0 + c, (float)((lit ? colours_ : colour_) * (kLevels + 1) + top));
            h_.setDisp(ix_.lo0 + c, (float)bot);
        }
    }
    void drawMarks(const Marks& m)
    {
        const int s = sel();
        const bool has = s >= 1 && s <= m.n;
        for (int k = 0; k < kMax; ++k)
        {
            const bool in = k < m.n;
            h_.setDispN(ix_.x0 + k, in ? m.m[k].x : 0.0f);
            h_.setDispN(ix_.y0 + k, in ? m.m[k].y : 0.0f);
            h_.setDisp(ix_.s0 + k, in ? (float)m.m[k].shape : 1.0f);
        }
        h_.setDisp(ix_.count, (float)m.n);
        h_.setDispN(ix_.selX, has ? m.m[s - 1].x : 0.0f);
        h_.setDispN(ix_.selY, has ? m.m[s - 1].y : 0.0f);
    }
};

} // namespace mseg

#endif
