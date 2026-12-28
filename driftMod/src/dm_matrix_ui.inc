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
#include "dm_qlinks.h"   // the Q-Links of the ENV / LFO / MSEG pages (written by skin/make_skin.py)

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
        l1 = line1Of(s); l2 = s.line2;   // review PB-15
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
        if (getNormalised(mxr(r, rVamt)) != lastSeen_[mxr(r, rVamt)])
        {
            panelKnob(3, dirOf(mxr(r, rVamt)));
            back = true;
        }
        if (back) mirrorsFromRow(r);
        mxSwallow(r, {rDir, rMin, rMax, rVia, rShp, rSamt, rOpenSrc, rOpenTgt, rOpenVia, rOpenShp});
    }

    // ---- the panel open on the LFO / ENV / MSEG page (user 2026-12-18: "as on MATRIX"): knob 1-4 of the active bank
    // drive TRACK, PARAM, TARGET (pad / KG), LAYER; the page value they moved goes back (dm_qlinks.h from the skin) ----
    void panelKnob(int pos, int dir)   // dir: the clicks
    {
        if (dir == 0) return;
        if (pos == 0) { trL_.scroll += dir; trL_.clampScroll(); listsDirty_ = true; }
        else if (pos == 1) { prL_.scroll += dir; prL_.clampScroll(); listsDirty_ = true; }
        else if (pos == 2)
        {
            if (!getBool(up(uTargetOn))) return;
            echo(up(uAsTarget), (float)std::max(0, std::min(fxt::kKnobLast, getInt(up(uAsTarget)) + dir)));
            lastSeen_[up(uAsTarget)] = getNormalised(up(uAsTarget));
            targetEdit();
        }
        else if (getBool(kLayerOn))
        {
            echo(kAsLayer, (float)std::max(0, std::min(9, getInt(kAsLayer) + dir)));
            lastSeen_[kAsLayer] = getNormalised(kAsLayer);
            layerEdit();
        }
    }
    // ---- centred Q-Link helpers (user 2026-12-18): a turn of the helper moves its control by the same amount
    // (a choice / int / switch by one step per click) or, with the TARGET panel open on that page, drives the panel (knob position
    // in its bank: 0 TRACK, 1 PARAM, 2 TARGET, 3 LAYER) ----
    struct QhSet { int f0, n; int ctl[12]; int pos[12]; };
    static constexpr QhSet kQhEnv{qhEnv0, 4, {uMMode, uMTime, uMESync, uMSus}, {0, 1, 2, 3}};
    static constexpr QhSet kQhLfo{qhLfo0, 10, {uMRate, uMShape, uMSP, uMPhase, uMSync, uMGate, uMRestart, uMVel, uMRelease, uMOnset},
                                  {0, 1, 2, 3, 0, 1, 2, 3, 1, 0}};   // ONSET (Q-Link 5): user 2026-12-21
    static constexpr QhSet kQhMs{qhMs0, 2, {uSVel, uSRun}, {0, 1}};
    int qhControl(int index) const
    {
        const int f = index - kQh0;
        if (f >= qhMx0) return mxHelpControl(f - qhMx0);
        const QhSet& q = f >= qhMs0 ? kQhMs : (f >= qhLfo0 ? kQhLfo : kQhEnv);
        return up(q.ctl[f - q.f0]);
    }
    // the clicks of a turn: common/rel_knob.h (knobTurn and stepControl: common/matrix_ui.inc)
    float knobDt() const { return kTickMs * 0.001f; }
    int mxHelpIdx(int k) const { return qh(qhMx0 + k); }
    void mxPanelStep(int pos, int n) { panelKnob(pos, n); }
    relk::Knob qhK_[qhMx0], msK_[4], trK_, prK_;   // the helpers of the ENV / LFO / MSEG pages, MSEG bank 1, TRACK, PARAM
    void seedKnobs()   // after a project load: loaded knob values are no turn
    {
        for (int k = 0; k < qhMx0; ++k) qhK_[k].seed(getNormalised(qh(k)));
        for (int q = 0; q < 4; ++q) msK_[q].seed(getNormalised(ms(msQ0 + q)));
        trK_.seed(getNormalised(up(uTrQS))); prK_.seed(getNormalised(up(uPrQS)));
    }
    void helperSet(const QhSet& q, bool panel)
    {
        for (int k = 0; k < q.n; ++k)
        {
            float d = 0.0f;
            const int n = knobTurn(qhK_[q.f0 + k], qh(q.f0 + k), d);
            if (!n) continue;
            if (panel) panelKnob(q.pos[k], n); else stepControl(up(q.ctl[k]), n, d);
        }
    }
    void helperPass()
    {
        const bool open = getBool(up(uAsOpen));
        helperSet(kQhEnv, open && asFromMod_ >= kM && asFromMod_ < kEnv);
        helperSet(kQhLfo, open && asFromMod_ >= kEnv);
        helperSet(kQhMs, open && asFromMod_ >= 0 && asFromMod_ < kM);
        // MATRIX rows: SOURCE, AMT, VIA AMT (TRACK, PARAM, LAYER while the panel is open from MATRIX)
        mxHelperPass(open && asFromMod_ < 0);
    }

    // ---- Q-Link 15: the next / previous parameter of the row's PARAM list (track, pad / keygroup, layer kept) ----
    void mxStepTarget(int row, int dir)
    {
        const Slot s = slotOf(row);
        if (!s.t.on() || !pb_) return;
        const int keepTrack = brTrack_, keepRow = asRow_;
        const float keepTgt = getNormalised(up(uAsTarget)), keepLay = getNormalised(kAsLayer);
        brTrack_ = keys_.trackOf(s.t.track) ? keys_.trackOf(s.t.track) : brTrack_;   // review PB-15
        echo(up(uAsTarget), (float)knobOfInst(s.t.inst));
        echo(kAsLayer, (float)layerStepOf(s.t));
        std::vector<PrEntry> e;
        asRow_ = row;   // the list of a CV track has the row's own target
        buildEntries(e);
        int k = -1;
        for (int i = 0; i < (int)e.size(); ++i) if (e[(size_t)i].inst == fx_.pb(s.t.inst) && e[(size_t)i].id == s.t.id) { k = i; break; }
        int n = k;
        if (k >= 0)
            do n += dir; while (n >= 0 && n < (int)e.size() && e[(size_t)n].id < 0);
        if (k >= 0 && n >= 0 && n < (int)e.size())
        {
            assign({s.t.track, s.t.inst, e[(size_t)n].id}, s.line1, slotName(e[(size_t)n].id, e[(size_t)n].name));
        }
        asRow_ = keepRow; brTrack_ = keepTrack;
        echoNorm(up(uAsTarget), keepTgt); echoNorm(kAsLayer, keepLay);
    }

    // ---- the MATRIX row list of the LFO / ENV / MSEG page (user 2026-12-18): the rows whose SOURCE is the shown
    // modulator, in row order, 2 of 64 px shown (a finger list): "MOD n   <target>" ("None" without one) and the AMT;
    // a tap opens that row's TARGET panel; + ADD opens the panel for a new row (made at the first pick, the first free
    // row with this SOURCE; all 32 taken: "MATRIX full (32 rows)") ----
    flist::List rl_[3];
    int rlRows_[3][kSlotsAll] = {}, rlMod_[3] = {-1, -1, -1};
    static std::string fit(std::string s, size_t n) { return s.size() > n ? s.substr(0, n - 3) + "..." : s; }   // a label does not wrap
    void matrixLines()
    {
        std::array<Slot, kSlotsAll> sl;
        { std::lock_guard<std::mutex> l(slotM_); sl = slots_; }
        const int mods[3] = {modOfL(lsel()), esel(), msel()};
        std::string* texts[3] = {lSlotText_, eSlotText_, sSlotText_};
        const int t0[3] = {uLSlotT0, uESlotT0, uSSlotT0};
        for (int p = 0; p < 3; ++p)
        {
            flist::List& L = rl_[p];
            L.rows = kRlRows; L.pitch = (float)kRlPitch;
            if (rlMod_[p] != mods[p]) { rlMod_[p] = mods[p]; L.scroll = 0; }
            int n = 0;
            for (int j = 0; j < kSlotsAll; ++j) if (sl[(size_t)j].c.src == mods[p] + 1) rlRows_[p][n++] = j;
            L.count = n;
            L.clampScroll();
            for (int r = 0; r < kRlRows; ++r)
            {
                const int e = L.scroll + r;
                std::string row, amt;
                if (e < n)
                {
                    const Slot& s = sl[(size_t)rlRows_[p][e]];
                    row = "MOD " + std::to_string(rlRows_[p][e] + 1) + "   " + (s.t.on() ? line1Of(s) + " " + s.line2 : std::string("None"));
                    amt = std::to_string((int)std::lround(s.c.amt * 100.0f));
                }
                setText(texts[p][r], fit(row, 58), up(t0[p] + r));
                setText(texts[p][2 + r], amt, up(t0[p] + 2 + r));
            }
            float bx[flist::kBarPieces], by[flist::kBarPieces];
            L.bar(bx, by);
            for (int k = 0; k < flist::kBarPieces; ++k) { setDispN(rlBar(p) + 2 * k, bx[k]); setDispN(rlBar(p) + 2 * k + 1, by[k]); }
        }
    }
    int asPendMod_ = -1, asFromMod_ = -1;
    bool asFull_ = false;
    void rowLists(int li, int ei, int mi)
    {
        const int add[3] = {uLAdd, uEAdd, uSAdd};
        const int mods[3] = {modOfL(li), ei, mi};
        for (int p = 0; p < 3; ++p)
        {
            if (changed(up(add[p])) && getBool(up(add[p])))
            {
                echo(up(add[p]), 0);
                openAssign(mods[p], -1);
            }
            bool scrolled = false;
            const int t = rl_[p].touch(getNormalised(rlX(p)), getNormalised(rlX(p) + 1), &scrolled);
            if (scrolled) slotTextDirty_ = true;
            if (t >= 0 && t < rl_[p].count && rlMod_[p] == mods[p]) openAssign(mods[p], rlRows_[p][t]);
        }
    }
    // the TARGET panel for row j of modulator mod, or (j < 0) for a new row
    void openAssign(int mod, int j)
    {
        asFull_ = false;
        asPendMod_ = -1;
        if (j < 0)
        {
            std::array<Slot, kSlotsAll> sl;
            { std::lock_guard<std::mutex> l(slotM_); sl = slots_; }
            for (int r = 0; r < kSlotsAll; ++r) if (sl[(size_t)r].c.src == 0 && !sl[(size_t)r].t.on()) { j = r; break; }
            if (j < 0) asFull_ = true;
            else asPendMod_ = mod;
        }
        openPanel(j < 0 ? 0 : j);
        asFromMod_ = mod;
        if (asFull_) { setText(titleText_, "MATRIX full (32 rows)", up(uAsTitle)); prShowSlot_ = false; centreText(); }
        else if (asPendMod_ >= 0) setText(titleText_, "MOD TARGET", up(uAsTitle));
    }
    void asFreeIfBare()
    {
        if (asFromMod_ < 0) return;
        bool freed = false;
        {
            std::lock_guard<std::mutex> l(slotM_);
            mmx::RowCfg& c = slots_[slotIndex()].c;
            const mmx::RowCfg d;
            if (c.src == asFromMod_ + 1 && !c.via && c.shp == d.shp && !c.bip && c.amt == d.amt && c.mn == d.mn && c.mx == d.mx &&
                c.vamt == d.vamt && c.samt == d.samt)
            {
                c = d;
                freed = true;
            }
        }
        if (freed)   // the panel stays open on the free row: a pick makes it the modulator's row again
        {
            asPendMod_ = asFromMod_;
            setText(titleText_, "MOD TARGET", up(uAsTitle));
        }
    }
