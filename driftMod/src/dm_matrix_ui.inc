// dm_matrix_ui.inc - driftMod's MATRIX page on the control thread (included in the class body of DriftMod.cpp, after
// dm_control.inc). User decisions 2026-12-16/17 (memory project-driftmod-modmatrix, notes/mpc-plugins/mockups/modmatrix):
// a copy of the MPC's own Mod Matrix page (Track Edit > MOD MATRIX) with our sources and our search targets.
//
// - The 32 rows are driftMod's 32 slots (slots_: target, CENTRE, texts) plus their row settings (Slot::c); they live in
//   the plugin state and are not automatable. The page shows 4 rows (page * 4 + r) through mirror parameters, which the
//   cells and the Q-Links bind to; a mirror change writes the row, a page switch or a row change elsewhere refreshes them.
// - SOURCE / VIA SOURCE / SHAPER: a double tap or Enter on the cell toggles a parameter; the plugin opens the picker (a
//   finger list as the MPC's side panel: groups MSEGs / Envelopes / LFOs, a tick on the current choice, a back arrow).
//   A pick sets the value and closes it; a tap outside closes it.
// - TARGET: a double tap / Enter opens the assign panel ("MOD n TARGET"). Q-Link 15 steps the row's target through its
//   PARAM list. While the panel is open the row's four Q-Links drive it: TRACK, PARAM, TARGET (pad / KG), LAYER.
// - The rows are evaluated in sendPass (dm_control.inc) with dm_matrix.h.

#include "../../common/matrix_ui.inc"

    static const char* srcName(int v)
    {
        static const char* n[dmx::kSources] = {"None", "MSEG 1", "MSEG 2", "MSEG 3", "MSEG 4", "MSEG 5", "MSEG 6", "MSEG 7",
                                               "MSEG 8", "ENV 1", "ENV 2", "ENV 3", "ENV 4", "LFO 1", "LFO 2", "LFO 3", "LFO 4"};
        return n[std::max(0, std::min(dmx::kSources - 1, v))];
    }
    // ---- the hooks of common/matrix_ui.inc: driftMod's rows are its 32 slots (slots_, slotM_) ----
    mmx::RowCfg mxCfg(int row) { std::lock_guard<std::mutex> l(slotM_); return slots_[(size_t)row].c; }
    void mxSetCfg(int row, const mmx::RowCfg& c) { std::lock_guard<std::mutex> l(slotM_); slots_[(size_t)row].c = c; }
    bool mxTargetOn(int row) { std::lock_guard<std::mutex> l(slotM_); return slots_[(size_t)row].t.on(); }
    bool mxTarget(int row, std::string& l1, std::string& l2)
    {
        std::lock_guard<std::mutex> l(slotM_);
        const Slot& s = slots_[(size_t)row];
        if (!s.t.on()) return false;
        l1 = s.line1; l2 = s.line2;
        return true;
    }
    const char* mxSrcName(int v) { return srcName(v); }
    // the SOURCE tree (user 2026-12-17): None | MSEGs (MSEG 1-8) | Envelopes (ENV 1-4) | LFOs (LFO 1-4)
    int mxSrcItems(int group, MxPkItem* it, int)
    {
        int n = 0;
        if (group == 0)
        {
            it[n++] = {0, 0, "None"}; it[n++] = {-1, 1, "MSEGs"}; it[n++] = {-1, 2, "Envelopes"}; it[n++] = {-1, 3, "LFOs"};
            return n;
        }
        const int lo = group == 1 ? 1 : (group == 2 ? kM + 1 : kEnv + 1), hi = group == 1 ? kM : (group == 2 ? kEnv : kMods);
        for (int v = lo; v <= hi; ++v) it[n++] = {v, 0, srcName(v)};
        return n;
    }
    static int mxSrcGroupOf(int v) { return v <= 0 ? 0 : (v <= kM ? 1 : (v <= kEnv ? 2 : 3)); }
    static const char* mxSrcGroupTitle(int g) { static const char* t[4] = {"", "MSEGS", "ENVELOPES", "LFOS"}; return t[g & 3]; }
    void mxOpenPanel(int row) { openPanel(row); }
    bool mxPanelOpen() { return getBool(up(uAsOpen)); }
    void rowsChanged() { ++rowsGen_; slotTextDirty_ = true; }
    std::string mxLineText_[3];
    bool mxTextExtra(int f, std::string& out)   // driftMod's own MATRIX fields: the MATRIX lines
    {
        if (f < mxLineL || f > mxLineM) return false;
        std::lock_guard<std::mutex> l(textM_);
        out = mxLineText_[f - mxLineL];
        return true;
    }

    // the panel is open: Q-Link 13 TRACK, 14 PARAM, 15 TARGET (pad / KG), 16 LAYER (user 2026-12-17); the row keeps its
    // values (the mirrors go back)
    void mxPanelKnobs(int r)
    {
        auto dirOf = [&](int i) { const float d = getNormalised(i) - lastSeen_[i]; return d > 0 ? 1 : (d < 0 ? -1 : 0); };
        bool back = false;
        if (getNormalised(mxr(r, rSrc)) != lastSeen_[mxr(r, rSrc)])
        {
            trL_.scroll += dirOf(mxr(r, rSrc)); trL_.clampScroll(); listsDirty_ = true; back = true;
        }
        if (getNormalised(mxr(r, rAmt)) != lastSeen_[mxr(r, rAmt)])
        {
            prL_.scroll += dirOf(mxr(r, rAmt)); prL_.clampScroll(); listsDirty_ = true; back = true;
        }
        if (getNormalised(mxr(r, rTgtStep)) != lastSeen_[mxr(r, rTgtStep)])
        {
            const float v = getNormalised(mxr(r, rTgtStep));
            if (v != 0.5f && getBool(up(uTargetOn)))
            {
                echo(up(uAsTarget), (float)std::max(0, std::min(128, getInt(up(uAsTarget)) + (v > 0.5f ? 1 : -1))));
                lastSeen_[up(uAsTarget)] = getNormalised(up(uAsTarget));
                targetEdit();
            }
            echoNorm(mxr(r, rTgtStep), 0.5f);
        }
        if (getNormalised(mxr(r, rVamt)) != lastSeen_[mxr(r, rVamt)])
        {
            if (getBool(kLayerOn))
            {
                echo(kAsLayer, (float)std::max(0, std::min(9, getInt(kAsLayer) + dirOf(mxr(r, rVamt)))));
                lastSeen_[kAsLayer] = getNormalised(kAsLayer);
                layerEdit();
            }
            back = true;
        }
        if (back) mirrorsFromRow(r);
        mxSwallow(r, {rDir, rMin, rMax, rVia, rShp, rSamt, rOpenSrc, rOpenTgt, rOpenVia, rOpenShp});
    }

    // ---- Q-Link 15: the next / previous parameter of the row's PARAM list (track, pad / keygroup, layer kept) ----
    void mxStepTarget(int row, int dir)
    {
        const Slot s = slotOf(row);
        if (!s.t.on() || !pb_) return;
        const int keepTrack = brTrack_, keepRow = asRow_;
        const float keepTgt = getNormalised(up(uAsTarget)), keepLay = getNormalised(kAsLayer);
        brTrack_ = s.t.track;
        echo(up(uAsTarget), (float)knobOfInst(s.t.inst));
        echo(kAsLayer, (float)layerStepOf(s.t));
        std::vector<PrEntry> e;
        buildEntries(e);
        int k = -1;
        for (int i = 0; i < (int)e.size(); ++i) if (e[(size_t)i].inst == s.t.inst && e[(size_t)i].id == s.t.id) { k = i; break; }
        int n = k;
        if (k >= 0)
            do n += dir; while (n >= 0 && n < (int)e.size() && e[(size_t)n].id < 0);
        if (k >= 0 && n >= 0 && n < (int)e.size())
        {
            asRow_ = row;
            assign({s.t.track, e[(size_t)n].inst, e[(size_t)n].id}, s.line1, slotName(e[(size_t)n].id, e[(size_t)n].name));
        }
        asRow_ = keepRow; brTrack_ = keepTrack;
        echoNorm(up(uAsTarget), keepTgt); echoNorm(kAsLayer, keepLay);
    }

    // ---- the MATRIX line of the LFO / ENV / MSEG page: the rows the shown modulator feeds (user 2026-12-17) ----
    void matrixLines()
    {
        std::array<Slot, kSlotsAll> sl;
        { std::lock_guard<std::mutex> l(slotM_); sl = slots_; }
        const int mods[3] = {modOfL(lsel()), esel(), msel()};
        for (int p = 0; p < 3; ++p)
        {
            std::string s;
            for (int j = 0; j < kSlotsAll; ++j)
                if (sl[(size_t)j].c.src == mods[p] + 1)
                    s += (s.empty() ? "" : "   ") + std::to_string(j + 1) + " " + (sl[(size_t)j].t.on() ? sl[(size_t)j].line2 : std::string("None"));
            if (s.empty()) s = "no rows";
            if (s.size() > 70) s = s.substr(0, 67) + "...";   // one line on the MPC (a label does not wrap)
            setText(mxLineText_[p], s, mx(mxLineL + p));
        }
    }
