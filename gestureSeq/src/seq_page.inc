// seq_page.inc - gestureSeq's SEQ page: the piano roll, its touch surfaces, the selection and the note edits.
// Included inside class GestureSeq (private part). Runs on the control thread only (ctlTick -> seqPagePass), which also
// owns the sequences (master_), so edits need no lock except when master_ changes (the state save reads it).
//
// SPDX-License-Identifier: MIT
//
// Decisions: plan sections 10 and 15 (user 2026-12-06). The drawing and touch rules follow scalaSeq's SEQ page
// (selection phase): x-parked markers, binary bar pieces, ResetOnGestureEnd touch pads, C9 cancel.

// ---- rows: one row per mapped pad key (control thread; built with the table) ----
void buildRows(const scala::Scale& s, const scala::Mapping& m)
{
    nRows_ = 0;
    for (int k = 0; k < 128; ++k)
    {
        double c = 0;
        int d = 0, o = 0;
        keyRow_[k] = -1;
        if (!scala::keyCents(s, m, k, c, false, &d, &o)) continue;
        keyRow_[k] = nRows_;
        rowKey_[nRows_++] = k;
        keyCents_[k] = (float)c;
        keyDeg_[k] = (int16_t)d;
        keyOct_[k] = (int16_t)(o + (int)std::floor(m.middleNote / 12.0) - 2);   // user: the MPC octave of the root (60 = 3)
    }
    // the cents of the key after the last one (the top edge of the last row): one more average step
    lastStep_ = nRows_ > 1 ? (keyCents_[rowKey_[nRows_ - 1]] - keyCents_[rowKey_[0]]) / (nRows_ - 1) : 100.0f;
    {
        std::lock_guard<std::mutex> l(seqTextMutex_);
        for (int k = 0; k < 128; ++k)
            keyLab_[k] = keyRow_[k] < 0 ? "-" : std::to_string(keyOct_[k]) + "." + std::to_string(keyDeg_[k] + 1);
    }
    if (nRows_ > 0 && !rowsInit_)   // the first time: the root's row near the bottom of the view
    {
        rowsInit_ = true;   // user: the root key on row 4 from the bottom
        const int r = keyRow_[std::max(0, std::min(127, m.middleNote))];
        if (r >= 0 && getInt(kViewLow) == 0) echo(kViewLow, (float)std::max(0, r - 3));
    }
    viewDirty_ = true;
}
int viewLow() const { return std::max(0, std::min(std::max(0, nRows_ - kRowsN), getInt(kViewLow))); }
float rowCents(int idx) const
{
    if (nRows_ == 0) return (float)idx * 100.0f;
    if (idx < nRows_) return keyCents_[rowKey_[std::max(0, idx)]];
    return keyCents_[rowKey_[nRows_ - 1]] + (idx - nRows_ + 1) * lastStep_;
}
// row edges (0 .. 1 from the bottom of the roll), by cents as scalaSeq (user); equal rows where the cents do not rise
void computeRows()
{
    const int low = viewLow();
    const float c0 = rowCents(low);
    bool rising = true;
    for (int r = 0; r < kRowsN; ++r) rising = rising && rowCents(low + r + 1) > rowCents(low + r) + 1e-3f;
    const float span = rowCents(low + kRowsN) - c0;
    for (int r = 0; r <= kRowsN; ++r)
        rowY_[r] = rising && span > 1e-3f ? (rowCents(low + r) - c0) / span : (float)r / kRowsN;
}
int rowAtY(float yUp) const   // yUp: 0 .. 1 from the bottom
{
    for (int r = 0; r < kRowsN; ++r) if (yUp < rowY_[r + 1]) return r;
    return kRowsN - 1;
}
int rowOfKey(int key) const { return key >= 0 && key < 128 && keyRow_[key] >= 0 ? keyRow_[key] - viewLow() : -999; }

// ---- view ----
float zoomF() const { return (float)std::max(1, getInt(kZoom)); }
float pxOfPos(float pos) const { return (pos - (float)viewStart_) / zoomF() * kGW; }
float posOfPx(float px) const { return (float)viewStart_ + px / kGW * zoomF(); }
static float padPos(float centre, float size, float pad) { return std::max(0.0f, std::min(1.0f, (centre - size * 0.5f) / (pad - size))); }
static float xPark(float left, bool show) { return show ? std::max(0.0f, std::min(1.0f, (left + kOFF) / (kOFF + kGW))) : 0.0f; }
static float padPx(float v, float pad) { return 1.0f + v * (pad - 2.0f); }
double msNow() const { return ctlMs_; }
double playXMs_ = -1e9;               // review GS-2: when the playhead last moved
static constexpr double kPlayMs = 66.0;   // 15 updates a second
bool snapOn() const { return getInt(kSnap) == 1; }

// ---- the edited sequence ----
const gs::Seq& edS() const { return *master_[edSeq_]; }
// the notes get ids (the selection names notes by id); new notes come from merges, loads and pastes
void giveIds(gs::Seq& q) { for (gs::Note& n : q.notes) if (n.id == 0) n.id = ++nextId_; }
bool isSel(uint32_t id) const { return std::binary_search(sel_.begin(), sel_.end(), id); }
void setSel(uint32_t id, bool on)
{
    auto it = std::lower_bound(sel_.begin(), sel_.end(), id);
    const bool has = it != sel_.end() && *it == id;
    if (on && !has) sel_.insert(it, id);
    if (!on && has) sel_.erase(it);
    viewDirty_ = true;
}
int indexOfId(uint32_t id) const
{
    const auto& N = edS().notes;
    for (size_t i = 0; i < N.size(); ++i) if (N[i].id == id) return (int)i;
    return -1;
}
int selCount() const { int c = 0; for (const gs::Note& n : edS().notes) c += isSel(n.id) ? 1 : 0; return c; }
// the selection keeps only notes that still exist
void pruneSel()
{
    std::vector<uint32_t> keep;
    for (const gs::Note& n : edS().notes) if (isSel(n.id)) keep.push_back(n.id);
    std::sort(keep.begin(), keep.end());
    if (keep != sel_) { sel_.swap(keep); viewDirty_ = true; }
}
// No lead note (research notes 12d, user 2026-12-06, as scalaSeq / percSeq): the note controls change exactly the
// selected notes and show the first selected (earliest) note; nothing selected: they do nothing and show "-".
int firstSel() const
{
    const auto& N = edS().notes;
    for (size_t i = 0; i < N.size(); ++i) if (isSel(N[i].id)) return (int)i;
    return -1;
}
void selectAlone(uint32_t id) { sel_.clear(); if (id) sel_.push_back(id); viewDirty_ = true; }
// the notes on the page (start in [view start, view start + Steps/Page)), time order: their indices; at most 64
int pageNotes(int* idx) const
{
    const auto& N = edS().notes;
    const float a = (float)viewStart_, b = a + zoomF();
    int n = 0;
    for (size_t i = 0; i < N.size() && n < 64; ++i) if (N[i].start >= a - 1e-4f && N[i].start < b - 1e-4f) idx[n++] = (int)i;
    return n;
}
static int off96(const gs::Note& n) { return (int)std::lround((n.start - std::round(n.start)) * 96.0f); }

// an edit: a copy of the edited sequence. step = a new UNDO step (one per gesture, knob turn or action)
std::shared_ptr<gs::Seq> editCopy() const { return std::make_shared<gs::Seq>(edS()); }
void commit(std::shared_ptr<gs::Seq> s, bool step)
{
    if (step)
    {
        undo_.push_back(master_[edSeq_]);
        if (undo_.size() > 8) undo_.erase(undo_.begin());
    }
    giveIds(*s);
    s->uid = ++uidCounter_;
    pageUid_ = s->uid;   // our own change (not an outside one)
    lastKnob_ = -1;      // knobs(): a turn of the same knob after any other change is a new UNDO step
    {
        std::lock_guard<std::mutex> l(storeMutex_);
        master_[edSeq_] = s;
        publish();
    }
    viewDirty_ = true;
}
// the memory pool (all sequences together; the loader refuses more): does s fit in place of the edited sequence?
bool fits(const gs::Seq& s) { return fitsIn(s, edSeq_); }
// ... in place of bit k
bool fitsIn(const gs::Seq& s, int k)
{
    if ((uint64_t)storeUsed_.load(std::memory_order_relaxed) - master_[k]->used() + s.used() <= gs::kPool) return true;
    pageMsgMs_ = msNow();   // user: "Memory full: not pasted" in the status box for 3 s
    if (!pageMsg_.exchange(true)) textNotify(kSeqStatus);
    return false;
}

// ---- the knobs: scalaSeq style (user): each shows the first selected note's value; a turn changes every selected
// note by the difference ----
void echoNote()
{
    const auto& N = edS().notes;
    const int f = firstSel();
    if (selAny_.exchange(f >= 0) != (f >= 0))   // the "-" texts come and go
        for (int k : {(int)kNoteSel, (int)kDeg, (int)kMove, (int)kProb, (int)kNudge}) textNotify(k);
    if (f < 0) return;   // nothing selected: the knobs keep their values, the texts show "-"
    const gs::Note& n = N[(size_t)f];
    int idx[64];
    const int pn = pageNotes(idx);
    int k = 0;
    while (k < pn && idx[k] != f) ++k;
    if (k < pn) { echo(kNoteSel, (float)(k + 1)); noteSelPrev_ = k + 1; }   // not on the page: the knob keeps its value
    echo(kDeg, (float)n.key);
    echo(kMove, (float)std::max(1, std::min(64, (int)std::lround(n.start) - viewStart_ + 1)));
    echo(kProb, (float)std::lround(n.prob / 5.0f));
    echo(kNudge, (float)off96(n));
}
int lastKnob_ = -1;
void knobs()
{
    if (changed(kNoteSel))   // a note on the page alone; nothing selected: up = the first, down = the last (as scalaSeq)
    {
        const int iv = getInt(kNoteSel), prev = noteSelPrev_;
        noteSelPrev_ = iv;
        int idx[64];
        const int pn = pageNotes(idx);
        if (pn > 0)
        {
            const int k = firstSel() >= 0 ? std::max(0, std::min(pn - 1, iv - 1)) : (iv >= prev ? 0 : pn - 1);
            selectAlone(edS().notes[(size_t)idx[k]].id);
        }
        lastKnob_ = -1;
        echoNote();
    }
    for (int k : {(int)kDeg, (int)kMove, (int)kProb, (int)kNudge})
    {
        if (!changed(k)) continue;
        if (firstSel() < 0) continue;   // nothing selected: nothing changes
        knobEdit(k, getInt(k));
    }
    if (changed(kPage))
    {
        viewStart_ = std::max(0, std::min(edS().steps - 1, (getInt(kPage) - 1) * (int)zoomF()));
        viewDirty_ = true;
        echoNote();
    }
}
// the knob k at value iv: every selected note by the difference to the first selected note (one UNDO step while the
// same knob keeps turning)
void knobEdit(int k, int iv)
{
    const gs::Note f = edS().notes[(size_t)firstSel()];
    auto s = editCopy();
    const float steps = (float)s->steps;
    bool any = false;
    if (k == kMove)   // whole steps, each note keeps its offset (SNAP and FREE, user); stops at the ends (user)
    {
        float dSt = (float)(viewStart_ + iv - 1) - std::round(f.start), lo = 1e9f, hi = -1e9f;
        for (const gs::Note& n : s->notes) if (isSel(n.id)) { lo = std::min(lo, n.start); hi = std::max(hi, n.start); }
        dSt = std::max(std::ceil(-lo - 1e-4f), std::min(std::floor(steps - 1.0f / 96 - hi + 1e-4f), dSt));
        if (std::fabs(dSt) > 1e-6f) { for (gs::Note& n : s->notes) if (isSel(n.id)) { n.start += dSt; any = true; } gs::sortNotes(*s); }
    }
    else if (k == kNudge)   // 1/96 step; every note stays within half a step of its own step (all or nothing, no wrap)
    {
        const int d = iv - off96(f);
        bool ok = d != 0;
        for (const gs::Note& n : s->notes)
            if (ok && isSel(n.id))
            {
                const float st = n.start + d / 96.0f;
                ok = std::abs(off96(n) + d) <= 48 && st >= 0 && st <= steps - 1.0f / 96;
            }
        if (ok) { for (gs::Note& n : s->notes) if (isSel(n.id)) { n.start += d / 96.0f; any = true; } gs::sortNotes(*s); }
    }
    else if (k == kProb)   // 5 % per unit
    {
        const int d = iv * 5 - f.prob;
        if (d != 0) for (gs::Note& n : s->notes) if (isSel(n.id)) { n.prob = (uint8_t)std::max(0, std::min(100, n.prob + d)); any = true; }
    }
    else if (k == kDeg)   // rows (mapped keys): the key turned to, or the next mapped key in that direction; all or nothing
    {
        const int dir = iv > f.key ? 1 : -1;
        int key = iv;
        while (key >= 0 && key < 128 && keyRow_[key] < 0) key += dir;
        const int dr = (key >= 0 && key < 128 && keyRow_[f.key] >= 0) ? keyRow_[key] - keyRow_[f.key] : 0;
        bool ok = dr != 0;
        for (const gs::Note& n : s->notes)
            if (ok && isSel(n.id)) ok = keyRow_[n.key] >= 0 && keyRow_[n.key] + dr >= 0 && keyRow_[n.key] + dr < nRows_;
        if (ok) for (gs::Note& n : s->notes) if (isSel(n.id)) { n.key = (uint8_t)rowKey_[keyRow_[n.key] + dr]; any = true; }
    }
    if (!any) { echoNote(); return; }
    commit(s, k != lastKnob_);
    lastKnob_ = k;
    if (k == kDeg || k == kMove) keepVisible();
    echoNote();
}
// the first selected note stays on screen
void keepVisible()
{
    const int i = firstSel();
    if (i < 0) return;
    const gs::Note& n = edS().notes[(size_t)i];
    const int z = (int)zoomF();
    if (n.start < viewStart_ || n.start >= viewStart_ + z) { viewStart_ = std::max(0, (int)std::floor(n.start / z) * z); viewDirty_ = true; }
    const int r = rowOfKey(n.key);
    if (keyRow_[n.key] >= 0 && (r < 0 || r >= kRowsN))
        echo(kViewLow, (float)std::max(0, std::min(std::max(0, nRows_ - kRowsN), keyRow_[n.key] - kRowsN / 2)));
}

// ---- header and panel buttons (momentary: the plugin sets them back to off) ----
// a touch flips a button's value (the plugin's own writes do not count: echo / setDisp update lastSeen_)
bool btn(int i) { return changed(i); }
void seqButtons()
{
    if (btn(kAll)) { echo(kAll, 0); actAll(); }
    if (btn(kCopy)) { echo(kCopy, 0); actCopy(); }
    if (changed(kPaste)) { pasteArmed_ = getNormalised(kPaste) >= 0.5f; }   // lit while armed; a roll tap pastes
    if (btn(kDel)) { echo(kDel, 0); actDel(); }
    if (btn(kDup)) { echo(kDup, 0); actDup(); }
    if (btn(kPagePrev)) { echo(kPagePrev, 0); pageBy(-1); }
    if (btn(kPageNext)) { echo(kPageNext, 0); pageBy(1); }
    if (btn(kSeqCopy)) { echo(kSeqCopy, 0); std::lock_guard<std::mutex> l(g_gsClipMutex); g_gsSeqClip = master_[edSeq_]; }
    // PASTE and CLEAR are modes (user 2026-12-15): a touch switches one on (lit) and the other off, another touch ends
    // it; while one is on, a bit button (BITS page) puts the copy / an empty bit into its bit without a switch
    if (changed(kSeqPaste) && getBool(kSeqPaste)) echo(kSeqClear, 0);
    if (changed(kSeqClear) && getBool(kSeqClear)) echo(kSeqPaste, 0);
    // the flash goes out 1 s after it was set or first seen (also one that came back with a project)
    if (getInt(kBitFlash) != 0)
    {
        const double t = msNow();
        if (bitFlashMs_ < 0) bitFlashMs_ = t;
        else if (t - bitFlashMs_ >= 1000.0) { echo(kBitFlash, 0); bitFlashMs_ = -1; }
    }
    else bitFlashMs_ = -1;
    if (changed(kBitPick))
    {
        const int k = getInt(kBitPick) - 1;
        echo(kBitPick, 0);
        if (k >= 0 && k < gs::kSeqs) bitButton(k);
    }
}
// a bit button: in PASTE / CLEAR mode the bit gets the copy / an empty bit with its own Steps (user 2026-12-15); the
// edited bit as before (an UNDO step), any other bit without UNDO; the bit that REC / DUB records into is left alone.
// Otherwise the tap selects the bit as the Bit knob does (edited at once, playing from the next bar line).
void bitButton(int k)
{
    const bool paste = getBool(kSeqPaste), clear = getBool(kSeqClear);
    if (!paste && !clear)
    {
        setNormalised(kSequence, param(kSequence).toNormalised((float)(k + 1)));   // seen as a knob turn by both threads
        notify_[kSequence].store(true, std::memory_order_release);
        return;
    }
    if (recModeShown_.load(std::memory_order_relaxed) != 0 && engA_.load(std::memory_order_relaxed) == k) return;
    std::shared_ptr<gs::Seq> s;
    if (paste)
    {
        gs::SeqPtr c;
        { std::lock_guard<std::mutex> l(g_gsClipMutex); c = g_gsSeqClip; }
        if (!c) return;
        s = std::make_shared<gs::Seq>(*c);
        for (gs::Note& n : s->notes) n.id = 0;
        if (!fitsIn(*s, k)) return;
    }
    else
    {
        s = std::make_shared<gs::Seq>();
        s->steps = master_[k]->steps;
    }
    echo(kBitFlash, (float)(paste ? k + 1 : k + 1 + gs::kSeqs));   // the tile flashes (user 2026-12-16)
    bitFlashMs_ = msNow();
    if (k == edSeq_)
    {
        commit(s, true);
        sel_.clear();
        echoNote();
        stepsEchoReq_ = true;
        return;
    }
    giveIds(*s);
    s->uid = ++uidCounter_;
    std::lock_guard<std::mutex> l(storeMutex_);
    master_[k] = s;
    publish();
}
void pageBy(int d)
{
    const int z = (int)zoomF();
    const int vs = std::max(0, std::min(std::max(0, edS().steps - 1) / z * z, viewStart_ + d * z));
    if (vs != viewStart_) { viewStart_ = vs; viewDirty_ = true; }
}
void actAll()
{
    const auto& N = edS().notes;
    const bool all = !N.empty() && selCount() == (int)N.size();
    sel_.clear();
    if (!all) { for (const gs::Note& n : N) sel_.push_back(n.id); std::sort(sel_.begin(), sel_.end()); }
    viewDirty_ = true;
    echoNote();
}
// COPY, DEL, DUP: the selected notes; nothing selected: nothing (12d)
void actCopy()
{
    const gs::Seq& S = edS();
    gs::NoteClip c;
    for (const gs::Note& n : S.notes) if (isSel(n.id)) gs::clipNote(c, S, n);
    if (c.notes.empty()) return;
    float first = 1e9f;
    for (const gs::Note& n : c.notes) first = std::min(first, n.start);
    std::lock_guard<std::mutex> l(g_gsClipMutex);
    g_gsNoteClip = std::move(c);
    g_gsNoteClipOff = first - std::round(first);   // the offset from the nearest step (kept by a SNAP paste)
}
void actDel()
{
    if (selCount() == 0) return;
    auto s = editCopy();
    gs::removeNotes(*s, [&](const gs::Note& n) { return isSel(n.id); });
    sel_.clear();
    commit(s, true);
    echoNote();
}
void actDup()   // a copy of the selection right after its end (as scalaSeq)
{
    const gs::Seq& S = edS();
    gs::NoteClip c;
    float a = 1e9f, b = -1e9f;
    for (const gs::Note& n : S.notes)
        if (isSel(n.id)) { gs::clipNote(c, S, n); a = std::min(a, n.start); b = std::max(b, n.start + n.len); }
    if (c.notes.empty()) return;
    placeClip(c, b - a);
}
// pastes the clip dSt later; the pasted notes become the selection
void placeClip(const gs::NoteClip& c, float dSt)
{
    auto s = editCopy();
    std::vector<uint32_t> added;
    if (gs::pasteClip(*s, c, dSt, &added, nextId_) == 0 || !fits(*s)) return;
    commit(s, true);
    sel_ = added;
    std::sort(sel_.begin(), sel_.end());
    echoNote();
}
bool pasteAt(float pos, int key)
{
    gs::NoteClip c;
    float off;
    { std::lock_guard<std::mutex> l(g_gsClipMutex); c = g_gsNoteClip; off = g_gsNoteClipOff; }
    if (c.notes.empty()) return false;
    if (c.notes.size() == 1) c.notes[0].key = (uint8_t)key;   // one note: the tapped row (as scalaSeq)
    float first = 1e9f;
    for (const gs::Note& n : c.notes) first = std::min(first, n.start);
    const float at = snapOn() ? std::round(pos) + off : std::round(pos * 96.0f) / 96.0f;
    const size_t before = edS().notes.size();
    placeClip(c, std::max(0.0f, at) - first);
    return edS().notes.size() > before;
}

// ---- touch (as scalaSeq; tools SELECT / ERASE; no DRAW, user) ----
float tolPx() const { return std::min(kTolPx, kGW / zoomF() * 0.5f); }
float noteEndPx(const gs::Note& n) const { const float a = pxOfPos(n.start); return std::max(pxOfPos(n.start + n.len), a + 12); }
int noteNear(int row, float fx) const
{
    const auto& N = edS().notes;
    const float tol = tolPx();
    int best = -1;
    float bd = tol + 1;
    for (int i = (int)N.size() - 1; i >= 0; --i)
    {
        const gs::Note& n = N[(size_t)i];
        if (rowOfKey(n.key) != row) continue;
        const float a = pxOfPos(n.start), b = noteEndPx(n);
        const float d = fx < a ? a - fx : fx > b ? fx - b : 0;
        if ((d == 0 || d < tol) && d < bd) { bd = d; best = i; }
    }
    return best;
}
float rowMid(int r) const { return (rowY_[r] + rowY_[r + 1]) * 0.5f * kGH; }
void boxSelect()
{
    const float x0 = std::min(gBox_[0], gBox_[2]), x1 = std::max(gBox_[0], gBox_[2]);
    const float y0 = std::min(gBox_[1], gBox_[3]), y1 = std::max(gBox_[1], gBox_[3]);
    sel_.clear();
    for (const gs::Note& n : edS().notes)
    {
        const int r = rowOfKey(n.key);
        const float a = pxOfPos(n.start), b = pxOfPos(n.start + n.len);
        if (r >= 0 && r < kRowsN && rowMid(r) >= y0 && rowMid(r) <= y1 && a <= x1 && b >= x0 && b > 0 && a < kGW) sel_.push_back(n.id);
    }
    std::sort(sel_.begin(), sel_.end());
    viewDirty_ = true;
}
void pollTouch(int t)
{
    const int px = kTRollX + 2 * t;
    const float x = getNormalised(px), y = getNormalised(px + 1);
    if (x == tSeen_[2 * t] && y == tSeen_[2 * t + 1]) return;
    tSeen_[2 * t] = x; tSeen_[2 * t + 1] = y;
    STouch& tc = touch_[t];
    const bool rest = (x == 0.0f && y == 0.0f), half = (x == 0.0f || y == 0.0f);
    if (!tc.down)
    {
        if (rest || half) return;
        tc = STouch();
        tc.down = true; tc.x = tc.x0 = x; tc.y = tc.y0 = y; tc.t0 = msNow();
        if (t == 0 && tc.t0 - lastRollUpMs_ < kRepressMs) { tc.cancelled = true; return; }   // C9: a second finger
        onPress(t, tc);
        return;
    }
    if (rest)
    {
        tc.down = false;
        if (t == 0) lastRollUpMs_ = msNow();
        if (!tc.cancelled) onRelease(t, tc);
        return;
    }
    if (half || tc.cancelled) return;
    if (t == 0 && (std::fabs(x - tc.x) * kGW > kJumpPx || std::fabs(y - tc.y) * kGH > kJumpPx))
    {
        tc.cancelled = true;   // C9: two fingers in the pad: take the gesture back
        if (gBase_ && gMode_ != 0) { auto s = std::make_shared<gs::Seq>(*gBase_); commit(s, false); if (gStepped_ && !undo_.empty()) undo_.pop_back(); }
        gMode_ = 0; gBase_.reset();
        return;
    }
    tc.x = x; tc.y = y;
    onDrag(t, tc);
}
float rollX(const STouch& t, bool start = false) const { return padPx(start ? t.x0 : t.x, kGW); }
float rollYUp(const STouch& t, bool start = false) const { return padPx(start ? t.y0 : t.y, kGH); }
void onPress(int t, STouch& tc)
{
    if (t == 1) { gView0_ = viewStart_; gZoom0_ = (int)zoomF(); gAxis_ = 0; return; }
    if (t == 2) { gLow0_ = viewLow(); return; }
    const float fx = rollX(tc), pos = posOfPx(fx);
    const int row = rowAtY(rollYUp(tc) / kGH);
    const int key = viewLow() + row < nRows_ ? rowKey_[viewLow() + row] : -1;
    gStepped_ = false;
    if (pasteArmed_)
    {
        gMode_ = 0;
        if (key >= 0 && pasteAt(pos, key)) { pasteArmed_ = false; echo(kPaste, 0); }
        return;
    }
    gBase_ = master_[edSeq_];
    if (getInt(kTool) == 1)   // ERASE
    {
        gMode_ = 5; gEraseRow_ = row; gEraseX_ = fx;
        eraseSpan(row, fx, fx, tolPx(), true);
        return;
    }
    const int hit = noteNear(row, fx);
    if (hit >= 0)
    {
        const gs::Note& n = edS().notes[(size_t)hit];
        gMode_ = 2;
        gWasSel_ = isSel(n.id);
        gGroup_ = gWasSel_ && selCount() > 1;
        gHitId_ = n.id;
        gOrig_ = n;
        if (getInt(kPreview) == 1) previewNote(n);   // user: the touched note plays once with its gesture (SEQ PREVIEW)
        return;
    }
    gMode_ = 4;   // a box (a tap clears the selection)
    gBox_[0] = gBox_[2] = fx; gBox_[1] = gBox_[3] = rollYUp(tc);
}
void eraseSpan(int row, float x0, float x1, float tol, bool nearOnly)
{
    const float lo = std::min(x0, x1) - tol, hi = std::max(x0, x1) + tol;
    std::vector<uint32_t> gone;
    if (nearOnly) { const int i = noteNear(row, x0); if (i >= 0) gone.push_back(edS().notes[(size_t)i].id); }
    else
        for (const gs::Note& n : edS().notes)
            if (rowOfKey(n.key) == row && pxOfPos(n.start) <= hi && noteEndPx(n) >= lo) gone.push_back(n.id);
    if (gone.empty()) return;
    std::sort(gone.begin(), gone.end());
    auto s = editCopy();
    gs::removeNotes(*s, [&](const gs::Note& n) { return std::binary_search(gone.begin(), gone.end(), n.id); });
    commit(s, !gStepped_);
    gStepped_ = true;
    pruneSel();
    echoNote();
}
void onDrag(int t, STouch& tc)
{
    if (t == 1)   // the ruler: sideways = scroll, up / down = zoom (the step under the finger stays)
    {
        const float dx = (tc.x - tc.x0) * (kGW - 2), dyDown = -(tc.y - tc.y0) * (kRulerPadH - 2);
        if (gAxis_ == 0)
        {
            if (std::fabs(dx) < kDragPx && std::fabs(dyDown) < kDragPx) return;
            gAxis_ = std::fabs(dx) >= std::fabs(dyDown) ? 1 : 2;
        }
        if (gAxis_ == 1)
        {
            const float stepPx = kGW / gZoom0_;
            const int vs = std::max(0, std::min(edS().steps - 1, gView0_ - (int)std::lround(dx / stepPx)));
            if (vs != viewStart_) { viewStart_ = vs; viewDirty_ = true; }
        }
        else
        {
            const int z = std::max(1, std::min(gs::kMaxSteps, gZoom0_ + (int)std::lround(dyDown / kZoomPx)));
            if (z != (int)zoomF())
            {
                const float fx0 = padPx(tc.x0, kGW), anchor = gView0_ + fx0 / kGW * gZoom0_;
                echo(kZoom, (float)z);
                viewStart_ = std::max(0, std::min(edS().steps - 1, (int)std::lround(anchor - fx0 / kGW * z)));
                viewDirty_ = true;
            }
        }
        return;
    }
    if (t == 2)   // the labels: up / down = scroll the rows
    {
        const float dyDown = -(tc.y - tc.y0) * (kGH - 2);
        const int vl = std::max(0, std::min(std::max(0, nRows_ - kRowsN), gLow0_ + (int)std::lround(dyDown / (kGH / kRowsN))));
        if (vl != viewLow()) { echo(kViewLow, (float)vl); viewDirty_ = true; }
        return;
    }
    if (!tc.dragged)
    {
        const float dx = (tc.x - tc.x0) * (kGW - 2), dy = (tc.y - tc.y0) * (kGH - 2);
        if (std::fabs(dx) < kDragPx && std::fabs(dy) < kDragPx) return;
        tc.dragged = true;
    }
    if (gMode_ == 4) { gBox_[2] = rollX(tc); gBox_[3] = rollYUp(tc); boxSelect(); return; }
    if (gMode_ == 5) { const float fx = rollX(tc); eraseSpan(gEraseRow_, gEraseX_, fx, 0, false); gEraseX_ = fx; return; }
    if (gMode_ != 2 || !gBase_) return;
    // move: SNAP = whole steps (each note keeps its offset), FREE = 1/96 step; rows = mapped keys. Moves stop at the
    // sequence ends (user); notes may overlap (user). A group moves as a ghost: the touched note follows the finger,
    // the rest of the selection jumps on release (D13).
    const float d = (rollX(tc) - rollX(tc, true)) / kGW * zoomF();
    float dSt = snapOn() ? std::round(d) : std::round(d * 96.0f) / 96.0f;
    const int dr = rowAtY(rollYUp(tc) / kGH) - rowAtY(rollYUp(tc, true) / kGH);
    if (!moveFits(dSt, dr, gGroup_)) return;
    gDSt_ = dSt; gDRow_ = dr;
    auto s = std::make_shared<gs::Seq>(*gBase_);
    for (gs::Note& n : s->notes)
        if (n.id == gHitId_) { n.start = gOrig_.start + dSt; if (dr) n.key = (uint8_t)rowKey_[keyRow_[gOrig_.key] + dr]; }
    gs::sortNotes(*s);
    commit(s, !gStepped_);
    gStepped_ = true;
}
// can the moving notes go dSt steps and dr rows? (starts in [0, steps), keys mapped)
bool moveFits(float dSt, int dr, bool group) const
{
    const float steps = (float)gBase_->steps;
    for (const gs::Note& n : gBase_->notes)
    {
        if (!(group ? isSel(n.id) : n.id == gHitId_)) continue;
        const float st = n.start + dSt;
        if (st < 0 || st > steps - 1.0f / 96) return false;
        if (dr && (keyRow_[n.key] < 0 || keyRow_[n.key] + dr < 0 || keyRow_[n.key] + dr >= nRows_)) return false;
    }
    return true;
}
void onRelease(int t, STouch& tc)
{
    if (t != 0) return;
    if (gMode_ == 4)
    {
        if (!tc.dragged) sel_.clear();
        viewDirty_ = true;
    }
    if (gMode_ == 2 && !tc.dragged) setSel(gHitId_, !gWasSel_);   // a tap on a note: add it or take it out (SELECT)
    if (gMode_ == 2 && tc.dragged && gGroup_ && gBase_ && (gDSt_ != 0 || gDRow_ != 0))   // the selection follows
    {
        auto s = std::make_shared<gs::Seq>(*gBase_);
        for (gs::Note& n : s->notes)
            if (isSel(n.id)) { n.start += gDSt_; if (gDRow_) n.key = (uint8_t)rowKey_[keyRow_[n.key] + gDRow_]; }
        gs::sortNotes(*s);
        commit(s, !gStepped_);
    }
    gMode_ = 0; gGroup_ = false; gBase_.reset(); gDSt_ = 0; gDRow_ = 0;
    viewDirty_ = true;
    echoNote();
}

// ---- the preview (user: the touched note plays once with its whole gesture) ----
// The control thread fills a slot the audio thread does not use (as the store) and publishes it with a new count.
void previewNote(const gs::Note& n)
{
    const int pub = prevPub_.load(), use = prevUse_.load();
    int w = 0;
    while (w == pub || w == use) ++w;
    PrevSlot& p = prevSlots_[w];
    p.n = n;
    p.n.ev0 = 0;
    p.evs.assign(edS().evs.begin() + n.ev0, edS().evs.begin() + n.ev0 + n.evN);   // control thread: may allocate
    p.count = ++prevCount_;
    prevPub_.store(w);
}

// ---- drawing (writes only changed values; notifyPass reports them) ----
void bodyPieces(int base, float a, float b, bool show)
{
    const float ra = std::round(a);
    int len = show ? std::max(1, (int)std::lround(b) - (int)ra) : 0;
    float x = ra;
    for (int k = kPiecesN - 1; k >= 0; --k)
    {
        const int w = 1 << k;
        if (len >= w) { setDisp(base + k, xPark(x, true)); x += (float)w; len -= w; }
        else setDisp(base + k, 0.0f);
    }
}
int labSlot(int o, int c) const { return kOctLab0 + o * kOctCopies + c; }
void refreshView()
{
    const gs::Seq& S = edS();
    computeRows();
    const float z = zoomF(), v0 = (float)viewStart_, stepPx = kGW / z;
    const float rowPad = kGH + kPARKT;
    auto rowCentre = [&](int r) { return (rowY_[r] + rowY_[r + 1]) * 0.5f * kGH; };
    const int low = viewLow();
    // rows: lines, period lines (at each root row's lower edge), labels "octave.degree" (root bold)
    {
        int octUsed[kOctN] = {}, degUsed[32] = {};
        bool octB[kOctN] = {};
        std::vector<std::pair<int, float>> want;   // label parameter, value
        int per = 0;
        float perY[kPerN] = {1, 1, 1, 1};
        for (int r = 0; r < kRowsN; ++r)
        {
            if (low + r >= nRows_) break;
            const int key = rowKey_[low + r], d = keyDeg_[key] + 1, o = keyOct_[key] - kOctMin;
            const float y = padPos(rowCentre(r), 17, rowPad);
            const bool root = d == 1;
            if (root && per < kPerN) perY[per++] = padPos(rowY_[r] * kGH, 2, rowPad);
            if (o >= 0 && o < kOctN)
            {
                if (root && !octB[o]) { octB[o] = true; want.push_back({kOctLab0 + kOctN * kOctCopies + o, y}); }
                else if (!root && octUsed[o] < kOctCopies) want.push_back({labSlot(o, octUsed[o]++), y});
            }
            if (d >= 1 && d <= 31 && degUsed[d] < degCopies(d)) want.push_back({degLab0(d) + degUsed[d]++, y});
        }
        for (int i = kOctLab0; i < kLabEnd; ++i) labWant_[i - kOctLab0] = 1.0f;
        for (const auto& w : want) labWant_[w.first - kOctLab0] = w.second;
        for (int i = kOctLab0; i < kLabEnd; ++i) setDisp(i, labWant_[i - kOctLab0]);
        for (int i = 0; i <= kRowsN; ++i) setDisp(kRowLine0 + i, padPos(rowY_[i] * kGH, 1, rowPad));
        for (int i = 0; i < kPerN; ++i) setDisp(kPerLine0 + i, perY[i]);
    }
    // step lines, ruler numbers, the end line
    const float wide = kGW + kPARK;
    auto lineX = [&](float pos, float w) { const float f = (pos - v0) / z; return (f >= -1e-4f && f <= 1 + 1e-4f) ? padPos(f * kGW, w, wide) : 1.0f; };
    {
        int k = 0, lineEvery = 1;
        while (z / lineEvery > 64) lineEvery *= 2;   // user: above 64 steps on screen every 2nd / 4th / 8th ... step
        for (int m = (viewStart_ + lineEvery - 1) / lineEvery * lineEvery; m <= v0 + z + 1e-4f && k < kStepLinesN; m += lineEvery)
            setDisp(kStepLine0 + k++, lineX((float)m, 1));
        for (; k < kStepLinesN; ++k) setDisp(kStepLine0 + k, 1.0f);
        int every = 1;
        while (every * stepPx < 30 && every < 64) every *= 2;
        for (int m = 0; m < kNumsN; ++m)
        {
            const bool show = m >= viewStart_ && m < v0 + z - 1e-4f && m < S.steps && m % every == 0;
            setDisp(kNumX0 + m, xPark(pxOfPos((float)m) + 3, show));
        }
    }
    setDisp(kEndX, S.steps < v0 + z - 1e-4f ? lineX((float)S.steps, 3) : 1.0f);
    // notes: up to 64 on the page (user), drawing slots kept per note id (an edit changes one slot only)
    int shownIdx[kShownN], nShow = 0, more = 0;
    for (size_t i = 0; i < S.notes.size(); ++i)
    {
        const gs::Note& n = S.notes[i];
        const int r = rowOfKey(n.key);
        if (r < 0 || r >= kRowsN || std::min(kGW, pxOfPos(n.start + n.len)) <= 0 || std::max(0.0f, pxOfPos(n.start)) >= kGW) continue;
        if (nShow < kShownN) shownIdx[nShow++] = (int)i; else ++more;
    }
    int slotOf[kShownN];
    {
        bool taken[kShownN] = {};
        for (int k = 0; k < nShow; ++k)
        {
            slotOf[k] = -1;
            const uint32_t id = S.notes[(size_t)shownIdx[k]].id;
            for (int j = 0; j < kShownN; ++j) if (!taken[j] && slotUsed_[j] && slotId_[j] == id) { slotOf[k] = j; taken[j] = true; break; }
        }
        for (int k = 0; k < nShow; ++k)
        {
            if (slotOf[k] >= 0) continue;
            int best = -1;
            for (int j = 0; j < kShownN && best < 0; ++j) if (!taken[j] && !slotUsed_[j]) best = j;
            for (int j = 0; j < kShownN && best < 0; ++j) if (!taken[j]) best = j;
            slotOf[k] = best; taken[best] = true;
        }
        for (int j = 0; j < kShownN; ++j) slotUsed_[j] = false;
        for (int k = 0; k < nShow; ++k) { slotUsed_[slotOf[k]] = true; slotId_[slotOf[k]] = S.notes[(size_t)shownIdx[k]].id; }
    }
    int firstJ = -1;
    const int fi = firstSel();
    for (int k = 0; k < nShow; ++k)
    {
        const int i = shownIdx[k], j = slotOf[k];
        const gs::Note& n = S.notes[(size_t)i];
        const int r = rowOfKey(n.key);
        const float a = std::max(0.0f, pxOfPos(n.start)), b = std::min(kGW, pxOfPos(n.start + n.len));
        const bool startShown = n.start >= v0 - 1e-4f;
        const float y = padPos(rowCentre(r), kNoteH, kGH);
        // PROB brightness (user): 100 %; 70-95 %; 35-65 %; 0-30 %. The level sets park at the top (under the ruler).
        const int lv = n.prob >= 100 ? 0 : n.prob >= 70 ? 1 : n.prob >= 35 ? 2 : 3;
        const float yl = padPos(rowCentre(r), kNoteH, kGH + kPARKT);   // the pad runs from the ruler top to the roll bottom
        setDisp(kNoteY0 + j, y);
        for (int l = 0; l < kLevels; ++l) setDisp(kLvY0 + j * kLevels + l, l == lv ? yl : 1.0f);
        bodyPieces(kPieceX0 + j * kPiecesN, a, b, true);
        setDisp(kNotchX0 + j, xPark(a, startShown));
        setDisp(kMarkX0 + j, xPark(a - 4, isSel(n.id) && startShown));
        if (i == fi) firstJ = j;
    }
    for (int j = 0; j < kShownN; ++j)
    {
        if (slotUsed_[j]) continue;
        bodyPieces(kPieceX0 + j * kPiecesN, 0, 0, false);
        setDisp(kNotchX0 + j, 0.0f);
        setDisp(kMarkX0 + j, 0.0f);
    }
    if (firstJ >= 0)   // the first selected note again, teal, on top (12d)
    {
        const gs::Note& n = S.notes[(size_t)fi];
        const float a = std::max(0.0f, pxOfPos(n.start)), b = std::min(kGW, pxOfPos(n.start + n.len));
        setDisp(kFirstY, computed_[kNoteY0 + firstJ]);
        for (int l = 0; l < kLevels; ++l) setDisp(kFirstLvY0 + l, computed_[kLvY0 + firstJ * kLevels + l]);   // user: dims with PROB
        bodyPieces(kFirstPiece0, a, b, true);
        setDisp(kFirstNotchX, xPark(a, n.start >= v0 - 1e-4f));
    }
    else { bodyPieces(kFirstPiece0, 0, 0, false); setDisp(kFirstNotchX, 0.0f); for (int l = 0; l < kLevels; ++l) setDisp(kFirstLvY0 + l, 1.0f); }
    // the box corners (the press corner and the finger corner, arms pointing at each other)
    {
        const bool box = gMode_ == 4 && (gBox_[0] != gBox_[2] || gBox_[1] != gBox_[3]);
        for (int k = 0; k < 2; ++k)
        {
            const float x = gBox_[2 * k], yy = gBox_[2 * k + 1], ox = gBox_[2 - 2 * k], oy = gBox_[3 - 2 * k];
            const bool right = ox >= x, upw = oy >= yy;
            const int b = kBoxX0 + 4 * k;
            setDisp(b + 0, xPark(right ? x : x - kArmL, box));
            setDisp(b + 1, padPos(upw ? yy + kArmT * 0.5f : yy - kArmT * 0.5f, kArmT, kGH));
            setDisp(b + 2, xPark(right ? x : x - kArmT, box));
            setDisp(b + 3, padPos(upw ? yy + kArmL * 0.5f : yy - kArmL * 0.5f, kArmL, kGH));
        }
    }
    // texts: NOTE n/m (on the page, user), DEG, page n/m, SEL n, +N; ALL lit when every note is selected
    {
        const int nSel = selCount(), cnt = (int)S.notes.size();
        int pidx[64];
        const int pn = pageNotes(pidx);
        int pk = -1;
        for (int k = 0; k < pn; ++k) if (pidx[k] == fi) pk = k;
        const int pages = std::max(1, (S.steps + (int)z - 1) / (int)z), page = viewStart_ / (int)z + 1;
        std::string t[5] = {
            (pk >= 0 ? std::to_string(pk + 1) : std::string("-")) + "/" + std::to_string(pn),
            fi >= 0 ? keyLabText(S.notes[(size_t)fi].key) : "-",
            std::to_string(std::min(page, pages)) + "/" + std::to_string(pages),
            nSel > 0 ? "SEL " + std::to_string(nSel) : "",
            more > 0 ? "+" + std::to_string(more) : ""};
        {
            std::lock_guard<std::mutex> l(seqTextMutex_);
            for (int k = 0; k < 5; ++k) if (seqText_[k] != t[k]) { seqText_[k] = t[k]; textNotify(kNoteText + k); }
        }
        setDisp(kSelText, nSel > 0 ? 1.0f : 0.0f);
        setDisp(kMoreText, more > 0 ? 1.0f : 0.0f);
        if (getInt(kPage) != std::min(page, pages)) echo(kPage, (float)std::min(page, pages));
        setDisp(kAll, cnt > 0 && nSel == cnt ? 1.0f : 0.0f);
    }
}
std::string keyLabText(int key) { std::lock_guard<std::mutex> l(seqTextMutex_); return keyLab_[key]; }

// ---- once per control step ----
void seqPagePass()
{
    ctlMs_ += kTickMs;
    if (seqBaseReq_.exchange(false))   // the first pass or a load: the values are a baseline, not touches
    {
        for (int i = kNoteSel; i <= kSeqClear; ++i) lastSeen_[i] = getNormalised(i);
        pasteArmed_ = false;
        if (getNormalised(kPaste) != 0.0f) echo(kPaste, 0);
        if (getNormalised(kBitPick) != 0.0f) echo(kBitPick, 0);   // the PASTE / CLEAR modes come back as saved (user 2026-12-15)
        lastSeen_[kBitPick] = getNormalised(kBitPick);
        viewDirty_ = true;
    }
    if (edSeq_ != pageSeq_ || edS().uid != pageUid_)   // another sequence, or a change from outside (DUB, UNDO, Steps, load)
    {
        if (edSeq_ != pageSeq_) { pageSeq_ = edSeq_; sel_.clear(); }
        pageUid_ = edS().uid;
        pruneSel();
        lastKnob_ = -1;
        if (gMode_ != 0)   // a gesture on the roll ends here (its base is gone); the finger's next moves do nothing
        {
            gMode_ = 0; gGroup_ = false; gBase_.reset();
            touch_[0].cancelled = true;
        }
        viewDirty_ = true;
        echoNote();
    }
    if (pageMsg_.load() && msNow() - pageMsgMs_ > 3000) { pageMsg_.store(false); textNotify(kSeqStatus); }
    knobs();
    seqButtons();
    for (int t = 0; t < 3; ++t) pollTouch(t);
    if (changed(kZoom) || changed(kViewLow) || changed(kSnap) || changed(kTool)) viewDirty_ = true;
    if (viewDirty_) { viewDirty_ = false; refreshView(); }
    // the playhead (the audio thread's loop position) and the REC / DUB looks
    {
        const float lp = playLp_.load(std::memory_order_relaxed);
        const float f = (lp - (float)viewStart_) / zoomF();
        // review GS-2 (user 2026-12-18): at most 15 updates a second (the measured G2 cost of a moving XYPad over a big
        // page); parking (off view, stopped) goes out at once
        const float px = lp >= 0 && f >= 0 && f <= 1 ? padPos(f * kGW, 2, kGW + kPARK) : 1.0f;
        if (px == 1.0f || msNow() - playXMs_ >= kPlayMs) { if (px != getNormalised(kPlayX)) playXMs_ = msNow(); setDisp(kPlayX, px); }
        const int rm = recModeShown_.load(std::memory_order_relaxed), ar = armedShown_.load(std::memory_order_relaxed);
        setDisp(kRecLook, rm == gs::kRec ? 1.0f : 0.0f);   // recording: full colour (user)
        setDisp(kDubLook, rm == gs::kDub ? 1.0f : 0.0f);
        setDisp(kRecDim, rm != gs::kRec && ar == gs::kRec ? 1.0f : 0.0f);   // armed: about 40 % (user)
        setDisp(kDubDim, rm != gs::kDub && ar == gs::kDub ? 1.0f : 0.0f);
        setDisp(kStatusBox, statusCode_.load(std::memory_order_relaxed) != 0 || pageMsg_.load() ? 1.0f : 0.0f);
        setDisp(kBitCur, param(kBitCur).toNormalised((float)engA_.load(std::memory_order_relaxed)));   // BITS page
        setDisp(kBitWait, param(kBitWait).toNormalised((float)bitWaitA_.load(std::memory_order_relaxed)));
    }
}
