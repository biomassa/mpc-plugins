// dm_control.inc - driftMod's control thread (included in the class body of DriftMod.cpp).
//
// Every 10 ms: the shown LFO / envelope (mirror parameters <-> the real ones), the buttons, the envelope canvas
// touches, the ASSIGN panel (TRACK / PARAM lists, TARGET, LEARN, POPULATE, CENTRE), the note LEARN of SETUP, the mix
// and the paramBridge sends, the pictures and texts, at most kMaxNotify screen reports, and the pad colours.
// paramBridge is called only from here (never from the audio thread).

public:
    struct Slot
    {
        dme::Target t;
        float centre = 0.5f;
        std::string line1 = "-", line2;   // the target as text: "2 percSeq" / "Max Steps"
        dmx::RowCfg c;                    // the MATRIX row settings (user 2026-12-16/17; dm_matrix.h)
    };
    static double nowMs()
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    // the tests drive the control thread themselves
    void ctlTick(int tick)
    {
        if (!pbTried_) { pbTried_ = true; pb_ = pb_load(); statusDirty_ = true; }   // NULL: no paramBridge; driftMod sends nothing
        applyStaged();
        if (pb_) keys_.refresh(pb_, tick * 0.01);   // review PB-15: targets follow their tracks (every 0.5 s)
        const bool moved = keys_.gen() != keysGen_;
        if (moved) { keysGen_ = keys_.gen(); slotTextDirty_ = true; }
        if (pb_ && (moved || tick % 50 == 0)) fxWatch();   // insert effects: gone or back (every 0.5 s; user 2026-12-26)
        if (keys_.listGen() != listGen_) { listGen_ = keys_.listGen(); if (populated_) populateReq_ = true; }   // review PB-15: lists follow (user 2026-12-20)
        uiPass();
        noteLearnPass();
        if (pb_)
        {
            buildLayers();   // the keygroup layer families, once (also without POPULATE: a loaded project's targets)
            pbReady_.store(true, std::memory_order_release);   // review DM-2: the send thread may start
            if (tick % 5 == 0) learnPass();
            fetchPass();
            if (testMode_.load()) sendPass();   // the tests drive the sends here; otherwise the send thread does
        }
        displayPass(tick);
        notifyPass();
        padPass();
    }
    void testSetBridge(const PbApi* api) { testMode_.store(true); pb_ = api; pbTried_ = true; statusDirty_ = true; }
    void testSetBridgeLive(const PbApi* api) { pb_ = api; pbTried_ = true; statusDirty_ = true; }   // review DM-2: the real threads run
    Slot slotOf(int j) { std::lock_guard<std::mutex> l(slotM_); return slots_[j]; }

private:
    void ctlLoop()
    {
        int tick = 0;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(kTickMs));
            if (testMode_.load()) continue;
            seqBus_.tick();   // seqSwitch: the bus and this instance's time stamp
            ctlTick(++tick);
        }
        if (pb_ && watching_) pb_->watch_end();
    }
    // review DM-2 (user 2026-12-19: a second thread): the modulation goes out on its own thread every tick, so the
    // control thread's blocking paramBridge calls (POPULATE, LEARN, display / get, up to about 1 s) do not freeze it.
    // It uses only set() (never blocks), the rows under slotM_ and the audio thread's outputs.
    std::atomic<bool> pbReady_{false};
    // CV Out targets go out once per audio block, not every 10 ms (user 2026-12-28): the MPC updates its CV jacks every
    // 128 samples (measured: 2.903 ms). cv_.on: a row has one (the audio thread wakes the send thread only then).
    dcv::Pacer cv_;
    std::atomic<uint32_t> resend_{0};   // slots whose value must go out again (bit j), set by the control thread
    void sendLoop()
    {
        while (!quit_.load())
        {
            const bool tick = cv_.waitTick(kTickMs);
            if (testMode_.load() || !pbReady_.load(std::memory_order_acquire)) continue;
            if (tick) sendPass();
            else if (cv_.on.load()) sendCvPass();
        }
    }

    // ---- screen reports (as gestureSeq: only changes, at most kMaxNotify per tick, round robin) ----
    float lastSeen_[kNumParams];
    std::atomic<bool> notify_[kNumParams] = {};
    int notifyCursor_ = 0;
    std::atomic<bool> testMode_{false};
    bool pbTried_ = false;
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
        if (getInt(i) == (int)std::lround(plain) && lastSeen_[i] == getNormalised(i)) return;
        echo(i, plain);
    }
    void textNotify(int i) { notify_[i].store(true, std::memory_order_release); }
    bool changed(int i) { const float v = getNormalised(i); if (v == lastSeen_[i]) return false; lastSeen_[i] = v; return true; }
    void notifyPass()
    {
        int sent = 0, i = notifyCursor_ % kNumParams;
        for (int k = 0; k < kNumParams && sent < kMaxNotify; ++k, i = (i + 1) % kNumParams)
            if (notify_[i].load(std::memory_order_relaxed) && notify_[i].exchange(false, std::memory_order_acquire))   /* review DM-14 / PS-8 / GS-8: read first, write only a set flag */ { notifyHostParameterChanged(i); ++sent; }
        notifyCursor_ = i;
    }

    // ---- slots and state ----
    // a session (see SESSIONS below): the values of the session parameters and the envelope points
    struct Pts { int n = 3; float x[kPts] = {0.0f, 0.5f, 1.0f}, y[kPts] = {0.0f, 1.0f, 0.0f}; };
    struct Session { std::vector<float> v; Pts env[kE]; mseg::Marks ms[kM]; };   // ENV 1-4 points, MSEG 1-8 marks
    std::mutex slotM_;                       // slots_, staged state, envStore_ (state save)
    std::array<Slot, kSlotsAll> slots_;
    std::array<Slot, kSlotsAll> stagedSlots_;
    std::array<dme::EnvSet, kEnv> stagedEnvs_;
    std::array<mseg::Marks, kM> stagedMs_;
    std::atomic<bool> staged_{false};
    void applyStaged()
    {
        if (!staged_.exchange(false, std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> l(slotM_);
            slots_ = stagedSlots_;
            for (int e = 0; e < kE; ++e) envStore_[envOfE(e)] = stagedEnvs_[(size_t)envOfE(e)];
            for (int m = 0; m < kM; ++m) msStore_[m] = stagedMs_[(size_t)m];
        }
        publishEnvs();
        resend_.store(~0u, std::memory_order_release);   // every value goes out again (send thread)
        rowsChanged();
        mxAfterLoad();   // MATRIX: the picker closed, restored touch values are no touch (2026-12-17)
        seedKnobs();
        // SESSIONS: the project's sessions, or (an older project) session 1 = its settings, 2-32 default
        {
            std::lock_guard<std::mutex> l(sesM_);
            if (stagedHasSes_) { sessions_ = stagedSes_; cur_ = stagedCur_; }
            else { for (auto& x : sessions_) x = defaultSession(); cur_ = 0; }
            sessions_[(size_t)cur_] = capture();
            echo(kSesP, (float)(cur_ + 1));
        }
        reqSes_.store(-1);
        allDirty();
        editor_.redraw();
    }
    std::array<Session, kSessions> stagedSes_;
    int stagedCur_ = 0;
    bool stagedHasSes_ = false;

    // ---- texts (under textM_; formatValue reads them) ----
    mutable std::mutex textM_;
    std::string statusText_ = "NO PARAMBRIDGE", titleText_, targetKnobText_ = "Prog", centreText_;
    std::string lSlotText_[4], eSlotText_[4], sSlotText_[4], trRowText_[kTrRows], prRowText_[kPrRows];
    std::string trQsText_, prQsText_;
    bool statusDirty_ = true;
    void setText(std::string& s, const std::string& v, int idx)
    {
        bool ch;
        { std::lock_guard<std::mutex> l(textM_); ch = s != v; if (ch) s = v; }
        if (ch) textNotify(idx);
    }

    // ---- what is shown ----
    int shownL_ = -1, shownE_ = -1, shownM_ = -1;   // the LFO 0-3, the envelope-style item of ENV (8-11), the MSEG 0-7
    bool picDirty_ = true, canvasDirty_ = true, slotTextDirty_ = true;
    tkey::Table keys_;      // review PB-15: target track keys (control thread; trackOf from the send thread too)
    uint32_t keysGen_ = 0, listGen_ = 0;
    // review PB-15: the track line with today's number ("3 percSeq"), or "? <track name>" when the track is gone
    std::string line1Of(const Slot& s) const
    {
        if (!s.t.on()) return s.line1;
        if (keys_.gone(s.t.track)) return tkey::goneLine(keys_, s.t.track);
        if (fxGone(s.t)) return fxt::goneLine(fx_, s.t.inst);
        return fxt::renumber(s.line1, keys_.trackOf(s.t.track));
    }
    // ---- insert effects as targets (user 2026-12-26; common/insert_targets.h) ----
    fxt::Table fx_;                          // the codes in Target::inst (the send thread uses pb() too)
    std::vector<dme::Target> fxGoneList_;    // targets whose effect is not in its insert now (control thread)
    std::atomic<uint32_t> fxGoneRows_{0};    // the same by row, for the send thread: nothing is sent
    bool fxGone(const dme::Target& t) const { for (const dme::Target& g : fxGoneList_) if (g.track == t.track && g.inst == t.inst) return true; return false; }
    void fxWatch()
    {
        std::vector<dme::Target> gone;
        uint32_t rows = 0;
        std::array<dme::Target, kSlotsAll> ts;
        { std::lock_guard<std::mutex> l(slotM_); for (int j = 0; j < kSlotsAll; ++j) ts[(size_t)j] = slots_[j].t; }
        for (int j = 0; j < kSlotsAll; ++j)
        {
            const dme::Target& t = ts[(size_t)j];
            if (!t.on() || !fxt::isCode(t.inst) || keys_.gone(t.track)) continue;
            if (!fxt::present(pb_, fx_, keys_.trackOf(t.track), t.inst)) { rows |= 1u << j; gone.push_back(t); }
        }
        const uint32_t was = fxGoneRows_.exchange(rows, std::memory_order_acq_rel);
        fxGoneList_.swap(gone);
        if (was == rows) return;
        slotTextDirty_ = true;   // back: sendPass sends the value again (lastVal_ was reset while gone)
    }
    void allDirty() { shownL_ = shownE_ = shownM_ = -1; picDirty_ = canvasDirty_ = slotTextDirty_ = true; }
    int lsel() const { return std::max(0, std::min(kL - 1, getInt(up(uLSel)))); }
    int esel() const { return envOfE(std::max(0, std::min(kE - 1, getInt(up(uESel))))); }   // the envelope-style item 8-11
    int msel() const { return std::max(0, std::min(kM - 1, getInt(up(uMSel)))); }
    static std::string modName(int m) { return m < kM ? "M" + std::to_string(m + 1) : m < kEnv ? "E" + std::to_string(m - kM + 1) : "L" + std::to_string(m - kEnv + 1); }
    // the mirrors of an envelope-style page: ENV (the shown envelope) and MSEG (the shown MSEG; user 2026-12-13)
    struct EnvUi { int time, sync, mode, sus, bip, vel, slotT0, add, run, gate; bool env; };
    static constexpr EnvUi kEnvUi{uMTime, uMESync, uMMode, uMSus, uMEBipolar, uMEVel, uESlotT0, uEAdd, uMERun, uMEGate, true};
    static constexpr EnvUi kMsUi{uSTime, uSSync, uSMode, uSSus, uSBip, uSVel, uSSlotT0, uSAdd, uSRun, uSGate, false};

    // mirrors <- real parameters
    void mirrorsFromLfo(int i)
    {
        const bool sync = getBool(lp(i, lSync));
        echo(up(uMSync), sync ? 1.0f : 0.0f);
        echoNorm(up(uMRate), sync ? (float)getInt(lp(i, lDiv)) / (mshape::kDivs - 1) : getNormalised(lp(i, lRate)));
        const int sh = getInt(lp(i, lShape));
        echo(up(uMShape), (float)sh);
        const int sl = spSlot(sh);
        echoNorm(up(uMSP), sl >= 0 ? getNormalised(lp(i, lSP0 + sl)) : 0.0f);
        textNotify(up(uMSPName));
        static const int pairs[][2] = {{uMPhase, lPhase}, {uMGate, lGate}, {uMRestart, lRestart}, {uMReset, lReset}, {uMVel, lVel},
                                       {uMOnset, lOnset}, {uMRelease, lRelease}, {uMLBipolar, lBipolar}};
        for (auto& p : pairs) echoNorm(up(p[0]), getNormalised(lp(i, p[1])));
        for (int f = 0; f < kLS; ++f) lastSeen_[lp(i, f)] = getNormalised(lp(i, f));
    }
    void mirrorsFromEnv(const EnvUi& u, int i)
    {
        const bool sync = getBool(ep(i, eSync));
        echo(up(u.sync), sync ? 1.0f : 0.0f);
        echoNorm(up(u.time), sync ? (float)getInt(ep(i, eDiv)) / (mshape::kDivs - 1) : getNormalised(ep(i, eTime)));
        const int pairs[][2] = {{u.mode, eMode}, {u.sus, eSus}, {u.bip, eBipolar}, {u.vel, eVel}};
        for (auto& p : pairs) echoNorm(up(p[0]), getNormalised(ep(i, p[1])));
        for (int f = 0; f < kES; ++f) lastSeen_[ep(i, f)] = getNormalised(ep(i, f));
        if (u.env) pointsToMirrors(i);
    }
    void allMirrors() { mirrorsFromLfo(lsel()); mirrorsFromEnv(kEnvUi, esel()); mirrorsFromEnv(kMsUi, msel()); }
    void pointsToMirrors(int i)
    {
        dme::EnvSet e;
        { std::lock_guard<std::mutex> l(slotM_); e = envStore_[i]; }
        echo(up(uMCount), (float)e.n);
        for (int k = 0; k < kPts; ++k)
        {
            echo(up(uMX0 + k), k < e.n ? e.x[k] : 0.0f);
            echo(up(uMY0 + k), k < e.n ? e.y[k] : 0.0f);
        }
        canvasDirty_ = true;
    }
    // a real parameter written by driftMod (the user turned its mirror): the MPC is told (automation, other screens)
    void writeReal(int i, float norm) { echoNorm(i, norm); }
    void writeRealPlain(int i, float plain) { echo(i, plain); }

    // ===== UI pass ==================================================================================================
    void uiPass()
    {
        const int li = lsel(), ei = esel(), mi = msel();
        if (li != shownL_) { shownL_ = li; mirrorsFromLfo(li); picDirty_ = slotTextDirty_ = true; lastSeen_[up(uLSel)] = getNormalised(up(uLSel)); }
        if (ei != shownE_) { shownE_ = ei; mirrorsFromEnv(kEnvUi, ei); canvasDirty_ = slotTextDirty_ = true; lastSeen_[up(uESel)] = getNormalised(up(uESel)); }
        if (mi != shownM_) { shownM_ = mi; mirrorsFromEnv(kMsUi, mi); slotTextDirty_ = true; lastSeen_[up(uMSel)] = getNormalised(up(uMSel)); }
        helperPass();   // the centred Q-Link helpers, before the mirror passes (user 2026-12-18; dm_matrix_ui.inc)
        lfoMirrorPass(li);
        envMirrorPass(kEnvUi, ei);
        envMirrorPass(kMsUi, mi);
        runGatePass(li, ei, mi);
        sessionPass();
        mxPass();   // the MATRIX page (user 2026-12-16/17; dm_matrix_ui.inc)
        rowLists(li, ei, mi);   // the MATRIX row lists and + ADD on the LFO / ENV / MSEG pages (user 2026-12-18; dm_matrix_ui.inc)
        if (changed(up(uAsOpen)) && !getBool(up(uAsOpen)))   // closed: LEARN off, the row's Q-Links are its own again
        {
            searchReset();   // X forgets the search (user 2026-12-16)
            asPendMod_ = asFromMod_ = -1; asFull_ = false;
            learnArmed_ = false;
            echo(up(uAsLearn), 0);
        }
        if (getBool(up(uAsOpen))) panelPass();
        // SETUP LEARN: starts at E1
        if (changed(up(uLearn))) { learnStep_ = 0; uint8_t m[3]; while (learnRing_.pop(m)) {} }
        if (statusDirty_) { statusDirty_ = false; setText(statusText_, pb_ ? "PARAMBRIDGE OK" : "NO PARAMBRIDGE", up(uStatus)); }
        canvasTouch(ei);
        msegPass(mi);
    }
    // ===== SESSIONS (user 2026-12-12) ===============================================================================
    // 32 sessions. A session holds all LFO and envelope settings (inSession: not the pad notes) and the envelope points;
    // the targets and centres are the same in all sessions. The parameters are the playing session; the others are
    // stored here. A switch keeps the LFOs and envelopes running (only the settings change). seqSwitch commands switch
    // at their time; the SESSION knob, its automation and the buttons switch at the next bar line (at once while the MPC
    // is stopped). The audio thread decides the moment (reqSes_ -> applySes_); this thread applies it (<= 10 ms later).
    std::mutex sesM_;                           // sessions_, cur_ (state save on the UI thread)
    std::array<Session, kSessions> sessions_;
    int cur_ = 0;
    std::atomic<int> reqSes_{-1}, applySes_{-1}, busWait_{0};
    double bitFlashMs_ = -1;   // when the paste / clear flash was set or first seen (control thread); -1 none
    static const std::vector<int>& sesIdx()
    {
        static const std::vector<int> v = [] { std::vector<int> r; for (int i = 0; i < kNumParams; ++i) if (inSession(i)) r.push_back(i); return r; }();
        return v;
    }
    Session defaultSession() const
    {
        Session ses;
        for (int i : sesIdx()) ses.v.push_back(param(i).toNormalised(param(i).def));
        for (int m = 0; m < kM; ++m) ses.ms[m] = mseg::flat(false);   // MSEGs start UNIPOLAR
        return ses;
    }
    Session capture()   // the playing session: the parameters and the envelope points
    {
        Session ses;
        for (int i : sesIdx()) ses.v.push_back(getNormalised(i));
        std::lock_guard<std::mutex> l(slotM_);
        for (int e = 0; e < kE; ++e)
        {
            const dme::EnvSet& x = envStore_[envOfE(e)];
            ses.env[e].n = x.n;
            for (int k = 0; k < kPts; ++k) { ses.env[e].x[k] = x.x[k]; ses.env[e].y[k] = x.y[k]; }
        }
        for (int m = 0; m < kM; ++m) ses.ms[m] = msStore_[m];
        return ses;
    }
    void restore(const Session& ses)   // make a session the playing one (the parameters are reported to the host)
    {
        const std::vector<int>& ix = sesIdx();
        for (size_t k = 0; k < ix.size() && k < ses.v.size(); ++k) echoNorm(ix[k], ses.v[k]);
        {
            std::lock_guard<std::mutex> l(slotM_);
            for (int e = 0; e < kE; ++e)
            {
                dme::EnvSet& x = envStore_[envOfE(e)];
                x.n = ses.env[e].n;
                for (int k = 0; k < kPts; ++k) { x.x[k] = ses.env[e].x[k]; x.y[k] = ses.env[e].y[k]; }
            }
            for (int m = 0; m < kM; ++m) msStore_[m] = ses.ms[m];
        }
        publishEnvs();
        editor_.redraw();
        allMirrors();
        allDirty();
    }
    void switchTo(int a)
    {
        std::lock_guard<std::mutex> l(sesM_);
        if (a == cur_) return;
        sessions_[(size_t)cur_] = capture();
        restore(sessions_[(size_t)a]);
        cur_ = a;
    }
    void sessionPass()
    {
        // PASTE and CLEAR are modes (user 2026-12-15): a touch switches one on (lit) and the other off, another touch ends it
        if (changed(kSesPaste) && getBool(kSesPaste)) echo(kSesClear, 0);
        if (changed(kSesClear) && getBool(kSesClear)) echo(kSesPaste, 0);
        if (changed(kSesPick) && getInt(kSesPick) > 0)   // a bit button
        {
            const int k = getInt(kSesPick) - 1;
            echo(kSesPick, 0);
            const bool paste = getBool(kSesPaste), clear = getBool(kSesClear);
            if (paste || clear)   // a mode: the tapped bit gets the copy / the defaults, no switch (the playback goes on)
            {
                Session c; bool ok = true;
                if (paste) { std::lock_guard<std::mutex> l(sesCopyM()); ok = sesCopyValid(); if (ok) c = sesCopy(); }
                else c = defaultSession();
                if (ok)
                {
                    {
                        std::lock_guard<std::mutex> l(sesM_);
                        if (k == cur_) restore(c);   // the playing bit: its settings change at once
                        sessions_[(size_t)k] = c;
                    }
                    echo(kBitFlash, (float)(paste ? k + 1 : k + 1 + kSessions));   // the tile flashes (user 2026-12-16)
                    bitFlashMs_ = nowMs();
                }
            }
            else
            {
                echo(kSesP, (float)(k + 1));
                reqSes_.store(k, std::memory_order_release);
            }
        }
        // the flash goes out 1 s after it was set or first seen (also one that came back with a project)
        if (getInt(kBitFlash) != 0)
        {
            const double t = nowMs();
            if (bitFlashMs_ < 0) bitFlashMs_ = t;
            else if (t - bitFlashMs_ >= 1000.0) { echo(kBitFlash, 0); bitFlashMs_ = -1; }
        }
        else bitFlashMs_ = -1;
        if (changed(kSesP)) reqSes_.store(getInt(kSesP) - 1, std::memory_order_release);   // the knob or automation
        const int a = applySes_.exchange(-1, std::memory_order_acq_rel);
        if (a >= 0 && a < kSessions)
        {
            switchTo(a);
            echo(kSesP, (float)(a + 1));
        }
        int curNow;
        { std::lock_guard<std::mutex> l(sesM_); curNow = cur_; }
        setDisp(kSesCur, (float)curNow);
        const int r = reqSes_.load(std::memory_order_acquire), bw = busWait_.load(std::memory_order_acquire);
        setDisp(kSesWait, r >= 0 && r != curNow ? (float)(r + 1) : (float)bw);
        // COPY: one touch (the playing bit)
        if (changed(kSesCopy) && getBool(kSesCopy))
        {
            echo(kSesCopy, 0);
            Session c = capture();
            std::lock_guard<std::mutex> l(sesCopyM());
            sesCopy() = c; sesCopyValid() = true;
        }
    }
    // the copied session, shared by all driftMod instances (lost when the MPC app restarts)
    static std::mutex& sesCopyM() { static std::mutex m; return m; }
    static Session& sesCopy() { static Session s; return s; }
    static bool& sesCopyValid() { static bool v = false; return v; }

    // ---- RUN (LFO, LOOP envelope) and GATE (LOOP envelope) on the pages (user 2026-12-12) ----
    // A touch on a mirror writes the shown modulator's setting; otherwise the mirror follows the setting (automation,
    // project load, another modulator selected).
    bool runGateInit_ = false;
    void runGatePass(int li, int ei, int mi)
    {
        const int pairs[5][2] = {{up(uMRun), lRunP(li)}, {up(uMERun), eRunP(ei)}, {up(uMEGate), eGateP(ei)},
                                 {up(uSRun), eRunP(mi)}, {up(uSGate), eGateP(mi)}};
        for (const auto& pr : pairs)
        {
            if (!runGateInit_) { echoNorm(pr[0], getNormalised(pr[1])); continue; }   // first pass: no touch yet
            if (changed(pr[0])) writeReal(pr[1], getNormalised(pr[0]));
            else if (getNormalised(pr[0]) != getNormalised(pr[1])) echoNorm(pr[0], getNormalised(pr[1]));
        }
        runGateInit_ = true;
    }
    // ---- CENTRE faders in the SLOT fields (user 2026-12-12) ----
    // f 0..5 = L slot 1, 2, E slot 1, 2, M slot 1, 2. A touch sets the centre of the slot's target (all slots on that
    // target share it). The fader follows a centre that changes elsewhere (assign, LEARN, project load, another slot).
    void lfoMirrorPass(int i)
    {
        // the user moved a mirror: write the real parameter (SYNC last: it re-reads all mirrors)
        const bool syncMoved = changed(up(uMSync));
        if (changed(up(uMRate)))
        {
            const float v = getNormalised(up(uMRate));
            if (getBool(lp(i, lSync))) writeRealPlain(lp(i, lDiv), (float)divOf(v)); else writeReal(lp(i, lRate), v);
            textNotify(up(uMRate));
            picDirty_ = true;
        }
        if (changed(up(uMShape)))
        {
            writeRealPlain(lp(i, lShape), (float)getInt(up(uMShape)));
            if (getInt(up(uListOpen)) != 0) echo(up(uListOpen), 0);   // a pick in the SHAPE list closes it
            const int sl = spSlot(getInt(up(uMShape)));
            echoNorm(up(uMSP), sl >= 0 ? getNormalised(lp(i, lSP0 + sl)) : 0.0f);
            textNotify(up(uMSPName));
            picDirty_ = true;
            clearPicture();
        }
        if (changed(up(uMSP)))
        {
            const int sl = spSlot(getInt(lp(i, lShape)));
            if (sl >= 0) writeReal(lp(i, lSP0 + sl), getNormalised(up(uMSP))); else echoNorm(up(uMSP), 0.0f);
            picDirty_ = true;
        }
        static const int pairs[][2] = {{uMPhase, lPhase}, {uMGate, lGate}, {uMRestart, lRestart}, {uMReset, lReset}, {uMVel, lVel},
                                       {uMOnset, lOnset}, {uMRelease, lRelease}, {uMLBipolar, lBipolar}};
        for (auto& p : pairs)
            if (changed(up(p[0]))) { writeReal(lp(i, p[1]), getNormalised(up(p[0]))); if (p[1] == lPhase || p[1] == lBipolar) picDirty_ = true; }
        if (syncMoved) { writeRealPlain(lp(i, lSync), getBool(up(uMSync)) ? 1.0f : 0.0f); mirrorsFromLfo(i); picDirty_ = true; return; }
        // the real parameters moved on their own (automation, a loaded project): the mirrors follow
        bool moved = false;
        for (int f = 0; f < kLS; ++f) if (changed(lp(i, f))) moved = true;
        if (moved) { mirrorsFromLfo(i); picDirty_ = true; }
    }
    void envMirrorPass(const EnvUi& u, int i)
    {
        const bool syncMoved = changed(up(u.sync));   // applied last: it re-reads all mirrors
        if (changed(up(u.time)))
        {
            const float v = getNormalised(up(u.time));
            if (getBool(ep(i, eSync))) writeRealPlain(ep(i, eDiv), (float)divOf(v)); else writeReal(ep(i, eTime), v);
            textNotify(up(u.time));
        }
        const int pairs[][2] = {{u.mode, eMode}, {u.sus, eSus}, {u.bip, eBipolar}, {u.vel, eVel}};
        for (auto& p : pairs)
            if (changed(up(p[0]))) { writeReal(ep(i, p[1]), getNormalised(up(p[0]))); if (u.env && (p[1] == eBipolar || p[1] == eSus)) canvasDirty_ = true; }
        if (u.env && changed(up(uMClear)) && getBool(up(uMClear)))   // ENV CLEAR: the polarity's default line (as driftLoop); timing stays
        {
            echo(up(uMClear), 0);
            const float yv = getBool(ep(i, eBipolar)) ? 0.5f : 1.0f;
            const float x[2] = {0.0f, 1.0f}, y[2] = {yv, yv};
            envWrite(i, 2, x, y);
        }
        if (syncMoved) { writeRealPlain(ep(i, eSync), getBool(up(u.sync)) ? 1.0f : 0.0f); mirrorsFromEnv(u, i); return; }
        bool moved = false;
        for (int f = 0; f < kES; ++f) if (changed(ep(i, f))) moved = true;
        if (moved) mirrorsFromEnv(u, i);
    }

    // ---- envelope canvas (as driftLoop: tap = add, drag = move, double tap = remove) ----
    static constexpr float kEnvW = 1200.0f, kEnvH = 252.0f, kPadM = 16.0f, kEnvHit = 40.0f;
    struct Touch { float x = 0, y = 0; bool down = false, moved = false; float sx = 0, sy = 0; int target = -1, s0 = 0; };
    Touch et_;
    int tapK_ = -1; double tapT_ = 0;
    void envWrite(int i, int n, const float* x, const float* y)
    {
        {
            std::lock_guard<std::mutex> l(slotM_);
            dme::EnvSet& e = envStore_[i];
            e.n = n;
            for (int k = 0; k < kPts; ++k) { e.x[k] = k < n ? x[k] : 0.0f; e.y[k] = k < n ? y[k] : 0.0f; }
        }
        publishEnvs();
        if (i == shownE_) pointsToMirrors(i);
    }
    bool eDragShown_ = false;
    void canvasTouch(int i)
    {
        const float tx = getNormalised(up(uETouchX)), ty = getNormalised(up(uETouchY));
        if (tx == et_.x && ty == et_.y) return;
        et_.x = tx; et_.y = ty;
        const bool rest = tx == 0.0f && ty == 0.0f, both = tx != 0.0f && ty != 0.0f;   // one axis at 0 = the lift has begun
        bool pressed = false;
        if (!et_.down && both) { et_.down = true; pressed = true; }
        else if (et_.down && rest) et_.down = false;
        else if (!(et_.down && both)) return;
        envTouch(i, tx, ty, et_.down, pressed);
    }
    void envTouch(int i, float tx, float ty, bool down, bool pressed)
    {
        Touch& t = et_;
        dme::EnvSet e;
        { std::lock_guard<std::mutex> l(slotM_); e = envStore_[i]; }
        int n = e.n;
        float* x = e.x; float* y = e.y;
        const float px = std::max(0.0f, std::min(kEnvW, tx * (kEnvW + 2 * kPadM) - kPadM));
        const float py = std::max(0.0f, std::min(kEnvH, ty * (kEnvH + 2 * kPadM) - kPadM));   // from the bottom
        const double now = nowMs();
        if (pressed)
        {
            t.sx = px; t.sy = py; t.moved = false; t.target = -1; t.s0 = 0;
            int best = -1; float bd = 1e9f;
            for (int k = 0; k < n; ++k) { const float d = std::hypot(px - x[k] * kEnvW, py - y[k] * kEnvH); if (d < bd) { bd = d; best = k; } }
            if (best >= 0 && bd <= kEnvHit)
            {
                if (best == tapK_ && now - tapT_ < 350.0 && best > 0 && best < n - 1 && n > 2)   // double tap: remove
                {
                    for (int k = best; k < n - 1; ++k) { x[k] = x[k + 1]; y[k] = y[k + 1]; }
                    envWrite(i, n - 1, x, y);
                    tapK_ = -1;
                    t.target = -2;
                    return;
                }
                t.target = best;
            }
            else if (n < kPts)   // a tap on an empty place: a new point
            {
                const float nx = px / kEnvW, ny = py / kEnvH;
                int at = 1;
                while (at < n - 1 && x[at] <= nx) ++at;
                for (int k = n; k > at; --k) { x[k] = x[k - 1]; y[k] = y[k - 1]; }
                x[at] = std::max(x[at - 1], std::min(x[at + 1], nx)); y[at] = ny;
                envWrite(i, n + 1, x, y);
                t.target = at;
                t.s0 = 1;
                tapK_ = -1;
                return;
            }
        }
        if (down)
        {
            if (std::hypot(px - t.sx, py - t.sy) > 8) t.moved = true;
            const int k = t.target;
            if (k < 0 || k >= n || !t.moved) return;
            y[k] = py / kEnvH;
            if (k > 0 && k < n - 1) x[k] = std::max(x[k - 1], std::min(x[k + 1], px / kEnvW));   // the ends move up / down only
            envWrite(i, n, x, y);
            return;
        }
        if (!t.moved && t.target >= 0 && t.s0 == 0) { tapK_ = t.target; tapT_ = now; }
        t.target = -1;
    }

    // ===== MSEG (user 2026-12-13, notes/mpc-plugins/mseg-decisions.md, driftmod-split-plan.md) ======================
    // The MSEG page shows the selected MSEG (1-8): the editor (common/mseg.h) and the envelope settings (kMsUi). Q-Link
    // bank 1 turns TIME, MODE, SYNC and SUS (SUS mode) / GATE (LOOP), or with EDIT on VALUE, SHAPE, POSITION, MARK: four
    // helper parameters (Ms Q 1-4) pass a turn to the control of the moment and follow it.
    struct MsHost
    {
        DriftMod& p;
        float getN(int i) { return p.getNormalised(i); }
        void echoN(int i, float n) { p.echoNorm(i, n); }
        void setDisp(int i, float v) { p.setDisp(i, v); }
        void setDispN(int i, float n) { if (p.getNormalised(i) == n && p.lastSeen_[i] == n) return; p.echoNorm(i, n); }
        bool changed(int i) { return p.changed(i); }
        void textNotify(int i) { p.textNotify(i); }
        double nowMs() { return DriftMod::nowMs(); }
    };
    static mseg::Idx msIdx()
    {
        mseg::Idx x;
        x.hi0 = ms(msHi0); x.lo0 = ms(msLo0); x.x0 = ms(msX0); x.y0 = ms(msY0); x.s0 = ms(msS0); x.count = ms(msCount);
        x.sel = ms(msSel); x.selX = ms(msSelX); x.selY = ms(msSelY); x.touchX = ms(msTouchX); x.touchY = ms(msTouchY);
        x.head = ms(msHead); x.value = ms(msValue); x.shape = ms(msShape); x.pos = ms(msPos); x.mark = ms(msMark);
        x.del = ms(msDel); x.clr = ms(msClr); x.countText = ms(msCountText); x.drag = kMsDrag;
        return x;
    }
    static constexpr float kMsEditorH = 310.0f;   // the editor's height on the MSEG page (skin MS_H; 310 since the row list, user 2026-12-18)
    MsHost msHost_{*this};
    mseg::Editor<MsHost> editor_{msHost_, msIdx(), kMsEditorH};
    bool msBip_ = false;
    // the control that bank-1 Q-Link q turns now
    int msQTarget(int q) const
    {
        if (getBool(ms(msEdit))) { static const int ed[4] = {msValue, msShape, msPos, msMark}; return ms(ed[q]); }
        const int st[4] = {uSTime, uSMode, uSSync, getInt(up(uSMode)) == dme::kLoop ? uSGate : uSSus};
        return up(st[q]);
    }
    // centred (user 2026-12-18, as the other Q-Link helpers): a turn steps the control (or drives the TARGET panel opened
    // on the MSEG page: TRACK, PARAM, TARGET, LAYER), one step per click
    void msQPass()
    {
        const bool panel = getBool(up(uAsOpen)) && asFromMod_ >= 0 && asFromMod_ < kM;
        for (int q = 0; q < 4; ++q)
        {
            float d = 0.0f;
            const int n = knobTurn(msK_[q], ms(msQ0 + q), d);
            if (!n) continue;
            if (panel) panelKnob(q, n); else stepControl(msQTarget(q), n, d);
        }
    }
    void msegPass(int mi)
    {
        msQPass();
        editor_.show(mi);
        const bool bip = getBool(ep(mi, eBipolar));
        if (bip != msBip_) { msBip_ = bip; editor_.redraw(); }
        if (changed(ms(msSnap))) editor_.redraw();
        mseg::Marks mk;
        { std::lock_guard<std::mutex> l(slotM_); mk = msStore_[mi]; }
        if (editor_.pass(mk, bip, getInt(ms(msSnap))))
        {
            { std::lock_guard<std::mutex> l(slotM_); msStore_[mi] = mk; }
            publishEnvs();
        }
    }
    mseg::Marks msOf(int m) { std::lock_guard<std::mutex> l(slotM_); return msStore_[m]; }

    // ---- SETUP LEARN: the next 16 notes become E1-E8 Note, then L1-L8 Note ----
    int learnStep_ = 0;
    void noteLearnPass()
    {
        uint8_t m[3];
        while (learnRing_.pop(m))
        {
            const uint8_t note = m[0];
            if (!getBool(up(uLearn))) continue;
            const int idx = learnStep_ < kEnv ? ep(learnStep_, eNote) : lp(learnStep_ - kEnv, lNote);   // pad order: M1-M8, E1-E4, L1-L4
            writeRealPlain(idx, (float)note);
            if (++learnStep_ >= kMods) { learnStep_ = 0; echo(up(uLearn), 0); }
        }
    }

    // ===== ASSIGN panel ============================================================================================
    const PbApi* pb_ = nullptr;
    int asMod_ = 0, asSlot_ = 0;          // the slot being edited: modulator 0-15 (env 0-7, lfo 8-15), slot 0-1
    int brTrack_ = 1;                     // the browsed track (1-based)
    bool learnArmed_ = false, watching_ = false;
    double armedAt_ = 0;
    std::vector<std::array<int, 3>> learnIgnore_;   // changes seen in the first 0.3 s after arming (as the seqs)
    // track list (POPULATE)
    int trackCount_ = 0;
    int trShown_ = 0;   // the track last brought into view (0: bring it at the next redraw)
    bool populated_ = false, populateReq_ = false;
    std::string trackType_[64], trackName_[64];
    std::vector<std::string> plugNames_[64];   // VST parameter names per plugin track
    fxt::TrackInserts trFx_[64];               // the insert effects per track (POPULATE)
    std::vector<int> trList_;                  // the TRACK rows: track numbers (then the returns ... with an effect)
    int tgtPrev_ = 128;                        // the last TARGET step (the direction of a turn)
    std::vector<uint8_t> plugAuto_[64];        // per name: 1 = automatable (API 4; user 2026-12-11: only these are listed)
    bool plugNoNames_[64] = {};                // built-in plugin: no names
    flist::List trL_, prL_;
    struct PrEntry { int inst = -1, id = -1; std::string name; };
    std::vector<PrEntry> prEntries_;           // the PARAM list without [none]
    bool listsDirty_ = true;
    int asRow_ = 0;   // the row the panel edits (0-31)
    int slotIndex() const { return asRow_; }

    void openPanel(int row)
    {
        asRow_ = std::max(0, std::min(kSlotsAll - 1, row));
        setText(titleText_, "MOD " + std::to_string(asRow_ + 1) + " TARGET", up(uAsTitle));   // as the MPC (user 2026-12-17)
        const Slot s = slotOf(slotIndex());
        if (s.t.on() && keys_.trackOf(s.t.track)) brTrack_ = keys_.trackOf(s.t.track);   // review PB-15
        learnArmed_ = false;
        echo(up(uAsLearn), 0);
        echo(up(uAsOpen), 1);
        targetFromSlot();
        centreShow();
        listsDirty_ = true;
        prShowSlot_ = true;
        trShown_ = 0;
    }
    bool prShowSlot_ = false;
    const std::string& typeOf(int track) const { static const std::string none; return track >= 1 && track <= 64 ? trackType_[track - 1] : none; }
    const fxt::TrackInserts& insOf(int track) const { static const fxt::TrackInserts none; return track >= 1 && track <= 64 ? trFx_[track - 1] : none; }
    int knobOfInst(int inst) const { return fxt::isCode(inst) ? fxt::kKnobFirst - 1 + std::max(1, fx_.insertOf(inst)) : inst == PB_INST_PROG ? 128 : (inst == PB_INST_PLUG ? 129 : std::max(0, std::min(127, inst))); }
    static int instOfKnob(int k) { return k >= fxt::kKnobFirst ? -1 : k == 128 ? PB_INST_PROG : (k == 129 ? PB_INST_PLUG : std::max(0, std::min(127, k))); }
    // the TARGET knob follows the browsed track / the slot
    void targetFromSlot()
    {
        const Slot s = slotOf(slotIndex());
        const std::string& ty = typeOf(brTrack_);
        int k = getInt(up(uAsTarget));
        const fxt::TrackInserts& ins = insOf(brTrack_);
        const bool hereFx = s.t.on() && fxt::isCode(s.t.inst) && keys_.trackOf(s.t.track) == brTrack_ && ins.at(knobOfInst(s.t.inst));
        if (hereFx) k = knobOfInst(s.t.inst);
        else if (fxt::isMaster(ty)) k = fxt::kKnobFirst + std::max(0, ins.first());
        else if (ty == "plugin") k = 129;
        else if (ty == "drum" || ty == "keygroup")
        {
            const bool here = s.t.on() && keys_.trackOf(s.t.track) == brTrack_ && !fxt::isCode(s.t.inst);
            k = here ? knobOfInst(s.t.inst) : (k >= 129 ? 128 : k);
            if (here) echo(kAsLayer, (float)layerStepOf(s.t));
        }
        else if (k >= fxt::kKnobFirst) k = 128;
        tgtPrev_ = k;
        echo(up(uAsTarget), (float)k);
        echo(up(uTargetOn), ty == "drum" || ty == "keygroup" || ins.any() ? 1.0f : 0.0f);
        targetText();
    }
    void targetText()
    {
        const std::string& ty = typeOf(brTrack_);
        const int k = getInt(up(uAsTarget));
        std::string t;
        if (k >= fxt::kKnobFirst) t = insOf(brTrack_).knobText(k);
        else if (ty == "plugin") t = "Plug";
        else if (k >= 128) t = "Prog";
        else if (ty == "keygroup") t = "KG " + std::to_string(k + 1);
        else { char b[8]; std::snprintf(b, sizeof b, "%c%02d", 'A' + k / 16, k % 16 + 1); t = b; }
        setText(targetKnobText_, t, up(uAsTarget));
        layerShow();
    }
    // ---- the PARAM list search (user 2026-12-16; common/search_kbd.h) ----
    skbd::Keyboard kbd_;
    std::string srText_;
    void searchShow()
    {
        setText(srText_, kbd_.text, kSrText);
        setDisp(kSrEmpty, kbd_.text.empty() ? 1.0f : 0.0f);
        setDisp(kKbdDig, kbd_.digits ? 1.0f : 0.0f);
    }
    void searchReset()
    {
        const bool had = !kbd_.text.empty();
        kbd_.reset();
        echo(kSrOpen, 0);
        setDisp(kKbdLit, 0);
        searchShow();
        if (had) { listsDirty_ = true; prShowSlot_ = true; }
    }
    void searchPass()
    {
        changed(kSrOpen);   // the field and DONE toggle it; nothing else to do
        bool lit = false;
        const std::string before = kbd_.text;
        if (kbd_.touch(getNormalised(kKbdX), getNormalised(kKbdY), &lit)) searchShow();
        if (lit) setDisp(kKbdLit, (float)(kbd_.lit + 1));
        if (kbd_.text != before) { listsDirty_ = true; prL_.scroll = 0; }
    }
    void panelPass()
    {
        searchPass();
        // TRACK list: a touch browses that track; the knob scrolls
        bool scroll = false;
        const int tp = trL_.touch(getNormalised(up(uTrTX)), getNormalised(up(uTrTY)), &scroll);
        if (scroll) listsDirty_ = true;
        if (tp >= 0 && tp < trackCount_) { brTrack_ = trList_[(size_t)tp]; targetFromSlot(); listsDirty_ = true; prShowSlot_ = true; }
        const int pp = prL_.touch(getNormalised(up(uPrTX)), getNormalised(up(uPrTY)), &scroll);
        if (scroll) listsDirty_ = true;
        if (pp >= 0) pickParam(pp);
        if (const int n = knobTurn(trK_, up(uTrQS))) { trL_.step(n); listsDirty_ = true; }
        if (const int n = knobTurn(prK_, up(uPrQS))) { prL_.step(n); listsDirty_ = true; }
        if (changed(up(uAsTarget))) targetEdit();
        if (changed(kAsLayer)) layerEdit();
        if (changed(up(uAsLearn)))
        {
            learnArmed_ = getBool(up(uAsLearn)) && pb_ != nullptr;
            if (!pb_) echo(up(uAsLearn), 0);
            armedAt_ = nowMs();
            learnIgnore_.clear();
        }
        if (changed(up(uAsPopulate)) && getBool(up(uAsPopulate))) { if (pb_) populateReq_ = true; else echo(up(uAsPopulate), 0); }   // lit until the fetch is done (as percSeq)
        if (changed(up(uAsCentre)) && !asFull_)   // CENTRE: one centre per target (all slots on it)
        {
            const float c = getNormalised(up(uAsCentre));
            {
                std::lock_guard<std::mutex> l(slotM_);
                const dme::Target t = slots_[slotIndex()].t;
                if (t.on()) for (Slot& s : slots_) if (s.t.same(t)) s.centre = c;
            }
            rowsChanged();
            centreText();
        }
    }
    // TARGET turned: drum = pad / Prog (browsing); keygroup = the slot's layer step
    void targetEdit()
    {
        const int k0 = getInt(up(uAsTarget)), k = fxt::snapKnob(k0, tgtPrev_, typeOf(brTrack_), insOf(brTrack_));   // empty inserts are skipped
        if (k != k0) echo(up(uAsTarget), (float)k);
        if (k == tgtPrev_) return;
        tgtPrev_ = k;
        targetText();
        listsDirty_ = true;
        prShowSlot_ = true;
    }
    // a PARAM row: 0 = [none] (clears the slot), else entry r - 1
    void pickParam(int r)
    {
        if (r == 0) { assign(dme::Target(), "-", ""); return; }
        if (r - 1 >= (int)prEntries_.size()) return;
        const PrEntry e = prEntries_[(size_t)r - 1];
        if (e.id < 0) return;   // a hint row ("use LEARN")
        const int in = storeInst(e.inst, brTrack_);
        if (in < 0) return;
        assign({keys_.keyOf(pb_, brTrack_), in, e.id}, trackLine(brTrack_, in), slotName(e.id, e.name));   // review PB-15: a key
    }
    // paramBridge's inst -> the stored one (an insert effect: its code)
    int storeInst(int pbInst, int track) { return PB_INST_IS_INSERT(pbInst) ? fx_.codeFor(pbInst, insOf(track).ins[PB_INSERT_OF(pbInst) - 1].name.c_str()) : pbInst; }
    std::string trackLine(int track, int inst) const
    {
        const std::string& ty = typeOf(track);
        std::string s = fxt::rowText(track, ty, track >= 1 && track <= 64 ? trackName_[track - 1] : std::string());
        if (fxt::isCode(inst)) return s + ": " + insOf(track).label(std::max(1, fx_.insertOf(inst)));   // "1 drum: vastFX" (user 2026-12-26)
        if (inst == PB_INST_PROG && ty != "cv") s += " Prog";
        else if (inst >= 0 && inst < 128 && ty == "keygroup") s += " KG " + std::to_string(inst + 1);
        else if (inst >= 0 && inst < 128) { char b[8]; std::snprintf(b, sizeof b, " %c%02d", 'A' + inst / 16, inst % 16 + 1); s += b; }
        return s;
    }
    // the slot gets a target; the centre is the target's present value, or the centre of another slot on it
    std::vector<std::pair<dme::Target, float>> restore_;   // targets that lost their last slot: send the centre once
    void assign(const dme::Target& t, const std::string& line1, const std::string& line2)
    {
        if (asFull_) return;   // MATRIX full: ASSIGN makes nothing (user 2026-12-18)
        if (asPendMod_ >= 0)   // ASSIGN on a modulator page: the row is made at the first pick (user 2026-12-18)
        {
            if (!t.on()) return;
            { std::lock_guard<std::mutex> l(slotM_); slots_[slotIndex()].c = mmx::RowCfg(); slots_[slotIndex()].c.src = (uint8_t)(asPendMod_ + 1); }
            asPendMod_ = -1;
            setText(titleText_, "MOD " + std::to_string(asRow_ + 1) + " TARGET", up(uAsTitle));
        }
        float centre = 0.5f;
        bool shared = false;
        if (t.on())
        {
            std::lock_guard<std::mutex> l(slotM_);
            for (int j = 0; j < kSlotsAll; ++j) if (j != slotIndex() && slots_[j].t.same(t)) { centre = slots_[j].centre; shared = true; break; }
        }
        if (t.on() && !shared && pb_)
        {
            float v = 0.5f;
            const int id = t.id & kAllLayers ? layerId(t.id, 1) : t.id;
            if (id > 0 && keys_.trackOf(t.track) && pb_->get(keys_.trackOf(t.track), fx_.pb(t.inst), id, &v) == 0) centre = std::max(0.0f, std::min(1.0f, v));
        }
        {
            std::lock_guard<std::mutex> l(slotM_);
            Slot& s = slots_[slotIndex()];
            const dme::Target old = s.t;
            const float oldC = s.centre;
            s.t = t; s.centre = centre; s.line1 = t.on() ? line1 : "-"; s.line2 = t.on() ? line2 : "";
            if (old.on() && !old.same(t))
            {
                bool still = false;
                for (const Slot& o : slots_) if (o.t.same(old)) still = true;
                if (!still) restore_.push_back({old, oldC});
            }
        }
        resend_.fetch_or(1u << slotIndex(), std::memory_order_release);   // this slot's value goes out again (send thread)
        if (!t.on()) asFreeIfBare();
        rowsChanged();
        listsDirty_ = true;
        centreShow();
    }
    void centreShow()
    {
        const Slot s = slotOf(slotIndex());
        echoNorm(up(uAsCentre), s.centre);
        centreText();
    }
    void centreText()
    {
        const Slot s = slotOf(slotIndex());
        setDisp(up(uCentreOn), s.t.on() && !asFull_ ? 1.0f : 0.0f);   // no target or MATRIX full: no CENTRE knob
        std::string t = "-";
        if (s.t.on())
        {
            char b[48] = {0};
            const int id = s.t.id & kAllLayers ? layerId(s.t.id, 1) : s.t.id;
            if (pb_ && id > 0 && keys_.trackOf(s.t.track) && pb_->display(keys_.trackOf(s.t.track), fx_.pb(s.t.inst), id, getNormalised(up(uAsCentre)), b, sizeof b) == 0 && b[0]) t = b;
            else { std::snprintf(b, sizeof b, "%.2f", getNormalised(up(uAsCentre))); t = b; }
        }
        setText(centreText_, t, up(uAsCentre));
    }

    // ---- POPULATE: the track list and the plugin parameter names (as the seqs: only on request) ----
    void fetchPass()
    {
        if (!populateReq_) return;
        populateReq_ = false;
        const int n = std::min(64, pb_->track_count());
        for (int t = 1; t <= n; ++t)
        {
            char ty[16] = {0}, pn[64] = {0};
            if (pb_->track_info(t, ty, sizeof ty, pn, sizeof pn) != 0) { trackType_[t - 1] = "other"; trackName_[t - 1].clear(); continue; }
            trackType_[t - 1] = ty;
            trackName_[t - 1] = pn[0] ? pn : ty;
            plugNames_[t - 1].clear();
            plugAuto_[t - 1].clear();
            plugNoNames_[t - 1] = false;
            if (std::strcmp(ty, "plugin") == 0 && std::strcmp(pn, "(empty)") != 0)
            {
                const int np = pb_->plug_param_count(t);
                if (np < 0) plugNoNames_[t - 1] = true;
                for (int k = 0; k < np && k < 4096; ++k)
                {
                    char nm[64] = {0};
                    pb_->plug_param_name(t, k, nm, sizeof nm);
                    plugNames_[t - 1].push_back(nm);
                    // only automatable parameters are targets (user 2026-12-11); API 3 or -1 (unknown): shown
                    plugAuto_[t - 1].push_back(pb_->version >= 4 && pb_->plug_param_automatable(t, k) == 0 ? 0 : 1);
                }
            }
        }
        fxt::fetchAll(pb_, n, trackType_, trackName_, trFx_, trList_);   // insert effects; returns ... with one
        trackCount_ = (int)trList_.size();
        populated_ = true;
        ++popGen_;   // review DM-3: the lists are made again
        echo(up(uAsPopulate), 0);
        buildLayers();
        if (fxt::rowOf(trList_, brTrack_) < 0) brTrack_ = 1;
        targetFromSlot();
        listsDirty_ = true;
        prShowSlot_ = true;
    }
    // the PARAM list entries for the browsed track and TARGET
    // review DM-3 (user 2026-12-19): the list is made again only when what it depends on changes (track, its type,
    // PAD / KG, LAYER, the search text, a POPULATE, the layer table); a scroll step or a panel knob reuses it
    struct EntriesKey { int track = -1, tgt = -1, layer = -1; unsigned pop = 0; bool layers = false; std::string type, search; int own = -1; };
    EntriesKey entriesKey_;
    std::vector<PrEntry> entriesCache_;
    bool entriesValid_ = false;
    unsigned popGen_ = 0;   // +1 at each POPULATE
    unsigned entriesBuilds_ = 0;   // how often the list was made (the tests read it)
    // the row's program-level target on the browsed track, if that is a CV track (LEARN can give one that is not a CV Out)
    int cvOwn()
    {
        if (typeOf(brTrack_) != "cv") return -1;
        const Slot s = slotOf(slotIndex());
        return s.t.on() && s.t.inst == PB_INST_PROG && keys_.trackOf(s.t.track) == brTrack_ ? s.t.id : -1;
    }
    void buildEntries(std::vector<PrEntry>& e)
    {
        EntriesKey k;
        k.track = brTrack_; k.tgt = getInt(up(uAsTarget)); k.layer = getInt(kAsLayer); k.pop = popGen_;
        k.layers = layersReady_.load(); k.type = typeOf(brTrack_); k.search = kbd_.text; k.own = cvOwn();
        const bool same = entriesValid_ && k.track == entriesKey_.track && k.tgt == entriesKey_.tgt && k.layer == entriesKey_.layer
                          && k.pop == entriesKey_.pop && k.layers == entriesKey_.layers && k.type == entriesKey_.type && k.search == entriesKey_.search && k.own == entriesKey_.own;
        if (!same)
        {
            buildEntriesNow(entriesCache_);
            entriesKey_ = k; entriesValid_ = true;
            ++entriesBuilds_;
        }
        if (&e != &entriesCache_) e = entriesCache_;
    }
    void buildEntriesNow(std::vector<PrEntry>& e)
    {
        e.clear();
        const std::string& ty = typeOf(brTrack_);
        const int ti = brTrack_ - 1;
        if (getInt(up(uAsTarget)) >= fxt::kKnobFirst)   // an insert effect: its parameters that can be automated
        {
            const fxt::Insert* x = insOf(brTrack_).at(getInt(up(uAsTarget)));
            if (!x) { e.push_back({-1, -1, "empty"}); return; }
            for (int k = 0; k < (int)x->params.size(); ++k) if (x->autom[(size_t)k]) e.push_back({x->inst, PB_PLUG_ID_BASE + k, x->params[(size_t)k]});
            if (e.empty()) { e.push_back({-1, -1, "no targets"}); return; }
            searchFilter(e);
            return;
        }
        if (ty == "plugin")
        {
            if (trackName_[ti] == "(empty)") { e.push_back({-1, -1, "empty"}); return; }
            if (plugNoNames_[ti]) { e.push_back({-1, -1, "built-in: use LEARN"}); return; }
            for (int k = 0; k < (int)plugNames_[ti].size(); ++k)
                if (k >= (int)plugAuto_[ti].size() || plugAuto_[ti][k]) e.push_back({PB_INST_PLUG, PB_PLUG_ID_BASE + k, plugNames_[ti][k]});
            if (e.empty() && !plugNames_[ti].empty()) e.push_back({-1, -1, "no targets"});   // user 2026-12-11: none automatable
            searchFilter(e);
            return;
        }
        if ((ty == "drum" || ty == "keygroup") && pb_ && pb_->version >= 6 && instOfKnob(getInt(up(uAsTarget))) != PB_INST_PROG)
        {
            // a pad / keygroup: LAYER 0 its own parameters, 1-8 one layer's, 9 all layers at once (user 2026-12-16)
            buildLayers();
            const int inst = instOfKnob(getInt(up(uAsTarget)));
            const int L = getInt(kAsLayer);
            if (L == 0)
            {
                for (int id = 0; id < 4096; ++id)
                {
                    const int f = pb_->param_flags(id);
                    if (f < 0) continue;
                    const bool padList = (f & PB_PF_LISTED) && id >= 512 && id <= 553;   // today's pad list (drums)
                    if (pbl::safeLists(pb_) ? (!pbl::ok(pb_, ty.c_str(), inst, id) || (f & PB_PF_LAYER))   // API 9: the safe lists (2026-12-20)
                        : (!padList && !((f & PB_PF_INSTRUMENT) && !(f & PB_PF_LAYER)))) continue;
                    char nm[96] = {0};
                    pb_->param_name(id, nm, sizeof nm, nullptr, nullptr);
                    std::string s = nm[0] ? nm : "id " + std::to_string(id);
                    if (s.find('%') != std::string::npos) s = "id " + std::to_string(id);
                    e.push_back({inst, id, s});
                }
            }
            else
                for (size_t f = 0; f < fams_.size(); ++f)
                {
                    const int id = L == 9 ? fams_[f][0] : fams_[f][L - 1];
                    if (id && pbl::ok(pb_, ty.c_str(), inst, id)) e.push_back({inst, L == 9 ? (id | kAllLayers) : id, famNames_[f]});
                }
            searchFilter(e);
            return;
        }
        if ((ty == "drum" || ty == "keygroup") && pb_)
        {
            const int inst = instOfKnob(getInt(up(uAsTarget)));
            if (inst == PB_INST_PROG && pbl::safeLists(pb_))   // API 9: paramBridge's program list (2026-12-20)
            {
                pbl::progList(pb_, ty.c_str(), [&](int id, const std::string& n) { e.push_back({inst, id, n}); });
                searchFilter(e);
                return;
            }
            for (int i = 0; i < pb_->param_table_count(); ++i)
            {
                int id = 0; const char* nm = nullptr;
                pb_->param_table_entry(i, &id, &nm, nullptr, nullptr);
                const bool pad = id >= 512 && id <= 553;
                if (inst < 128 ? !pad : pad) continue;
                std::string s = nm ? nm : std::to_string(id);
                if (s.find('%') != std::string::npos) s = "id " + std::to_string(id);   // an unnamed MPC parameter
                e.push_back({inst, id, s});
            }
            searchFilter(e);
            return;
        }
        if (ty == "cv")   // user 2026-12-28
        {
            pbl::cvList(pb_, cvOwn(), [&](int id, const std::string& n) { e.push_back({PB_INST_PROG, id, n}); });
            searchFilter(e);
            return;
        }
        // MIDI, audio: LEARN only (as the seqs); the slot's learned parameter if it is on this track
        const Slot s = const_cast<DriftMod*>(this)->slotOf(slotIndex());
        if (s.t.on() && keys_.trackOf(s.t.track) == brTrack_ && !fxt::isCode(s.t.inst)) e.push_back({s.t.inst, s.t.id, s.line2});
        else e.push_back({-1, -1, "use LEARN"});
    }
    // the search keeps the entries whose name contains the text (any case); none: the list is empty and the dim
    // "no match" label shows (user 2026-12-16)
    bool noMatch_ = false;
    void searchFilter(std::vector<PrEntry>& e)
    {
        noMatch_ = false;
        if (kbd_.text.empty()) return;
        std::vector<PrEntry> k;
        for (const PrEntry& x : e) if (x.id >= 0 && skbd::matches(x.name, kbd_.text)) k.push_back(x);
        noMatch_ = k.empty();
        e.swap(k);
    }
    void listsPass()
    {
        if (!listsDirty_) return;
        listsDirty_ = false;
        // TRACK
        trL_.rows = kTrRows;
        trL_.count = populated_ ? trackCount_ : 1;
        // the picked track comes into view when it changes, when the panel opens and at the first POPULATE; else the list
        // stays where the finger or the Q-Link put it
        const int trKey = populated_ ? brTrack_ : -brTrack_;
        const int brRow = populated_ ? fxt::rowOf(trList_, brTrack_) : brTrack_ - 1;
        if (trKey != trShown_) { trShown_ = trKey; trL_.show(std::max(0, brRow)); }
        trL_.clampScroll();
        for (int r = 0; r < kTrRows; ++r)
        {
            const int t = trL_.scroll + r;
            std::string s;
            if (!populated_) s = r == 0 ? "touch POPULATE" : "";
            else if (t < trackCount_) { const int n = trList_[(size_t)t]; s = fxt::rowText(n, trackType_[n - 1], trackName_[n - 1]); }
            setText(trRowText_[r], s, up(uTrRow0 + r));
            setDisp(up(uTrSel0 + r), populated_ && t == brRow ? 1.0f : 0.0f);
        }
        float bx[kBar], by[kBar];
        trL_.bar(bx, by);
        for (int p = 0; p < kBar; ++p) { setDispN(up(uTrBar0 + 2 * p), bx[p]); setDispN(up(uTrBar0 + 2 * p + 1), by[p]); }
        // PARAM: [none] + entries
        noMatch_ = false;
        buildEntries(prEntries_);
        setDisp(kSrNoMatch, noMatch_ ? 1.0f : 0.0f);
        const Slot s = slotOf(slotIndex());
        int hi = s.t.on() ? -1 : 0;
        for (int k = 0; k < (int)prEntries_.size() && s.t.on(); ++k)
            if (keys_.trackOf(s.t.track) == brTrack_ && prEntries_[k].inst == fx_.pb(s.t.inst) && prEntries_[k].id == s.t.id) { hi = k + 1; break; }
        prL_.rows = kPrRows;
        prL_.count = (int)prEntries_.size() + 1;
        if (prShowSlot_) { prShowSlot_ = false; prL_.scroll = hi > 0 ? hi : 0; }
        prL_.clampScroll();
        for (int r = 0; r < kPrRows; ++r)
        {
            const int k = prL_.scroll + r;
            const std::string t = k == 0 ? "[none]" : (k - 1 < (int)prEntries_.size() ? prEntries_[(size_t)k - 1].name : "");
            setText(prRowText_[r], t, up(uPrRow0 + r));
            setDisp(up(uPrSel0 + r), k == hi && k < prL_.count ? 1.0f : 0.0f);
        }
        prL_.bar(bx, by);
        for (int p = 0; p < kBar; ++p) { setDispN(up(uPrBar0 + 2 * p), bx[p]); setDispN(up(uPrBar0 + 2 * p + 1), by[p]); }
        char b[32];
        std::snprintf(b, sizeof b, "%d / %d", trL_.scroll + 1, std::max(1, trL_.count));
        setText(trQsText_, b, up(uTrQS));
        std::snprintf(b, sizeof b, "%d / %d", prL_.scroll + 1, prL_.count);
        setText(prQsText_, b, up(uPrQS));
    }
    void setDispN(int i, float n) { if (getNormalised(i) == n && lastSeen_[i] == n) return; echoNorm(i, n); }

    // ---- LEARN in the panel (paramBridge watch, every 50 ms) ----
    void learnPass()
    {
        if (!learnArmed_) { if (watching_) { pb_->watch_end(); watching_ = false; } return; }
        if (!watching_) { if (pb_->watch_begin() >= 0) watching_ = true; return; }
        int tr = 0, in = 0, pid = 0;
        float val = 0;
        const int rc = pb_->watch_poll(&tr, &in, &pid, &val);
        if (rc == -1) { pb_->watch_begin(); return; }
        if (rc != 1) return;
        char ty[16] = {0}, pn[64] = {0};
        if (tr > 64) return;   // past the TRACK list
        if (pb_->track_info(tr, ty, sizeof ty, pn, sizeof pn) != 0 && fxt::api(pb_)) pb_->track_any(tr, ty, sizeof ty, pn, sizeof pn, nullptr);   // a return ...
        if (in == PB_INST_PLUG && std::strcmp(pn, "driftMod") == 0) return;   // driftMod's own knobs
        const bool isFx = PB_INST_IS_INSERT(in);
        // changes in the first 0.3 s after arming are noise and stay ignored (as the seqs, user 2026-11-29)
        const std::array<int, 3> key = {tr, in, pid};
        if (nowMs() - armedAt_ < 300.0) { learnIgnore_.push_back(key); return; }
        for (auto& k : learnIgnore_) if (k == key) return;
        char nm[64] = {0};
        if (in == PB_INST_PLUG) pb_->plug_param_name(tr, pid - PB_PLUG_ID_BASE, nm, sizeof nm);
        else if (isFx) pb_->insert_param_name(tr, PB_INSERT_OF(in), pid - PB_PLUG_ID_BASE, nm, sizeof nm);
        else if (pb_->version >= 3) pb_->param_name(pid, nm, sizeof nm, nullptr, nullptr);
        std::string name = nm[0] ? std::string(nm) : (in == PB_INST_PLUG || isFx ? "Param " + std::to_string(pid - PB_PLUG_ID_BASE) : "id " + std::to_string(pid));
        if (tr >= 1 && tr <= 64) { trackType_[tr - 1] = ty; trackName_[tr - 1] = pn[0] ? pn : ty; }   // review PB-15: also a stale entry
        if (isFx)
        {
            fxt::fetch(pb_, tr, trFx_[tr - 1]);   // also an effect loaded after POPULATE
            in = storeInst(in, tr);
            if (in < 0) return;
            if (populated_ && fxt::rowOf(trList_, tr) < 0) populateReq_ = true;   // a return ... that had no effect
        }
        brTrack_ = tr;
        trShown_ = 0;
        if (in >= 0 && in < 128 && layerOfId(pid) > 0) { const size_t sp = name.find(' ', 6); if (sp != std::string::npos) name = name.substr(sp + 1); }
        assign({keys_.keyOf(pb_, tr), in, pid}, trackLine(tr, in), slotName(pid, name));   // review PB-15: a key
        learnArmed_ = false;
        echo(up(uAsLearn), 0);
        pb_->watch_end(); watching_ = false;
        targetFromSlot();
        prShowSlot_ = true;
    }

    // ---- layers: the "Layer n ..." families (one id per layer); LAYER picks one (user 2026-12-16) ----
    std::array<int8_t, 4096> layerOf_{};
    std::array<int16_t, 4096> famOf_{};
    std::vector<std::array<int16_t, 8>> fams_;
    std::vector<std::string> famNames_;   // a family's name without "Layer n " (the LAYER lists, user 2026-12-16)
    std::atomic<bool> layersReady_{false};   // set after the table (the send thread reads it)
    // LAYER (user 2026-12-16): the step of a target: 0 pad / keygroup (or Prog), 1-8 layer n, 9 all layers
    int layerStepOf(const dme::Target& t) const
    {
        if (t.inst == PB_INST_PROG || fxt::isCode(t.inst)) return 0;
        if (t.id & kAllLayers) return 9;
        return layerOfId(t.id);
    }
    // the slot's second line: "L1 Start", "All Layers Start", or the plain name
    std::string slotName(int id, const std::string& name) const
    {
        if (id & kAllLayers) return "All Layers " + name;
        const int n = layerOfId(id);
        return n ? "L" + std::to_string(n) + " " + name : name;
    }
    std::string layerText_ = "-";
    void layerShow()
    {
        const std::string& ty = typeOf(brTrack_);
        const bool on = (ty == "drum" || ty == "keygroup") && getInt(up(uAsTarget)) < 128;
        setDisp(kLayerOn, on ? 1.0f : 0.0f);
        const int L = getInt(kAsLayer);
        setText(layerText_, L == 0 ? (ty == "keygroup" ? "Keygroup" : "Pad") : L == 9 ? "All Layers" : "Layer " + std::to_string(L), kAsLayer);
    }
    // LAYER turned: the list follows; a slot on a layer parameter of this pad / keygroup moves to that layer (as the
    // keygroup Target did; user 2026-11-29)
    void layerEdit()
    {
        layerShow();
        listsDirty_ = true;
        prL_.scroll = 0;
        const Slot s = slotOf(slotIndex());
        const int L = getInt(kAsLayer);
        const int inst = instOfKnob(getInt(up(uAsTarget)));
        if (!s.t.on() || keys_.trackOf(s.t.track) != brTrack_ || s.t.inst != inst || layerOfId(s.t.id) == 0 || L == 0) return;
        const int base = s.t.id & (kAllLayers - 1);
        dme::Target t = s.t;
        t.id = L == 9 ? (layerId(base, 1) | kAllLayers) : layerId(base, L);
        const int fam = famOf_[base];
        assign(t, s.line1, slotName(t.id, fam >= 0 ? famNames_[(size_t)fam] : s.line2));
    }
    void buildLayers()
    {
        if (layersReady_ || !pb_ || pb_->version < 3) return;
        famOf_.fill(-1);
        std::vector<std::string> keys;
        for (int id = 0; id < 4096; ++id)
        {
            char nm[96] = {0};
            int n = 0, pos = 0;
            if (pb_->param_name(id, nm, sizeof nm, nullptr, nullptr) != 0) continue;
            if (std::sscanf(nm, "Layer %d %n", &n, &pos) != 1 || n < 1 || n > 8 || pos <= 0) continue;
            const std::string key = nm + pos;
            int f = -1;
            for (int k = 0; k < (int)keys.size(); ++k) if (keys[k] == key) { f = k; break; }
            if (f < 0) { f = (int)keys.size(); keys.push_back(key); fams_.push_back({}); famNames_.push_back(key); }
            if (fams_[f][n - 1] == 0) fams_[f][n - 1] = (int16_t)id;
            layerOf_[id] = (int8_t)n;
            famOf_[id] = (int16_t)f;
        }
        layersReady_ = true;
    }
    int layerOfId(int id) const { id &= kAllLayers - 1; return layersReady_ && id >= 0 && id < 4096 ? layerOf_[id] : 0; }
    int layerId(int id, int layer) const
    {
        id &= kAllLayers - 1;
        if (!layersReady_ || id < 0 || id >= 4096 || famOf_[id] < 0) return id;
        const int r = fams_[famOf_[id]][layer - 1];
        return r ? r : id;
    }
    // ===== mix and send (every 10 ms, only changes; user 2026-12-09; CV Out every audio block, user 2026-12-28) =====
    float lastVal_[kSlotsAll];
    dme::Target lastKey_[kSlotsAll];
    // review DM-1: true when every set() was queued (0 = the queue was full and the change is lost)
    // review PB-15: t.track is a key (common/track_keys.h); a gone track sends nothing and counts as not sent (the value
    // goes out when the track is back)
    bool pbSend(const dme::Target& t, float v)
    {
        const int tr = keys_.trackOf(t.track);
        if (!tr) return false;
        bool ok = true;
        if (t.id & kAllLayers) { for (int n = 1; n <= 8; ++n) ok = (pb_->set(tr, t.inst, layerId(t.id, n), v) == 1) && ok; }
        else ok = pb_->set(tr, fx_.pb(t.inst), t.id, v) == 1;
        return ok;
    }
    // the rows in a compact form for the 10 ms pass, rebuilt when a row changed (rowsGen_): no locks, no strings, no
    // allocation per tick. lead[j]: the first row on the same target (its value is sent); next[j]: the next one on it.
    struct RowRt { dme::Target t; float centre = 0.5f; dmx::RowCfg c; int8_t lead = -1, next = -1; };
    std::array<RowRt, kSlotsAll> rt_;
    unsigned rtGen_ = 0;
    void rebuildRt()
    {
        {
            std::lock_guard<std::mutex> l(slotM_);
            for (int j = 0; j < kSlotsAll; ++j) { rt_[(size_t)j].t = slots_[(size_t)j].t; rt_[(size_t)j].centre = slots_[(size_t)j].centre; rt_[(size_t)j].c = slots_[(size_t)j].c; }
        }
        for (int j = 0; j < kSlotsAll; ++j) { rt_[(size_t)j].lead = -1; rt_[(size_t)j].next = -1; }
        for (int j = 0; j < kSlotsAll; ++j)
        {
            RowRt& r = rt_[(size_t)j];
            if (!r.t.on() || r.lead >= 0) continue;
            r.lead = (int8_t)j;
            int last = j;
            for (int k = j + 1; k < kSlotsAll; ++k)
                if (rt_[(size_t)k].t.on() && rt_[(size_t)k].t.same(r.t)) { rt_[(size_t)k].lead = (int8_t)j; rt_[(size_t)last].next = (int8_t)k; last = k; }
        }
        rtGen_ = rowsGen_.load();
        bool cv = false;
        for (int j = 0; j < kSlotsAll; ++j) cv |= rt_[(size_t)j].lead == j && pbl::isCvOut(rt_[(size_t)j].t.inst, rt_[(size_t)j].t.id);
        cv_.on.store(cv, std::memory_order_release);
    }
    // the sources as 0..1 (a BIPOLAR modulator enters as 0..1, user 2026-12-17)
    void readSources(float* x) const
    {
        x[0] = 0.0f;
        for (int m = 0; m < kMods; ++m)
        {
            const bool bip = m < kEnv ? getBool(ep(m, eBipolar)) : getBool(lp(m - kEnv, lBipolar));
            x[m + 1] = dmx::srcValue(out_[m].load(std::memory_order_relaxed), bip);
        }
    }
    // the value of lead row j: the centre and the rows on its target, sent when it changed enough: by 1/1000 (review
    // DM-16, user 2026-12-19: the 0-1000 scale of our seqs), a CV Out by 1 mV (5 V range); 0 and 1 always go out
    void sendRow(int j, const float* x)
    {
        const RowRt& lead = rt_[(size_t)j];
        float v = lead.centre;
        for (int k = j; k >= 0; k = rt_[(size_t)k].next)
        {
            const dmx::RowCfg& c = rt_[(size_t)k].c;
            if (c.src) v += dmx::rowOut(c, x[c.src], x[c.via]);
        }
        v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        if (!lastKey_[j].same(lead.t)) { lastKey_[j] = lead.t; lastVal_[j] = -1.0f; }
        if (v == lastVal_[j]) return;
        if (pbl::isCvOut(lead.t.inst, lead.t.id) ? dcv::tooSmall(v, lastVal_[j])
                                                 : lastVal_[j] >= 0.0f && std::fabs(v - lastVal_[j]) < 0.001f && v != 0.0f && v != 1.0f) return;
        if (pbSend(lead.t, v)) lastVal_[j] = v;   // review DM-1: a lost value is sent again next pass
    }
    // between two ticks: only the CV Out targets (the send thread; the rows as the last tick made them)
    void sendCvPass()
    {
        if (rtGen_ != rowsGen_.load()) return;   // the rows change: the next tick takes them
        float x[kMods + 1];
        readSources(x);
        for (int j = 0; j < kSlotsAll; ++j)
            if (rt_[(size_t)j].lead == j && pbl::isCvOut(rt_[(size_t)j].t.inst, rt_[(size_t)j].t.id)) sendRow(j, x);
    }
    void sendPass()
    {
        if (const uint32_t r = resend_.exchange(0, std::memory_order_acquire))
            for (int j = 0; j < kSlotsAll; ++j) if (r & (1u << j)) lastVal_[j] = -1.0f;
        if (rtGen_ != rowsGen_.load()) rebuildRt();
        std::vector<std::pair<dme::Target, float>> rest;
        { std::lock_guard<std::mutex> l(slotM_); if (!restore_.empty()) rest.swap(restore_); }
        float x[kMods + 1];
        readSources(x);
        const uint32_t goneRows = fxGoneRows_.load(std::memory_order_acquire);
        // first: a target without rows gets its centre once (not when an All Layers row still covers it)
        for (auto& r : rest)
        {
            bool used = false;
            for (int j = 0; j < kSlotsAll; ++j) if (rt_[(size_t)j].t.on() && covers(rt_[(size_t)j].t, r.first)) used = true;
            if (!used && !pbSend(r.first, r.second)) { std::lock_guard<std::mutex> l(slotM_); restore_.push_back(r); }   // again next pass
        }
        for (int j = 0; j < kSlotsAll; ++j)
        {
            const RowRt& lead = rt_[(size_t)j];
            if (lead.lead != j) continue;   // no target, or not the first row on it
            if (goneRows >> j & 1u) { lastVal_[j] = -1.0f; continue; }   // its insert has another effect: nothing is sent
            sendRow(j, x);
        }
    }
    // does slot target a write parameter r? (the same target, or an All Layers target of r's family)
    bool covers(const dme::Target& a, const dme::Target& r) const
    {
        if (a.same(r)) return true;
        if (a.track != r.track || a.inst != r.inst || !(a.id & kAllLayers)) return false;
        const int ra = r.id & (kAllLayers - 1), aa = a.id & (kAllLayers - 1);
        return layersReady_ && ra < 4096 && aa < 4096 && famOf_[ra] >= 0 && famOf_[ra] == famOf_[aa];
    }

    // ===== pictures, texts, OVERVIEW ===============================================================================
    int sweepCol_ = -1;
    double sweepT0_ = 0;
    void clearPicture() { for (int c = 0; c < kLCols; ++c) setDisp(up(uLCol0 + c), (float)(colFrame(0.0f, getBool(lp(lsel(), lBipolar))))); sweepCol_ = -1; }
    static int colFrame(float v, bool bipolar)   // v -1..1 -> frame: Bipolar frames first, then Unipolar
    {
        const int lv = (int)std::lround((std::max(-1.0f, std::min(1.0f, v)) * 0.5f + 0.5f) * (kLLevels - 1));
        return (bipolar ? 0 : kLLevels) + lv;
    }
    static bool periodic(int s) { return s <= mshape::kSquare || s >= mshape::kExpRamp; }
    void displayPass(int tick)
    {
        listsPass();
        const int li = lsel(), ei = esel();
        // LFO picture: periodic shapes drawn over 2 s (SYNC: 1 bar); the others as they run (a sweep)
        const int sh = getInt(lp(li, lShape));
        const bool bip = getBool(lp(li, lBipolar));
        if (periodic(sh))
        {
            if (picDirty_)
            {
                picDirty_ = false;
                const int sl = spSlot(sh);
                const float sp = sl >= 0 ? get(lp(li, lSP0 + sl)) : 0.0f, ph = get(lp(li, lPhase)) / 360.0f;
                const double cycles = getBool(lp(li, lSync)) ? 4.0 / mshape::divBeats(getInt(lp(li, lDiv)), 4.0) : 2.0 * get(lp(li, lRate));
                mshape::Core c;
                for (int j = 0; j < kLCols; ++j)
                {
                    c.ph = std::fmod((j + 0.5) / kLCols * cycles, 1.0);
                    setDisp(up(uLCol0 + j), (float)colFrame(c.value(sh, ph, sp), bip));
                }
            }
        }
        else
        {
            picDirty_ = false;
            const double now = nowMs();
            const double span = getBool(lp(li, lSync)) ? 4.0 / std::max(0.1, (double)tempoGuess_) * 60.0 * 1000.0 : 2000.0;
            if (sweepCol_ < 0) sweepT0_ = now;
            const int col = (int)(std::fmod(now - sweepT0_, span) / span * kLCols);
            const float v = lfoRaw_[li].load(std::memory_order_relaxed);
            if (sweepCol_ < 0) sweepCol_ = col;
            int c = sweepCol_;
            while (c != col) { c = (c + 1) % kLCols; setDisp(up(uLCol0 + c), (float)colFrame(v, bip)); }
            sweepCol_ = col;
        }
        // envelope canvas. Review C-2 audit (user 2026-12-19): while a finger is on the canvas the skin hides the 150 columns
        // (E Drag; each touch move made the MPC redraw them: 82 % of a core measured) and they are drawn on release
        if (et_.down != eDragShown_) { eDragShown_ = et_.down; setDisp(kEDrag, et_.down ? 1.0f : 0.0f); }
        if (canvasDirty_ && !et_.down)
        {
            canvasDirty_ = false;
            dme::EnvSet e;
            { std::lock_guard<std::mutex> l(slotM_); e = envStore_[ei]; }
            const bool eb = getBool(ep(ei, eBipolar));
            for (int c = 0; c < kECols; ++c)
            {
                const float y = dme::envShape(e, e.n, (c + 0.5f) / kECols);
                setDisp(up(uECol0 + c), (float)((eb ? kELevels : 0) + (int)std::lround(std::max(0.0f, std::min(1.0f, y)) * (kELevels - 1))));
            }
        }
        if (tick % 5 == 0)   // the playhead under the canvas: 20 times per second at most
        {
            const float h = envRun_[ei].load() ? envPh_[ei].load() : 0.0f;
            if (std::fabs(h - getNormalised(up(uEHead))) > 0.002f) echoNorm(up(uEHead), h);
            const int mi = msel();   // the MSEG editor's playhead: the shown MSEG while it runs
            editor_.head(envRun_[mi].load(), envPh_[mi].load());
        }
        if (slotTextDirty_) { slotTextDirty_ = false; matrixLines(); }   // also the ASSIGN 1 / 2 targets
    }
    std::atomic<float> tempoGuess_{120.0f};

    // ===== pad colours (as driftLoop; measured protocol, notes/memory mpc-pad-colour-protocol) =====================
    std::atomic<double> seenAt_{-1e9};
    static std::atomic<void*>& padOwner() { static std::atomic<void*> o{nullptr}; return o; }
    static std::atomic<double>& padOwnerSeen() { static std::atomic<double> t{-1e9}; return t; }
    int padFd_ = -1;
    double padFdCheck_ = -1e9, padFull_ = 0, padSeenBump_ = 0, padTouchUntil_ = 0;
    uint32_t padSent_[16] = {};
    bool padValid_[16] = {};
    double padLastWrite_[16] = {};
    // review DM-10 / DL-9: one handle is checked with 3 system calls; the search over all handles runs only while none
    // is known, and the known one is checked again before writing (the app can reuse a handle number for another file)
    static bool isPadFd(int fd)
    {
#ifdef __linux__
            char link[48], path[128];
            std::snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
            const ssize_t n = readlink(link, path, sizeof path - 1);
            if (n <= 0) return false;
            path[n] = 0;
            if (std::strncmp(path, "/dev/snd/midiC", 14) != 0) return false;
            const int fl = fcntl(fd, F_GETFL);
            if (fl < 0 || (fl & O_ACCMODE) == O_RDONLY) return false;
            snd_rawmidi_info inf;
            std::memset(&inf, 0, sizeof inf);
            if (ioctl(fd, SNDRV_RAWMIDI_IOCTL_INFO, &inf) != 0) return false;
            if (inf.stream == SNDRV_RAWMIDI_STREAM_OUTPUT && inf.subdevice == 0 && std::strstr((const char*)inf.name, "MPC")) return true;
        return false;
#else
        (void)fd;
        return false;
#endif
    }
    static int findPadFd()
    {
#ifdef __linux__
        for (int fd = 3; fd < 1024; ++fd) if (isPadFd(fd)) return fd;
#endif
        return -1;
    }
    static uint32_t rgb(int r, int g, int b) { return (uint32_t)(r << 16 | g << 8 | b); }
    uint32_t padColour(int pad) const
    {
        if (pad < kM) return envRun_[pad].load(std::memory_order_relaxed) ? rgb(55, 76, 27) : 0;    // MSEGs: lime (user 2026-12-13)
        if (pad < kEnv) return envRun_[pad].load(std::memory_order_relaxed) ? rgb(76, 48, 0) : 0;  // envelopes: amber
        const float l = lfoLevel_[pad - kEnv].load(std::memory_order_relaxed);                    // LFOs: cyan x gate level
        if (l <= 0.001f) return 0;
        const float q = std::ceil(l * 8.0f) / 8.0f;   // 8 brightness steps: fewer writes
        return rgb(0, (int)std::lround(67 * q), (int)std::lround(76 * q));
    }
    void padPass()
    {
        const double t = nowMs();
        if (t - padSeenBump_ >= 500.0) { padSeenBump_ = t; echo(kSeen, getNormalised(kSeen) < 0.5f ? 1.0f : 0.0f); }   // heartbeat
        const bool visible = t - seenAt_.load(std::memory_order_relaxed) < 1200.0;
        std::atomic<void*>& owner = padOwner();
        if (!visible) { void* me = this; owner.compare_exchange_strong(me, nullptr); for (bool& b : padValid_) b = false; return; }
        const double mine = seenAt_.load(std::memory_order_relaxed);
        if (owner.load() != this)
        {
            if (owner.load() != nullptr && mine <= padOwnerSeen().load() + 1.0) return;
            owner.store(this);
            for (bool& b : padValid_) b = false;
        }
        padOwnerSeen().store(mine);
        if (t - padFdCheck_ >= 2000.0 || padFd_ < 0)
        {
            if (t - padFdCheck_ >= 2000.0) { padFdCheck_ = t; padFd_ = padFd_ >= 0 && isPadFd(padFd_) ? padFd_ : findPadFd(); }
            if (padFd_ < 0) return;
        }
        if (t - padFull_ >= 1000.0) { padFull_ = t; for (bool& b : padValid_) b = false; }
        const uint32_t held = padHeld_.load(std::memory_order_relaxed);
        if (padTouched_.exchange(0, std::memory_order_relaxed)) padTouchUntil_ = t + 400.0;
        const bool hot = held != 0 || t < padTouchUntil_;   // the MPC repaints hit pads: paint all 16 every 30 ms meanwhile
        bool fdOk = false;   // review DL-9: the handle is checked once per pass, before the first write
        for (int p = 0; p < 16; ++p)
        {
            const uint32_t c = padColour(p);
            if (padValid_[p] && padSent_[p] == c && (!hot || t - padLastWrite_[p] < 30.0)) continue;
            const uint8_t m[12] = {0xF0, 0x47, 0x7F, 0x00, 0x65, 0x00, 0x04, (uint8_t)p, (uint8_t)(c >> 16 & 0x7F), (uint8_t)(c >> 8 & 0x7F), (uint8_t)(c & 0x7F), 0xF7};
#ifdef __linux__
            if (!fdOk && !(fdOk = isPadFd(padFd_))) { padFd_ = -1; return; }
            if (::write(padFd_, m, sizeof m) != (ssize_t)sizeof m) { padFd_ = -1; return; }
#else
            (void)m;
#endif
            padSent_[p] = c; padValid_[p] = true; padLastWrite_[p] = t;
        }
    }
