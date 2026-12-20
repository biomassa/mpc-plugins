// td_control.inc - tempoDrift's control thread (included in the class body of TempoDrift.cpp).
//
// Every 10 ms: state hand-over, the MARKS / CURVE editing (touch, knobs, buttons), the DRIFT mirrors, the tempo send
// (paramBridge tempo_set, the no-undo path, through the send gate), the screen (columns, markers, texts, playhead)
// and at most kMaxNotify screen reports (round robin, as gestureSeq / driftMod: each report costs the MPC audio thread,
// too many make audible clicks). paramBridge is called only from here (never from the audio thread).

public:
    // the tests drive the control thread themselves
    void ctlTick(int tick)
    {
        if (!pbTried_) { pbTried_ = true; pb_ = pb_load(); statusDirty_ = true; }
        applyStaged();
        relPass();
        basePass(tick);
        marksUi();
        curveUi();
        driftUi();
        sendPass();
        displayPass(tick);
        notifyPass();
#ifdef TD_DIAG
        diagPass();
#endif
    }
    void testSetBridge(const PbApi* api) { testMode_.store(true); pb_ = api; pbTried_ = true; statusDirty_ = true; }

private:
    static constexpr int kTempoApi = 4;                      // PbApi version with tempo_get / tempo_set
    static constexpr float kTW = 1190.0f, kTH = 374.0f;      // timeline (skin: 70 58 1190 374, under the 40 px header)
    static constexpr float kPadM = 16.0f, kHit = 40.0f, kDragPx = 8.0f;   // as driftMod's envelope canvas
    static constexpr int kNewShape = tde::kLin;               // a new mark's SHAPE (user round 11)

    const PbApi* pb_ = nullptr;
    bool pbTried_ = false;
    std::atomic<bool> testMode_{false};

    static double nowSec()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void ctlLoop()
    {
        int tick = 0;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(kTickMs));
            if (testMode_.load()) continue;
            ctlTick(++tick);
        }
    }

    // ---- screen reports: only changes, at most kMaxNotify per tick, round robin ----
    float lastSeen_[kNumParams];
    std::atomic<bool> notify_[kNumParams] = {};
    int notifyCursor_ = 0;
    void echo(int i, float plain)
    {
        const float n = param(i).toNormalised(plain);
        if (getNormalised(i) != n) setNormalised(i, n);
        lastSeen_[i] = getNormalised(i);
        notify_[i].store(true, std::memory_order_release);
    }
    void echoNorm(int i, float n)
    {
        if (getNormalised(i) != n) setNormalised(i, n);
        lastSeen_[i] = getNormalised(i);
        notify_[i].store(true, std::memory_order_release);
    }
    void setDisp(int i, float plain)   // a display value: only when it changes
    {
        const float n = param(i).toNormalised(plain);
        if (getNormalised(i) == n && lastSeen_[i] == n) return;
        echo(i, plain);
    }
    void setDispN(int i, float n) { if (getNormalised(i) == n && lastSeen_[i] == n) return; echoNorm(i, n); }
    void textNotify(int i) { notify_[i].store(true, std::memory_order_release); }
    bool changed(int i) { const float v = getNormalised(i); if (v == lastSeen_[i]) return false; lastSeen_[i] = v; return true; }
    // columns near the last edit are reported first (user round 12), within the same kMaxNotify cap
    int prioLo_ = -1, prioHi_ = -1;
    void notifyPass()
    {
        int sent = 0;
        if (prioLo_ >= 0)
        {
            for (int c = prioLo_; c <= prioHi_ && sent < kMaxNotify; ++c)
                for (int base : {up(uMCol0), up(uMLo0), up(uCCol0), up(uCLo0)})
                    if (sent < kMaxNotify && notify_[base + c].load(std::memory_order_relaxed) && notify_[base + c].exchange(false, std::memory_order_acquire)) { notifyHostParameterChanged(base + c); ++sent; }
            if (sent < kMaxNotify) prioLo_ = prioHi_ = -1;   // all near columns reported
        }
        int i = notifyCursor_ % kNumParams;
        for (int k = 0; k < kNumParams && sent < kMaxNotify; ++k, i = (i + 1) % kNumParams)
            if (notify_[i].load(std::memory_order_relaxed) && notify_[i].exchange(false, std::memory_order_acquire)) { notifyHostParameterChanged(i); ++sent; }   // review TD-11
        notifyCursor_ = i;
    }
    void prioritise(int c0, int c1)
    {
        c0 = std::max(0, std::min(kCols - 1, c0)); c1 = std::max(0, std::min(kCols - 1, c1));
        if (c0 > c1) std::swap(c0, c1);
        prioLo_ = prioLo_ < 0 ? c0 : std::min(prioLo_, c0);
        prioHi_ = std::max(prioHi_, c1);
    }

    // ---- data, staged state ----
    std::mutex dataM_;   // marksStore_, curveStore_, staged copies (state save / load)
    tde::Marks stagedMarks_;
    std::array<float, tde::kMaxCurve> stagedCurve_;
    bool stagedV1_ = false;
    std::array<float, 128> stagedBases_;
    std::atomic<bool> staged_{false};
    void applyStaged()
    {
        if (!staged_.exchange(false, std::memory_order_acquire)) return;
        if (stagedV1_) echo(kRel, 0.0f);   // a project from before RELATIVE: ABSOLUTE (its values are BPM)
        { std::lock_guard<std::mutex> l(dataM_); for (int k = 0; k < kSeqs; ++k) bases_[k] = stagedBases_[(size_t)k]; }   // review TD-15
        curSeq_ = -2;   // take the current sequence again
        const bool r = rel();
        {
            std::lock_guard<std::mutex> l(dataM_);
            marksStore_ = stagedMarks_;
            for (int i = 0; i < marksStore_.n; ++i) marksStore_.m[i].bpm = tde::clampUnit(r, marksStore_.m[i].bpm);
            std::memcpy(curveStore_, stagedCurve_.data(), sizeof curveStore_);
            for (float& v : curveStore_) if (tde::drawn(v)) v = tde::clampUnit(r, v);
        }
        mirrorsAll();
        relData_.store(r, std::memory_order_release);
        storeRel_ = r;   // review TD-8: the loaded data's unit goes out with it
        publish();
        echo(up(uSel), marksStore_.n > 0 ? 1.0f : 0.0f);
        shownSel_ = -1;
        marksDirty_ = curveDirty_ = true;
    }

    // ---- texts (under textM_; formatValue reads them) ----
    mutable std::mutex textM_;
    std::string countText_, selText_, tempoText_, statusText_, targetText_, axisText_[kAxis];
    bool statusDirty_ = true;
    void setText(std::string& s, const std::string& v, int idx)
    {
        bool ch;
        { std::lock_guard<std::mutex> l(textM_); ch = s != v; if (ch) s = v; }
        if (ch) textNotify(idx);
    }

    // ---- geometry helpers ----
    double barBeats() const { const double b = barBeats_.load(std::memory_order_relaxed); return b > 0.0 ? b : 4.0; }
    double loopBeats() const { return std::max(1, std::min(16, getInt(kLength))) * barBeats(); }
    int loopPos() const { return (int)std::lround(loopBeats() * tde::kPosPerBeat); }
    int snapUnit() const
    {
        switch (getInt(kSnap))
        {
            case 0: return 1;                                                  // Off: 1/96 note
            case 1: return tde::kPosPerBeat / 4;                               // 1/16
            case 2: return tde::kPosPerBeat / 2;                               // 1/8
            case 3: return tde::kPosPerBeat;                                   // 1/4
            default: return std::max(1, (int)std::lround(barBeats() * tde::kPosPerBeat));   // bar
        }
    }
    // the timeline works in the active unit (BPM, or % of BASE in RELATIVE)
    float viewLow() const { return get(rel() ? kViewLowR : kViewLow); }
    float viewHigh() const { const float h = get(rel() ? kViewHighR : kViewHigh); return h > viewLow() + 0.01f ? h : viewLow() + 0.01f; }
    float levelOf(float bpm) const { return std::max(0.0f, std::min(1.0f, (bpm - viewLow()) / (viewHigh() - viewLow()))); }
    float bpmOfLevel(float y) const { return tde::clampUnit(rel(), viewLow() + (viewHigh() - viewLow()) * std::max(0.0f, std::min(1.0f, y))); }
    std::string unitText(float u) const { return rel() ? relText(u) : bpmText(u); }

    // ===== BASE per MPC sequence (user 2026-12-12) ===================================================================
    // One BASE per MPC sequence (128 slots), saved with the project. A sequence's BASE is taken once: when the MPC first
    // has it as the current sequence, tempoDrift reads its stored tempo (paramBridge seq_tempo) before it sends anything
    // to it. LEARN TEMPO (only while stopped) takes the current sequence's tempo again. Without paramBridge API 5 there is
    // one BASE, taken from the MPC tempo on the first stopped pass.
    static constexpr int kSeqs = 128;
    float bases_[kSeqs];
    int curSeq_ = -2;   // -2 = not read yet, -1 = not known (no paramBridge API 5)
    double stopFirstUntil_ = 0.0;
    bool seqApi() const { return pb_ && pb_->version >= 5 && pb_->seq_current && pb_->seq_tempo; }
    float readSeqTempo(int k) const
    {
        float t = 0.0f;
        if (seqApi() && k >= 0 && pb_->seq_tempo(k, &t) == 0 && t > 0.0f) return tde::clampBpm(t);
        return tde::clampBpm(bpmNow_.load(std::memory_order_relaxed));
    }
    // review TD-4 (user 2026-12-19): the current sequence is read every 10 ms while the MPC plays (as before: a sequence
    // change takes effect within one tick), every 100 ms while stopped, never in OFF (and at a project load, a mode change
    // and LEARN TEMPO); review TD-6 (user 2026-12-19): a sequence that tempoDrift sent a tempo to gets its BASE
    // back when the MPC leaves it (paramBridge API 7 seq_tempo_set)
    static constexpr int kSeqPollTicks = 10;
    int seqNow_ = -1, modeSeen_ = -1, sentTo_ = -1;
    void setBase(int slot, float v) { std::lock_guard<std::mutex> l(dataM_); bases_[slot] = v; }   // review TD-15
    void basePass(int tick)
    {
        const int mode = getInt(kMode);
        const bool modeChanged = mode != modeSeen_;
        modeSeen_ = mode;
        const bool learn = changed(kLearnT) && getBool(kLearnT);
        if (!seqApi()) seqNow_ = -1;
        else if (curSeq_ == -2 || learn || modeChanged
                 || (mode != tde::kOff && (playing_.load(std::memory_order_relaxed) || tick % kSeqPollTicks == 0))) seqNow_ = pb_->seq_current();
        const int k = seqNow_;
        const int slot = k >= 0 && k < kSeqs ? k : 0;   // no API 5: slot 0 is the one BASE
        if (k != curSeq_)
        {
            // TD-6: the MPC left sequence curSeq_ while tempoDrift sent to it: its stored tempo goes back to its BASE
            if (curSeq_ >= 0 && curSeq_ < kSeqs && sentTo_ == curSeq_ && bases_[curSeq_] > 0.0f && pb_ && pb_->version >= 7 && pb_->seq_tempo_set)
                pb_->seq_tempo_set(curSeq_, bases_[curSeq_]);
            sentTo_ = -1;
            curSeq_ = k;
            gate_.any = false;   // review TD-2: the MPC plays another sequence (its own stored tempo): the wanted tempo goes out again
            if (bases_[slot] <= 0.0f && (k >= 0 || !playing_.load(std::memory_order_relaxed))) setBase(slot, readSeqTempo(k));
            marksDirty_ = true;
        }
        if (bases_[slot] <= 0.0f && !playing_.load(std::memory_order_relaxed)) setBase(slot, readSeqTempo(k));
        if (bases_[slot] > 0.0f) base_.store(bases_[slot], std::memory_order_relaxed);
        // LEARN TEMPO: only while stopped; while playing the button shows STOP FIRST for 1.5 s
        const double now = nowSec();
        if (learn)
        {
            echo(kLearnT, 0.0f);
            if (playing_.load(std::memory_order_relaxed)) { stopFirstUntil_ = now + 1.5; setDisp(kLearnState, 1.0f); }
            else { setBase(slot, readSeqTempo(k)); base_.store(bases_[slot], std::memory_order_relaxed); marksDirty_ = true; }
        }
        if (getInt(kLearnState) == 1 && now >= stopFirstUntil_) setDisp(kLearnState, 0.0f);
    }

    // ===== RELATIVE (user 2026-12-12): the switch converts all values through BASE; the mirrors show the active ones ==
    void convertTo(bool toRel)
    {
        const float base = std::max(1.0f, base_.load(std::memory_order_relaxed));
        auto conv = [&](float v) { return toRel ? tde::clampRel((v / base - 1.0f) * 100.0f) : tde::clampBpm(base * (1.0f + v / 100.0f)); };
        for (int k = 0; k < 7; ++k)
        {
            const MirrorDef& d = mirrors()[k];
            const int from = toRel ? d.a : d.r, to = toRel ? d.r : d.a;
            float v;
            if (d.m == kMDepth) v = toRel ? std::min(tde::kRelDepthHi, get(from) / base * 100.0f) : std::min(100.0f, base * get(from) / 100.0f);
            else v = conv(get(from));
            echo(to, v);
        }
        // review TD-8: marks and curve are converted together and published once, with their new unit
        {
            std::lock_guard<std::mutex> l(dataM_);
            for (int i = 0; i < marksStore_.n; ++i) marksStore_.m[i].bpm = conv(marksStore_.m[i].bpm);
            for (float& v : curveStore_) if (tde::drawn(v)) v = conv(v);
        }
        storeRel_ = toRel;
        publish();
        marksDirty_ = curveDirty_ = true;
        relData_.store(toRel, std::memory_order_release);   // the knob values' unit (the DRIFT / MACRO parameters)
    }
    void mirrorsAll()
    {
        const bool r = rel();
        for (int k = 0; k < 7; ++k) { const MirrorDef& d = mirrors()[k]; echoNorm(d.m, getNormalised(r ? d.r : d.a)); }
        shownSel_ = -1;
        marksDirty_ = curveDirty_ = gridDirty_ = driftDirty_ = true;
    }
    bool relInit_ = false;
    void relPass()
    {
        if (!relInit_)   // the first pass: the mirrors and the switch take the real values (their defaults are no touch)
        {
            relInit_ = true;
            echo(kRelM, (float)getInt(kRel));
            mirrorsAll();
            relData_.store(rel(), std::memory_order_release);
            if (storeRel_ != rel()) { storeRel_ = rel(); publish(); }   // review TD-8: the data's unit
            return;
        }
        // the SETUP switch: a touch converts the values through BASE; a project load (kRel restored) does not
        if (changed(kRelM) && getInt(kRelM) != getInt(kRel))
        {
            const bool want = getInt(kRelM) == 1;
            echo(kRel, want ? 1.0f : 0.0f);
            convertTo(want);
            mirrorsAll();
        }
        else if (getInt(kRelM) != getInt(kRel))
        {
            echo(kRelM, (float)getInt(kRel)); relData_.store(rel(), std::memory_order_release); mirrorsAll();
            if (storeRel_ != rel()) { storeRel_ = rel(); publish(); }   // review TD-8: a restored switch: the data's unit
        }
        const bool r = rel();
        for (int k = 0; k < 7; ++k)
        {
            const MirrorDef& d = mirrors()[k];
            const int act = r ? d.r : d.a;
            bool moved = false;
            if (changed(d.m)) { echoNorm(act, getNormalised(d.m)); moved = true; }
            else if (getNormalised(d.m) != getNormalised(act)) { echoNorm(d.m, getNormalised(act)); moved = true; }   // automation
            if (!moved) continue;
            if (d.m == kMViewLow || d.m == kMViewHigh) gridDirty_ = true;
            if (d.m == kMCentre || d.m == kMDepth) driftDirty_ = true;
        }
    }
    // a touch pad value (0..1 over the timeline + kPadM on each side) -> timeline pixels (y from the bottom)
    static float padX(float t) { return std::max(0.0f, std::min(kTW, t * (kTW + 2 * kPadM) - kPadM)); }
    static float padY(float t) { return std::max(0.0f, std::min(kTH, t * (kTH + 2 * kPadM) - kPadM)); }

    // ===== MARKS ====================================================================================================
    int shownSel_ = -1;
    bool marksDirty_ = true, curveDirty_ = true, gridDirty_ = true;
    struct Touch { float x = 0, y = 0; bool down = false, moved = false; float sx = 0, sy = 0; int target = -1; int lastIdx = -1; };
    Touch mt_, ct_;
    bool dragShown_ = false, linesPending_ = false;   // review C-2 audit (T Drag)

    tde::Marks marks() { std::lock_guard<std::mutex> l(dataM_); return marksStore_; }
    void setMarks(const tde::Marks& m)
    {
        const int s = sel();
        if (s >= 1 && s <= m.n)
        {
            const int lp = loopPos();
            const int a = s >= 2 ? m.m[s - 2].pos : 0, b = s < m.n ? m.m[s].pos : lp;
            prioritise(a * kCols / std::max(1, lp) - 1, b * kCols / std::max(1, lp) + 1);
        }
        { std::lock_guard<std::mutex> l(dataM_); marksStore_ = m; }
        publish();
        marksDirty_ = true;
    }
    int sel() const { return getInt(up(uSel)); }   // 0 = none, 1..n
    void select(int s) { echo(up(uSel), (float)s); }
    void mirrorsFromSel()
    {
        const tde::Marks m = marks();
        const int s = sel();
        if (s >= 1 && s <= m.n)
        {
            const tde::Mark& k = m.m[s - 1];
            echoNorm(up(uMarkBpm), markNormOf(k.bpm));
            echo(up(uMarkShape), (float)k.shape);
            echo(up(uMarkPos), (float)k.pos);
        }
        lastSeen_[up(uMarkBpm)] = markPrev_ = getNormalised(up(uMarkBpm));
        lastSeen_[up(uMarkShape)] = getNormalised(up(uMarkShape));
        lastSeen_[up(uMarkPos)] = posPrev_ = getNormalised(up(uMarkPos));
        marksDirty_ = true;
    }
    // the free range of mark i (between its neighbours; positions are unique and keep their order)
    void posRange(const tde::Marks& m, int i, int* lo, int* hi) const
    {
        *lo = i > 0 ? m.m[i - 1].pos + 1 : 0;
        *hi = i + 1 < m.n ? m.m[i + 1].pos - 1 : loopPos() - 1;
    }
    int snapped(int pos) const { const int u = snapUnit(); return (int)std::lround((double)pos / u) * u; }
    int clampPos(const tde::Marks& m, int i, int pos) const
    {
        int lo, hi;
        posRange(m, i, &lo, &hi);
        const int u = snapUnit();
        int p = snapped(pos);
        if (p < lo) p = ((lo + u - 1) / u) * u;   // the next grid position inside the range
        if (p > hi) p = (hi / u) * u;
        if (p < lo || p > hi) p = std::max(lo, std::min(hi, pos));   // no grid position free: the nearest free one
        return p;
    }
    // MARK value knob (user 2026-12-12). MEASURED on the MPC: one Q-Link click moves the knob by 1/128 of its range and
    // lands on the 1/128 grid. A value on that grid is read as clicks: each click moves the mark by 0.1 (BPM or %), by 1
    // when the clicks come less than 60 ms apart; the knob then shows the new value. Any other value (a touch) is taken
    // as it is.
    double lastClick_ = -1.0;
    float markKnob(float cur)
    {
        const float prev = markPrev_, v = getNormalised(up(uMarkBpm));
        markPrev_ = v;
        const float g = v * 128.0f;
        if (std::fabs(g - std::round(g)) > 1e-3f || v == prev) return tde::clampUnit(rel(), markUnitOf(v));
        const double now = nowSec();
        const bool fast = lastClick_ >= 0.0 && now - lastClick_ < 0.060;
        lastClick_ = now;
        const int n = std::max(1, (int)std::lround(std::fabs(v - prev) * 128.0f));
        const float step = (fast ? 1.0f : 0.1f) * (float)n * (v > prev ? 1.0f : -1.0f);
        const float out = tde::clampUnit(rel(), std::round((cur + step) * 10.0f) / 10.0f);
        echoNorm(up(uMarkBpm), markNormOf(out));
        markPrev_ = lastSeen_[up(uMarkBpm)] = getNormalised(up(uMarkBpm));
        return out;
    }
    float markPrev_ = -1.0f;
    // POSITION knob (user 2026-12-13, as the MSEG editors): a click (read as for the MARK knob) moves the mark 1/96
    // note, 1/16 note when the clicks come less than 60 ms apart; with SNAP on, the mark stops on each grid line it
    // passes. A touch value is taken (snapped). The mark stays between its neighbours; the knob shows its place.
    double lastPosClick_ = -1.0;
    float posPrev_ = -1.0f;
    int posKnob(const tde::Marks& m, int i, int cur)
    {
        const float prev = posPrev_, v = getNormalised(up(uMarkPos));
        posPrev_ = v;
        const float g = v * 128.0f;
        if (std::fabs(g - std::round(g)) > 1e-3f || v == prev || prev < 0.0f) return clampPos(m, i, getInt(up(uMarkPos)));
        const double now = nowSec();
        const bool fast = lastPosClick_ >= 0.0 && now - lastPosClick_ < 0.060;
        lastPosClick_ = now;
        const int n = std::max(1, (int)std::lround(std::fabs(v - prev) * 128.0f));
        const int dir = v > prev ? 1 : -1;
        int want = cur + (fast ? tde::kPosPerBeat / 4 : 1) * n * dir;
        const int u = snapUnit();
        if (getInt(kSnap) != 0 && u > 1)   // the next grid line in the direction of the turn stops the mark
        {
            const int gl = dir > 0 ? (cur / u + 1) * u : ((cur + u - 1) / u - 1) * u;
            if (dir > 0 ? want > gl : want < gl) want = gl;
        }
        int lo, hi;
        posRange(m, i, &lo, &hi);
        return lo > hi ? cur : std::max(lo, std::min(hi, want));
    }
    void marksUi()
    {
        const int s = sel();
        if (s != shownSel_) { shownSel_ = s; mirrorsFromSel(); }
        tde::Marks m = marks();
        if (s >= 1 && s <= m.n)
        {
            tde::Mark& k = m.m[s - 1];
            bool edit = false;
            if (changed(up(uMarkBpm))) { k.bpm = markKnob(k.bpm); edit = true; }
            if (changed(up(uMarkShape))) { k.shape = std::max(0, std::min(tde::kMarkShapes - 1, getInt(up(uMarkShape)))); edit = true; }
            if (changed(up(uMarkPos)))
            {
                k.pos = posKnob(m, s - 1, k.pos);
                echo(up(uMarkPos), (float)k.pos);
                posPrev_ = lastSeen_[up(uMarkPos)] = getNormalised(up(uMarkPos));
                edit = true;
            }
            if (edit) setMarks(m);
        }
        if (changed(up(uDelete)) && getBool(up(uDelete)))
        {
            echo(up(uDelete), 0.0f);
            if (s >= 1 && s <= m.n)
            {
                for (int i = s - 1; i < m.n - 1; ++i) m.m[i] = m.m[i + 1];
                --m.n;
                setMarks(m);
                select(std::min(s, m.n) > 0 ? std::max(1, s - 1) : 0);
                shownSel_ = -1;   // review TD-3: the MARK knobs show the mark now selected (also when the number stays 1)
            }
        }
        if (changed(up(uClear)) && getBool(up(uClear)))
        {
            echo(up(uClear), 0.0f);
            // CLEAR leaves the starting mark: 1.1.1 at 0 % (RELATIVE) or the MPC tempo now (ABSOLUTE) (user 2026-12-12)
            m.n = 1;
            m.m[0] = {0, rel() ? 0.0f : tde::clampBpm(bpmNow_.load(std::memory_order_relaxed)), tde::kLin};
            setMarks(m);
            select(0);
        }
        marksTouch();
        if (changed(kLength) || changed(kSnap) || changed(kViewLow) || changed(kViewHigh)) gridDirty_ = true;
    }
    // tap = select a mark (within kHit px) or add one; drag = move it (time and tempo)
    void marksTouch()
    {
        const float tx = getNormalised(up(uMTouchX)), ty = getNormalised(up(uMTouchY));
        if (tx == mt_.x && ty == mt_.y) return;
        mt_.x = tx; mt_.y = ty;
        const bool rest = tx == 0.0f && ty == 0.0f, both = tx != 0.0f && ty != 0.0f;   // one axis at 0 = the lift has begun
        bool pressed = false;
        if (!mt_.down && both) { mt_.down = true; pressed = true; }
        else if (mt_.down && rest) { mt_.down = false; mt_.target = -1; return; }
        else if (!(mt_.down && both)) return;
        const float px = padX(tx), py = padY(ty);
        tde::Marks m = marks();
        const int lp = loopPos();
        if (pressed)
        {
            mt_.sx = px; mt_.sy = py; mt_.moved = false; mt_.target = -1;
            int best = -1; float bd = 1e9f;
            for (int k = 0; k < m.n; ++k)
            {
                const float mx = std::min(1.0f, (float)m.m[k].pos / lp) * kTW, my = levelOf(m.m[k].bpm) * kTH;
                const float d = std::hypot(px - mx, py - my);
                if (d < bd) { bd = d; best = k; }
            }
            if (best >= 0 && bd <= kHit) { mt_.target = best; select(best + 1); return; }
            if (m.n >= kMarksMax) return;
            const int pos = std::max(0, std::min(lp - 1, snapped((int)std::lround(px / kTW * lp))));
            for (int k = 0; k < m.n; ++k) if (m.m[k].pos == pos) { mt_.target = k; select(k + 1); return; }   // taken: select it
            float bpm = 0.0f;
            if (!tde::marksAt(m, (double)pos / tde::kPosPerBeat, loopBeats(), &bpm)) bpm = bpmOfLevel(py / kTH);
            int at = 0;
            while (at < m.n && m.m[at].pos < pos) ++at;
            for (int k = m.n; k > at; --k) m.m[k] = m.m[k - 1];
            m.m[at].pos = pos; m.m[at].bpm = tde::clampUnit(rel(), bpm); m.m[at].shape = kNewShape;
            ++m.n;
            setMarks(m);
            mt_.target = at;
            select(at + 1);
            shownSel_ = -1;
            return;
        }
        if (std::hypot(px - mt_.sx, py - mt_.sy) > kDragPx) mt_.moved = true;
        const int k = mt_.target;
        if (k < 0 || k >= m.n || !mt_.moved) return;
        m.m[k].pos = clampPos(m, k, (int)std::lround(px / kTW * lp));
        m.m[k].bpm = bpmOfLevel(py / kTH);
        setMarks(m);
        shownSel_ = -1;   // the mirrors follow
    }

    // ===== CURVE ====================================================================================================
    int curvePts() const { return tde::curveCount(loopBeats()); }
    void setCurve(const float* c)
    {
        { std::lock_guard<std::mutex> l(dataM_); std::memcpy(curveStore_, c, sizeof curveStore_); }
        publish();
        curveDirty_ = true;
    }
    void curveUi()
    {
        float c[tde::kMaxCurve];
        bool edit = false;
        { std::lock_guard<std::mutex> l(dataM_); std::memcpy(c, curveStore_, sizeof c); }
        if (changed(up(uFill)) && getBool(up(uFill)))
        {
            echo(up(uFill), 0.0f);
            const float v = tde::clampUnit(rel(), get(rel() ? kFillR : kFillBpm));
            for (int i = 0; i < tde::kMaxCurve; ++i) c[i] = v;
            edit = true;
        }
        if (changed(up(uCurveClear)) && getBool(up(uCurveClear)))
        {
            echo(up(uCurveClear), 0.0f);
            for (float& v : c) v = tde::kCurveEmpty;
            edit = true;
        }
        // touch: the finger sets (DRAW) or empties (ERASE) the points it passes, the gaps between two reports filled
        const float tx = getNormalised(up(uCTouchX)), ty = getNormalised(up(uCTouchY));
        if (tx != ct_.x || ty != ct_.y)
        {
            ct_.x = tx; ct_.y = ty;
            const bool rest = tx == 0.0f && ty == 0.0f, both = tx != 0.0f && ty != 0.0f;
            if (ct_.down && !both) { ct_.down = false; ct_.lastIdx = -1; }
            else if (both)
            {
                ct_.down = true;
                const int n = curvePts();
                const int idx = std::max(0, std::min(n - 1, (int)(padX(tx) / kTW * n)));
                const float v = getInt(up(uDraw)) == 1 ? tde::kCurveEmpty : bpmOfLevel(padY(ty) / kTH);
                const int a = ct_.lastIdx < 0 ? idx : ct_.lastIdx;
                const float va = ct_.lastIdx < 0 ? v : (tde::drawn(c[a]) ? c[a] : v);
                const int lo = std::min(a, idx), hi = std::max(a, idx);
                for (int i = lo; i <= hi; ++i)
                {
                    if (!tde::drawn(v)) { c[i] = tde::kCurveEmpty; continue; }
                    const float f = hi > lo ? (float)(i - a) / (idx - a) : 1.0f;
                    c[i] = va + (v - va) * f;
                }
                ct_.lastIdx = idx;
                edit = true;
            }
            (void)rest;
        }
        if (edit) setCurve(c);
    }

    // ===== DRIFT: the RATE and SHAPE PARAM knobs show the real parameters of the current SYNC / SHAPE ============
    int shownShape_ = -1, shownSync_ = -1;
    bool driftDirty_ = true;
    void driftUi()
    {
        const int sh = getInt(kShape), sy = getInt(kSync);
        if (sh != shownShape_ || sy != shownSync_)
        {
            shownShape_ = sh; shownSync_ = sy;
            echoNorm(up(uRateM), sy ? (float)getInt(kDiv) / (mshape::kDivs - 1) : getNormalised(kRate));
            const int sl = spSlot(sh);
            echoNorm(up(uSPM), sl >= 0 ? getNormalised(kSP0 + sl) : 0.0f);
            textNotify(up(uSPName));
            lastSeen_[kDiv] = getNormalised(kDiv); lastSeen_[kRate] = getNormalised(kRate);
            driftDirty_ = true;
        }
        if (changed(up(uRateM)))
        {
            if (sy) echo(kDiv, (float)divOf(getNormalised(up(uRateM))));
            else echoNorm(kRate, getNormalised(up(uRateM)));
            driftDirty_ = true;
        }
        else if (changed(kDiv) || changed(kRate)) { shownSync_ = -1; }   // automation of the real ones: the knob follows
        if (changed(up(uSPM)))
        {
            const int sl = spSlot(sh);
            if (sl >= 0) echoNorm(kSP0 + sl, getNormalised(up(uSPM)));
            driftDirty_ = true;
        }
        if (changed(kPhase) || changed(kDepth) || changed(kCentre)) driftDirty_ = true;
    }

    // ===== send =====================================================================================================
    tde::SendGate gate_;
    uint64_t seenSeq_ = 0;
    double wantAt_ = -1e9, offSince_ = -1.0;   // review TD-2: the last wanted value's time; since when the MPC tempo is off
    bool pending_ = false;
    float pendingV_ = 0.0f;
    bool tempoApi() const { return pb_ && pb_->version >= kTempoApi && pb_->tempo_set; }
#ifdef TD_DIAG
    // diagnostic build only: the audio thread's block records and every send, to /tmp/tempodrift.log
    FILE* diagF_ = nullptr;
    uint32_t diagR_ = 0;
    std::vector<std::string> diagSends_;
    void diagPass()
    {
        if (!diagF_) { diagF_ = std::fopen("/tmp/tempodrift.log", "a"); if (!diagF_) return; std::fprintf(diagF_, "# start %p\n", (void*)this); }
        const uint32_t w = diagW_.load(std::memory_order_acquire);
        if (w - diagR_ > kDiag) { std::fprintf(diagF_, "# overrun %u\n", w - diagR_ - kDiag); diagR_ = w - kDiag; }
        const double now = nowSec();
        for (; diagR_ != w; ++diagR_)
        {
            const DiagRec& r = diag_[diagR_ % kDiag];
            std::fprintf(diagF_, "B %.4f %d ppq=%.5f bpm=%.3f out=%.3f have=%d n=%d\n", now, r.playing, r.ppq, r.bpm, r.out, r.have, r.frames);
        }
        for (const std::string& l : diagSends_) std::fprintf(diagF_, "%s\n", l.c_str());
        diagSends_.clear();
        std::fflush(diagF_);
    }
#endif
    void sendPass()
    {
        const uint64_t seq = wantSeq_.load(std::memory_order_acquire);
        const double now = nowSec();
        if (seq != seenSeq_) { seenSeq_ = seq; pendingV_ = want_.load(std::memory_order_relaxed); pending_ = true; wantAt_ = now; }
        // review TD-2 (user 2026-12-19: tempoDrift wins over a hand change): while a mode sends (a wanted value within
        // 100 ms), an MPC tempo that stays off the last sent value for 0.5 s gets the wanted value again
        if (gate_.any && now - wantAt_ < 0.1 && std::fabs(bpmNow_.load(std::memory_order_relaxed) - gate_.last) >= tde::kSendStep)
        {
            if (offSince_ < 0.0) offSince_ = now;
            else if (now - offSince_ >= 0.5) { offSince_ = -1.0; gate_.any = false; pendingV_ = want_.load(std::memory_order_relaxed); pending_ = true; }
        }
        else offSince_ = -1.0;
        if (!pending_ || !tempoApi()) return;
        if (gate_.any && std::fabs(pendingV_ - gate_.last) < tde::kSendStep - 1e-5f) { pending_ = false; return; }
        if (!gate_.want(pendingV_, now)) return;   // the 20 ms gap: try again on the next tick
        if (pb_->tempo_set(pendingV_) == 1) { gate_.sent(pendingV_, now); sentTo_ = curSeq_; }   // TD-6: this sequence got a tempo
#ifdef TD_DIAG
        { char b[96]; std::snprintf(b, sizeof b, "S %.4f sent=%.3f", now, (double)pendingV_); diagSends_.push_back(b); }
#endif
        pending_ = false;
    }

    // ===== screen ===================================================================================================
    float shownTempo_ = -1.0f, shownBase_ = -1.0f;
    bool shownRel_ = false;
    int shownSeq_ = -3;
    double shownBar_ = -1.0;
    int sweepCol_ = -1;
    double sweepT0_ = 0.0;
    // the grid kind of column c: 0 none, 1 a 1/16 line, 2 a beat line, 3 a bar line (the MPC time signature)
    int gridOf(int c) const
    {
        const double lb = loopBeats(), bb = barBeats();
        const double t0 = (double)c / kCols * lb, t1 = (double)(c + 1) / kCols * lb;
        auto hits = [&](double unit) { return std::floor((t1 - 1e-9) / unit) > std::floor((t0 - 1e-9) / unit) || std::fabs(std::fmod(t0, unit)) < 1e-9; };
        if (hits(bb)) return 3;
        if (hits(1.0)) return 2;
        if (lb * 4.0 <= kCols / 2.0 && hits(0.25)) return 1;   // 1/16 lines only when they are 2+ columns apart
        return 0;
    }
    int levelIdx(float bpm) const { return (int)std::lround(levelOf(bpm) * (kLevels - 1)); }
    // one column of a line: the span from the previous column's level to this one (connects jumps and steep parts);
    // hi frame = lit * (kLevels + 1) + top level (kLevels = empty), lo frame = the bottom level (kLevels = no mask)
    void drawLine(int hiBase, int loBase, const float* v, const bool* ok, const bool* lit)
    {
        for (int c = 0; c < kCols; ++c)
        {
            if (!ok[c]) { setDisp(hiBase + c, (float)kLevels); setDisp(loBase + c, (float)kLevels); continue; }
            const int p = c > 0 ? c - 1 : kCols - 1;
            const int lc = levelIdx(v[c]), lpv = ok[p] ? levelIdx(v[p]) : lc;
            setDisp(hiBase + c, (float)((lit[c] ? kLevels + 1 : 0) + std::max(lc, lpv)));
            setDisp(loBase + c, (float)std::min(lc, lpv));
        }
    }
    static bool periodic(int s) { return s <= mshape::kSquare || s >= mshape::kExpRamp; }
    void displayPass(int tick)
    {
        if (statusDirty_)
        {
            statusDirty_ = false;
            // review TD-16 (user 2026-12-19): the loaded paramBridge's version
            const char* v = tempoApi() ? pb_version() : nullptr;
            // user 2026-12-19: no version part when paramBridge gives none
            setText(statusText_, tempoApi() ? (v ? std::string("paramBridge ") + v + ": ready" : std::string("paramBridge: ready")) : "paramBridge not loaded: tempo not changed", up(uStatus));
        }
        const double bb = barBeats();
        if (bb != shownBar_) { shownBar_ = bb; gridDirty_ = true; }
        if (gridDirty_)
        {
            gridDirty_ = false; marksDirty_ = curveDirty_ = true; axisTexts();
            for (int c = 0; c < kCols; ++c) setDisp(up(uGrid0 + c), (float)gridOf(c));
        }
        const double lb = loopBeats();
        // review C-2 audit (user 2026-12-19): while a finger is on a timeline the skin hides its 450 column strips (line,
        // mask, grid; T Drag): each touch move made the MPC redraw them (99 % of a core, measured). The marks still follow
        // the finger; the columns are drawn again on release
        const bool dragNow = mt_.down || ct_.down;
        if (dragNow != dragShown_)
        {
            dragShown_ = dragNow;
            setDisp(kTDrag, dragNow ? 1.0f : 0.0f);
            if (!dragNow && linesPending_) { linesPending_ = false; marksDirty_ = curveDirty_ = true; }
        }
        if (marksDirty_)
        {
            marksDirty_ = false;
            const tde::Marks m = marks();
            const int lp = loopPos();
            float v[kCols]; bool ok[kCols], lit[kCols];
            const int s0 = sel();
            const bool hasSel = s0 >= 1 && s0 <= m.n;
            // the selected mark's segment = the line arriving at it (from the mark before, wrapped for the first)
            const double segB = hasSel ? (double)m.m[s0 - 1].pos / lp : 0.0;
            const double segA = hasSel ? (double)m.m[s0 >= 2 ? s0 - 2 : m.n - 1].pos / lp : 0.0;
            for (int c = 0; c < kCols; ++c)
            {
                ok[c] = tde::marksAt(m, (c + 0.5) / kCols * lb, lb, &v[c]);
                const double x = (double)c / kCols;   // the column's left edge: a jump AT a mark belongs to that mark
                lit[c] = hasSel && (m.n == 1 ? true : (segA < segB ? (x > segA && x <= segB) : (x > segA || x <= segB)));
            }
            if (dragNow) linesPending_ = true; else drawLine(up(uMCol0), up(uMLo0), v, ok, lit);
            for (int k = 0; k < kMarksMax; ++k) setDisp(up(uMS0 + k), k < m.n ? (float)m.m[k].shape : 1.0f);
            setDisp(up(uMarkN), (float)m.n);
            for (int k = 0; k < kMarksMax; ++k)
            {
                const bool in = k < m.n;
                setDispN(up(uMX0 + k), in ? std::min(1.0f, (float)m.m[k].pos / lp) : 0.0f);
                setDispN(up(uMY0 + k), in ? levelOf(m.m[k].bpm) : 0.0f);
            }
            const int s = sel();
            const bool has = s >= 1 && s <= m.n;
            setDispN(up(uSelX), has ? std::min(1.0f, (float)m.m[s - 1].pos / lp) : 0.0f);
            setDispN(up(uSelY), has ? levelOf(m.m[s - 1].bpm) : 0.0f);
            setText(selText_, has ? unitText(m.m[s - 1].bpm) : "", up(uSelText));
            setText(countText_, has ? "MARK " + std::to_string(s) + " / " + std::to_string(m.n) : "MARKS " + std::to_string(m.n), up(uMarkCount));
        }
        if (curveDirty_ && dragNow) { curveDirty_ = false; linesPending_ = true; }
        if (curveDirty_)
        {
            curveDirty_ = false;
            float c[tde::kMaxCurve];
            { std::lock_guard<std::mutex> l(dataM_); std::memcpy(c, curveStore_, sizeof c); }
            const int n = curvePts();
            float v[kCols]; bool ok[kCols], lit[kCols];
            for (int col = 0; col < kCols; ++col)   // what plays: linear between the drawn points, empty ones skipped
            {
                ok[col] = tde::curveAt(c, n, (col + 0.5) / kCols * lb, lb, &v[col]);
                lit[col] = false;
            }
            drawLine(up(uCCol0), up(uCLo0), v, ok, lit);
        }
        if (tick % 5 == 0 && getInt(kMode) != tde::kOff)   // the playhead: 20 times per second at most; review TD-10: not in OFF
        {
            if (playing_.load(std::memory_order_relaxed))
            {
                double p = std::fmod(ppq_.load(std::memory_order_relaxed), lb) / lb;
                if (p < 0.0) p += 1.0;
                if (std::fabs(p - getNormalised(up(uHead))) > 0.002) echoNorm(up(uHead), (float)p);
            }
        }
        if (tick % 10 == 0)   // the tempo now: 10 times per second at most, when it moved by 0.005 or more
        {
            const float b = bpmNow_.load(std::memory_order_relaxed), bs = base_.load(std::memory_order_relaxed);
            const bool r = rel();
            if (std::fabs(b - shownTempo_) >= 0.005f || std::fabs(bs - shownBase_) >= 0.005f || r != shownRel_ || curSeq_ != shownSeq_)
            {
                // RELATIVE: "BASE 120.00 · NOW 132.00" (user 2026-12-12)
                const bool baseMoved = std::fabs(bs - shownBase_) >= 0.005f || r != shownRel_;
                shownTempo_ = b; shownBase_ = bs; shownRel_ = r; shownSeq_ = curSeq_;
                // RELATIVE: "SEQ 3 BASE 120.00 · NOW 132.00" (the MPC sequence whose BASE is in use; user 2026-12-12)
                const std::string seq = curSeq_ >= 0 ? "SEQ " + std::to_string(curSeq_ + 1) + " " : "";
                setText(tempoText_, r ? seq + "BASE " + bpmText(bs) + " \xc2\xb7 NOW " + bpmText(b) : bpmText(b) + " BPM", up(uTempoText));
                if (baseMoved && r)   // the percent texts show the tempo at BASE: report them again
                {
                    for (int k = 0; k < 7; ++k) textNotify(mirrors()[k].m);
                    textNotify(up(uMarkBpm));
                    marksDirty_ = true;
                }
            }
            const float lo = get(r ? kLowR : kLow), hi = get(r ? kHighR : kHigh);
            const float tgt = lo + (hi - lo) * get(kMacro) / 100.0f;
            setText(targetText_, r ? relText(tde::clampRel(tgt)) : bpmText(tde::clampBpm(tgt)), up(uTarget));
        }
        driftPicture();
    }
    void axisTexts()
    {
        for (int k = 0; k < kAxis; ++k)
        {
            const float v = viewHigh() - (viewHigh() - viewLow()) * k / (kAxis - 1);
            char b[16];
            std::snprintf(b, sizeof b, rel() ? "%+.0f" : "%.0f", v);   // RELATIVE: percent (user 2026-12-12)
            setText(axisText_[k], b, up(uAxis0 + k));
        }
    }
    static int dFrame(float v) { return (int)std::lround((std::max(-1.0f, std::min(1.0f, v)) * 0.5f + 0.5f) * (kDLevels - 1)); }
    void driftPicture()
    {
        const int sh = getInt(kShape);
        if (periodic(sh))
        {
            if (!driftDirty_) return;
            driftDirty_ = false;
            sweepCol_ = -1;
            const int sl = spSlot(sh);
            const float sp = sl >= 0 ? get(kSP0 + sl) : 0.0f, ph = get(kPhase) / 360.0f;
            mshape::Core c;
            for (int j = 0; j < kDCols; ++j)   // two cycles
            {
                c.ph = std::fmod((j + 0.5) / kDCols * 2.0, 1.0);
                setDisp(up(uDCol0 + j), (float)dFrame(c.value(sh, ph, sp)));
            }
            return;
        }
        driftDirty_ = false;
        if (getInt(kMode) == tde::kOff) { sweepCol_ = -1; return; }   // review TD-10 (user 2026-12-19): no sweep in OFF
        // noise and chaos: drawn as they run (a sweep over 2 s), as driftMod's LFO picture
        const double now = nowSec() * 1000.0, span = 2000.0;
        if (sweepCol_ < 0) { sweepT0_ = now; sweepCol_ = 0; }
        const int col = (int)(std::fmod(now - sweepT0_, span) / span * kDCols);
        const float v = driftRaw_.load(std::memory_order_relaxed);
        int c = sweepCol_;
        while (c != col) { c = (c + 1) % kDCols; setDisp(up(uDCol0 + c), (float)dFrame(v)); }
        sweepCol_ = col;
    }
