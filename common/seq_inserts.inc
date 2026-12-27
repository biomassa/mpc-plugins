// seq_inserts.inc - insert effects as targets in percSeq and scalaSeq (user 2026-12-26). Included in the class body.
//
// SPDX-License-Identifier: MIT
//
// The data of the ASSIGN lists (insert_targets.h) next to the sequencers' own caches (trackType_, trackText_ ...), all
// under asMutex_. The worker thread fills it; the audio thread reads it for the TARGET knob and a pick (short locks, no
// allocation); the texts read it from the UI thread.
    fxt::Table fx_;                                    // the codes in Target::inst
    std::array<fxt::TrackInserts, 64> trFx_;           // under asMutex_
    std::vector<int> trList_;                          // under asMutex_: the TRACK rows: track numbers (then the returns ...)
    uint8_t fxMask_[64] = {};                          // under asMutex_: the loaded inserts per track
    std::atomic<int> trRow_[65] = {};                  // track number -> its TRACK row + 1 (0: none)
    std::atomic<bool> trRowsSet_{false};
    std::vector<std::pair<int, int>> fxGoneList_;      // under asMutex_: (track key, inst) whose effect is not there now
    int tgtPrev_ = 128;                                // audio thread: the last TARGET step (the direction of a turn)

    int targetKnobOf(int inst) const { return fxt::isCode(inst) ? fxt::kKnobFirst - 1 + std::max(1, fx_.insertOf(inst)) : ownKnobOf(inst); }
    int trackAtRow(int row) const { return row >= 0 && row < (int)trList_.size() ? trList_[(size_t)row] : row + 1; }   // under asMutex_
    int rowOfTrack(int t) const { return !trRowsSet_.load() ? t - 1 : t >= 1 && t <= 64 ? trRow_[t].load() - 1 : -1; }
    std::string trackLabel(int t) const { const int i = std::max(1, std::min(64, t)) - 1; return fxt::rowText(t, trackType_[(size_t)i], trackText_[(size_t)i]); }   // under asMutex_
    const fxt::Insert* insertAt(int trk, int knob) const { return trk >= 1 && trk <= 64 ? trFx_[(size_t)trk - 1].at(knob) : nullptr; }   // under asMutex_
    // "1 drum: vastFX", or "? vastFX" while another effect is there (under asMutex_). t.track is a key.
    std::string insertWhere(int key, int trk, int inst) const
    {
        for (const auto& g : fxGoneList_) if (g.first == key && g.second == inst) return fxt::goneLine(fx_, inst);
        const int n = std::max(1, fx_.insertOf(inst)), ti = std::max(1, std::min(64, trk)) - 1;
        const fxt::TrackInserts& x = trFx_[(size_t)ti];
        return trackLabel(trk) + ": " + (x.ins[n - 1].inst == fx_.pb(inst) ? x.label(n) : fx_.nameOf(inst));
    }
    std::string insertParam(int trk, int inst, int id) const   // under asMutex_
    {
        const int n = fx_.insertOf(inst), k = id - PB_PLUG_ID_BASE;
        if (n && trk >= 1 && trk <= 64 && trFx_[(size_t)trk - 1].ins[n - 1].inst == fx_.pb(inst))
        {
            const auto& p = trFx_[(size_t)trk - 1].ins[n - 1].params;
            if (k >= 0 && k < (int)p.size()) return p[(size_t)k];
        }
        return "Param " + std::to_string(k);
    }
    // TARGET's text for the browsed track; "" = not an insert step
    std::string insertKnobText(int v) const
    {
        if (v < fxt::kKnobFirst) return std::string();
        std::lock_guard<std::mutex> l(asMutex_);
        const std::string s = asTrackKnob_ >= 1 && asTrackKnob_ <= 64 ? trFx_[(size_t)asTrackKnob_ - 1].knobText(v) : std::string();
        return s.empty() ? "Insert " + std::to_string(v - fxt::kKnobFirst + 1) : s;
    }
    // the inst for a pick (audio thread): the pad / Prog / Plug, or the browsed insert's code; -1: nothing to pick
    int pickInst()
    {
        const int k = getInt(kAsTarget);
        if (k < fxt::kKnobFirst) return instOfKnob(k);
        char nm[fxt::kName] = {0};
        int in = 0;
        { std::lock_guard<std::mutex> l(asMutex_); if (const fxt::Insert* x = insertAt(getInt(kAsTrack), k)) { in = x->inst; std::snprintf(nm, sizeof nm, "%s", x->name.c_str()); } }
        return in ? fx_.codeFor(in, nm) : -1;
    }
    bool browsedIs(int tgt, int trk, int inst)   // is inst what TARGET step tgt shows on track trk?
    {
        if (tgt < fxt::kKnobFirst) return !fxt::isCode(inst) && instOfKnob(tgt) == inst;
        std::lock_guard<std::mutex> l(asMutex_);
        const fxt::Insert* x = insertAt(trk, tgt);
        return x && x->inst == fx_.pb(inst);
    }
    // TARGET follows the browsed track (audio thread): only its own steps and its loaded inserts; hidden on a plugin or CV
    // track without inserts
    void syncTarget()
    {
        std::string ty;
        unsigned m;
        { std::lock_guard<std::mutex> l(asMutex_); const int i = std::max(1, std::min(64, getInt(kAsTrack))) - 1; ty = trackType_[(size_t)i]; m = fxMask_[i]; }
        const bool plug = ty == "plugin", cv = ty == "cv", dk = ty == "drum" || ty == "keygroup", known = plug || cv || dk || fxt::isMaster(ty);
        const int k0 = getInt(kAsTarget);
        const int k = fxt::snapStep(k0, tgtPrev_, [&](int i) { return ty.empty() || (ty == "drum" && !m && i == 129) || (known ? fxt::knobOk(i, ty, m) : i <= 129 || fxt::knobOk(i, ty, m)); });   // a drum track without inserts keeps its Plug step (as before)
        if (k != k0) echo(kAsTarget, (float)k);
        tgtPrev_ = k;
        setDisp(kTgtOn, (plug || cv) && !m ? 0.0f : 1.0f);
        layerShow();
    }
    // a TRACK pick or a turn of Track sets TARGET (t: track number): a plugin track -> Plug; a drum / keygroup track while
    // TARGET is Plug or an insert -> the slot's last pad / Prog; a return ... -> its first insert
    void targetForTrack(int t)
    {
        std::string ty;
        unsigned m;
        { std::lock_guard<std::mutex> l(asMutex_); const int i = std::max(1, std::min(64, t)) - 1; ty = trackType_[(size_t)i]; m = fxMask_[i]; }
        const int cur = getInt(kAsTarget);
        int& last = lastDrumTgt_[std::max(0, std::min((int)(sizeof lastDrumTgt_ / sizeof lastDrumTgt_[0]) - 1, choiceAt(kAsSlot)))];
        int k = cur;
        if (fxt::isMaster(ty)) { for (int n = 3; n >= 0; --n) if (m >> n & 1u) k = fxt::kKnobFirst + n; }
        else if (ty == "plugin") k = 129;
        else if ((ty == "drum" || ty == "keygroup") && cur >= 129) k = std::min(128, last);
        else if (cur >= fxt::kKnobFirst) k = 128;
        if (cur <= 128 && k > 128) last = cur;
        tgtPrev_ = k;
        if (k != cur) echo(kAsTarget, (float)k);
    }
    // ---- worker thread ----
    // after POPULATE read the normal tracks (tt, ty: their texts and types): the inserts, and the returns ... with one
    int fetchInserts(int n, std::array<std::string, 64>& tt, std::array<std::string, 64>& ty, std::array<fxt::TrackInserts, 64>& fx, std::vector<int>& list)
    {
        fxt::fetchAll(pb_, std::min(64, n), ty, tt, fx, list);
        return (int)list.size();
    }
    void storeInserts(std::array<fxt::TrackInserts, 64>& fx, std::vector<int>& list)   // under asMutex_
    {
        trFx_.swap(fx);
        trList_.swap(list);
        for (int i = 0; i < 64; ++i) fxMask_[i] = trFx_[(size_t)i].mask();
        for (int t = 1; t <= 64; ++t) trRow_[t].store(fxt::rowOf(trList_, t) + 1);
        trRowsSet_.store(true);
    }
    // LEARN found an insert effect: its data, and the inst to store (-1: none free)
    int learnedInsert(int tr, int in)
    {
        fxt::TrackInserts x;
        fxt::fetch(pb_, tr, x);
        const std::string nm = x.ins[PB_INSERT_OF(in) - 1].name;
        bool listed;
        {
            std::lock_guard<std::mutex> l(asMutex_);
            trFx_[(size_t)tr - 1] = x;
            fxMask_[tr - 1] = x.mask();
            listed = trList_.empty() || fxt::rowOf(trList_, tr) >= 0;
        }
        if (!listed) populateReq_.store(true);   // a return ... that had no effect at POPULATE
        return fx_.codeFor(in, nm.c_str());
    }
    double fxAt_ = -1.0;
    // every 0.5 s, and when the tracks moved: which shown insert targets have another effect now (only their text: paramBridge
    // itself writes nothing then). True: something changed.
    bool fxWatch(double now, bool moved)
    {
        if (!moved && now - fxAt_ < 0.5) return false;
        fxAt_ = now;
        std::vector<std::pair<int, int>> want, gone;
        {
            std::lock_guard<std::mutex> l(asMutex_);
            auto add = [&](const Target& t) { if (t.on() && fxt::isCode(t.inst)) { const std::pair<int, int> p(t.track, t.inst); if (std::find(want.begin(), want.end(), p) == want.end()) want.push_back(p); } };
            for (const Target& t : slotMirror_) add(t);
            for (const Target& t : mxMirror_) add(t);
            add(asStatusT_);
        }
        for (const auto& p : want) if (!keys_.gone(p.first) && !fxt::present(pb_, fx_, keys_.trackOf(p.first), p.second)) gone.push_back(p);
        std::lock_guard<std::mutex> l(asMutex_);
        if (gone == fxGoneList_) return false;
        fxGoneList_.swap(gone);
        if (asStatusT_.on()) asStatus_ = targetName(asStatusT_);
        return true;
    }
