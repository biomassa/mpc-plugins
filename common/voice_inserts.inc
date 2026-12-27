// voice_inserts.inc - insert effects as targets in gestureSeq and scalaMPE (user 2026-12-26). Included in the class body.
//
// SPDX-License-Identifier: MIT
//
// These plugins send every row to one track per voice (First Track + voice). An insert target is "insert n with effect X" on
// each voice's own track: a voice track with another effect there gets nothing, and a voice past the last normal track
// (where the returns and outputs are) is not sent at all. The lists come from voice 1's track. With MPEtoOneTrk on, only that
// track gets targets (voiceTracks()).
    fxt::Table fx_;                           // the codes in Slot::inst (the send thread uses pb())
    fxt::TrackInserts vFx_;                   // voice 1's track (written by the control thread, under textMutex_)
    unsigned vFxGen_ = 0;                     // control thread: +1 when vFx_ changed
    std::atomic<uint8_t> fxOk_[kRows] = {};   // per row: bit v = voice v's track has the effect (the send thread reads it)
    bool fxGone_[kRows] = {};                 // under textMutex_: no voice track has it: "? <effect>"
    bool fxDue_ = true;                       // control thread: look now (a new target, other tracks)
    int tgtPrev_ = 128;                       // the last TARGET step (the direction of a turn)

    void fxWatch(int tick)
    {
        if (!pb_ || !(fxDue_ || tick % 50 == 0)) return;   // every 0.5 s
        fxDue_ = false;
        std::array<Slot, kRows> sl;
        { std::lock_guard<std::mutex> l(textMutex_); sl = slots_; }
        const int first = getInt(kFirstTrack), count = voiceTracks();
        int normal = -1;
        bool changedText = false;
        for (int j = 0; j < kRows; ++j)
        {
            const Slot& s = sl[(size_t)j];
            uint8_t ok = 0;
            const bool fx = s.on() && fxt::isCode(s.inst);
            if (fx)
            {
                if (normal < 0) normal = pb_->track_count();
                for (int v = 0; v < count && first + v <= normal; ++v) if (fxt::present(pb_, fx_, first + v, s.inst)) ok |= (uint8_t)(1u << v);
            }
            fxOk_[j].store(ok, std::memory_order_release);
            std::lock_guard<std::mutex> l(textMutex_);
            if (fxGone_[j] != (fx && !ok)) { fxGone_[j] = fx && !ok; changedText = true; }
        }
        if (changedText) for (int r = 0; r < mmx::kRowsShown; ++r) textNotify(mxr(r, rLine1));
    }
    // may the send thread write row j for voice v?
    bool fxMay(int j, int inst, int v) const { return !fxt::isCode(inst) || (fxOk_[j].load(std::memory_order_acquire) >> v & 1u); }
    // reads voice 1's inserts again when their effects changed (control thread)
    void fetchVoiceFx(bool force)
    {
        const int first = getInt(kFirstTrack);
        bool same = !force;
        for (int n = 1; n <= 4 && same; ++n)
        {
            int in = 0;
            if (fxt::api(pb_)) pb_->insert_info(first, n, nullptr, 0, &in);
            same = in == vFx_.ins[n - 1].inst;
        }
        if (same) return;
        fxt::TrackInserts x;
        fxt::fetch(pb_, first, x);
        { std::lock_guard<std::mutex> l(textMutex_); vFx_ = x; }
        ++vFxGen_;
    }
    int targetKnobOf(int inst) const { return fxt::isCode(inst) ? fxt::kKnobFirst - 1 + std::max(1, fx_.insertOf(inst)) : inst >= 0 && inst < 128 ? inst : 128; }
    // TARGET: the pads / keygroups and Prog of a drum or keygroup track (else one own step, 128), then the loaded inserts
    void snapTarget()
    {
        std::string ty;
        { std::lock_guard<std::mutex> l(textMutex_); ty = voiceType_; }
        const int k0 = getInt(kAsTarget), k = fxt::snapKnob(k0, tgtPrev_, ty == "drum" || ty == "keygroup" ? ty : std::string("other"), vFx_);
        if (k != k0) echo(kAsTarget, (float)k);
        tgtPrev_ = k;
    }
    // a list entry's inst -> the stored one (an insert effect: its code; -1: none free). Under textMutex_.
    int storeInst(int pbInst, const fxt::TrackInserts& x) { return PB_INST_IS_INSERT(pbInst) ? fx_.codeFor(pbInst, x.ins[PB_INSERT_OF(pbInst) - 1].name.c_str()) : pbInst; }
    // a row's first line: "vastFX", "vastFX (3)" when the track has it twice, "? vastFX" when no voice track has it. Under textMutex_.
    std::string insertLine(int row, int inst) const
    {
        if (fxGone_[row]) return fxt::goneLine(fx_, inst);
        const int n = std::max(1, fx_.insertOf(inst));
        return vFx_.ins[n - 1].inst == fx_.pb(inst) ? vFx_.label(n) : fx_.nameOf(inst);
    }
