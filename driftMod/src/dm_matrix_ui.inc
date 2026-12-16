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

    static const char* srcName(int v)
    {
        static const char* n[dmx::kSources] = {"None", "MSEG 1", "MSEG 2", "MSEG 3", "MSEG 4", "MSEG 5", "MSEG 6", "MSEG 7",
                                               "MSEG 8", "ENV 1", "ENV 2", "ENV 3", "ENV 4", "LFO 1", "LFO 2", "LFO 3", "LFO 4"};
        return n[std::max(0, std::min(dmx::kSources - 1, v))];
    }
    static const char* shpName(int v)
    {
        static const char* n[dmx::kShapers] = {"Linear", "Square", "Cubic", "Inv Square", "Inv Cubic", "Square Root", "Cube Root",
                                               "Sine", "Double Sine", "Quantize 0025", "Quantize 0050", "Quantize 0075",
                                               "Quantize 2550", "Quantize 5075"};
        return n[std::max(0, std::min(dmx::kShapers - 1, v))];
    }
    std::string mxL1_[dmx::kRowsShown], mxL2_[dmx::kRowsShown], pkTitle_, pkRowText_[kMxPkRows], mxLineText_[3];
    // the texts of the MATRIX parameters (formatValue; f = index - kMx0)
    bool mxText(int f, int v, std::string& out)
    {
        if (f == mxPage) { out = std::to_string(v + 1); return true; }
        if (f >= mxRow0 && f < mxRow0 + dmx::kRowsShown * kMxRowF)
        {
            const int r = (f - mxRow0) / kMxRowF, k = (f - mxRow0) % kMxRowF;
            switch (k)
            {
                case rSrc: case rVia: out = srcName(v); return true;
                case rShp: out = shpName(v); return true;
                case rDir: out = v ? "Bipolar" : "Unipolar"; return true;
                case rAmt: case rMin: case rMax: case rVamt: case rSamt: out = std::to_string(v); return true;
                case rLine1: case rTgtStep: { std::lock_guard<std::mutex> l(textM_); out = k == rLine1 ? mxL1_[r] : mxL2_[r]; return true; }
                case rLine2: { std::lock_guard<std::mutex> l(textM_); out = mxL2_[r]; return true; }
                default: return false;
            }
        }
        std::lock_guard<std::mutex> l(textM_);
        if (f == mxPkTitle) { out = pkTitle_; return true; }
        if (f >= mxPkRow0 && f < mxPkRow0 + kMxPkRows) { out = pkRowText_[f - mxPkRow0]; return true; }
        if (f >= mxLineL && f <= mxLineM) { out = mxLineText_[f - mxLineL]; return true; }
        return false;
    }

    // ---- rows: a generation counter tells the send cache and the mirrors that a row changed ----
    unsigned rowsGen_ = 1, mxShownGen_ = 0;
    int mxShownPage_ = -1;
    int shownPage() const { return std::max(0, std::min(dmx::kPages - 1, getInt(mx(mxPage)))); }
    int rowOfShown(int r) const { return shownPage() * dmx::kRowsShown + r; }
    void rowsChanged() { ++rowsGen_; slotTextDirty_ = true; }
    void mirrorsFromRow(int r)
    {
        const Slot s = slotOf(rowOfShown(r));
        const dmx::RowCfg& c = s.c;
        echo(mxr(r, rSrc), c.src); echo(mxr(r, rAmt), (float)std::lround(c.amt * 100.0f)); echo(mxr(r, rDir), c.bip ? 1.0f : 0.0f);
        echo(mxr(r, rMin), (float)std::lround(c.mn * 100.0f)); echo(mxr(r, rMax), (float)std::lround(c.mx * 100.0f));
        echo(mxr(r, rVia), c.via); echo(mxr(r, rVamt), (float)std::lround(c.vamt * 100.0f));
        echo(mxr(r, rShp), c.shp); echo(mxr(r, rSamt), (float)std::lround(c.samt * 100.0f));
        echoNorm(mxr(r, rTgtStep), 0.5f);
        setDisp(mxr(r, rTgtOn), s.t.on() ? 1.0f : 0.0f);
        setText(mxL1_[r], s.t.on() ? s.line1 : "", mxr(r, rLine1));
        setText(mxL2_[r], s.t.on() ? s.line2 : "None", mxr(r, rLine2));
        textNotify(mxr(r, rTgtStep));
    }
    // a mirror turned / touched: the row takes it
    void rowFromMirrors(int r)
    {
        const int j = rowOfShown(r);
        {
            std::lock_guard<std::mutex> l(slotM_);
            dmx::RowCfg& c = slots_[(size_t)j].c;
            c.src = (uint8_t)getInt(mxr(r, rSrc)); c.amt = getInt(mxr(r, rAmt)) / 100.0f; c.bip = getBool(mxr(r, rDir));
            c.mn = getInt(mxr(r, rMin)) / 100.0f; c.mx = getInt(mxr(r, rMax)) / 100.0f;
            c.via = (uint8_t)getInt(mxr(r, rVia)); c.vamt = getInt(mxr(r, rVamt)) / 100.0f;
            c.shp = (uint8_t)getInt(mxr(r, rShp)); c.samt = getInt(mxr(r, rSamt)) / 100.0f;
        }
        rowsChanged();
        mxShownGen_ = rowsGen_;   // the mirrors already show it
    }
    void mxPass()
    {
        if (mxShownPage_ < 0)   // the first pass: the toggles' stored states are no touch
            for (int r = 0; r < dmx::kRowsShown; ++r)
                for (int k : {rOpenSrc, rOpenTgt, rOpenVia, rOpenShp}) lastSeen_[mxr(r, k)] = getNormalised(mxr(r, k));
        const int page = shownPage();
        if (page != mxShownPage_)   // a page switch: the mirrors show the page's rows (a turn in the same pass is dropped)
        {
            mxShownPage_ = page; mxShownGen_ = rowsGen_;
            for (int r = 0; r < dmx::kRowsShown; ++r) mirrorsFromRow(r);
            lastSeen_[mx(mxPage)] = getNormalised(mx(mxPage));
        }
        const bool panel = getBool(up(uAsOpen));
        for (int r = 0; r < dmx::kRowsShown; ++r)
        {
            if (panel) { panelKnobs(r); continue; }
            bool moved = false;
            for (int k : {rSrc, rAmt, rDir, rMin, rMax, rVia, rVamt, rShp, rSamt}) if (changed(mxr(r, k))) moved = true;
            if (moved) rowFromMirrors(r);
            if (changed(mxr(r, rTgtStep)))   // Q-Link 15: one step per detent through the row's PARAM list
            {
                const float v = getNormalised(mxr(r, rTgtStep));
                if (v != 0.5f) { stepTarget(rowOfShown(r), v > 0.5f ? 1 : -1); echoNorm(mxr(r, rTgtStep), 0.5f); }
            }
            if (changed(mxr(r, rOpenTgt))) openPanel(rowOfShown(r));
            if (changed(mxr(r, rOpenSrc))) openPicker(rowOfShown(r), 1);
            if (changed(mxr(r, rOpenVia))) openPicker(rowOfShown(r), 2);
            if (changed(mxr(r, rOpenShp))) openPicker(rowOfShown(r), 3);
        }
        pickerPass();
        if (mxShownGen_ != rowsGen_)   // a row changed elsewhere (a pick, the panel, a load): the mirrors follow
        {
            mxShownGen_ = rowsGen_;
            for (int r = 0; r < dmx::kRowsShown; ++r) mirrorsFromRow(r);
        }
    }
    // the panel is open: Q-Link 13 TRACK, 14 PARAM, 15 TARGET (pad / KG), 16 LAYER (user 2026-12-17); the row keeps its
    // values (the mirrors go back)
    void panelKnobs(int r)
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
        for (int k : {rDir, rMin, rMax, rVia, rShp, rSamt, rOpenSrc, rOpenTgt, rOpenVia, rOpenShp}) changed(mxr(r, k));
    }

    // ---- Q-Link 15: the next / previous parameter of the row's PARAM list (track, pad / keygroup, layer kept) ----
    void stepTarget(int row, int dir)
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

    // ---- the SOURCE / VIA SOURCE / SHAPER picker (as the MPC's side panel; a finger list) ----
    int pkRow_ = 0, pkKind_ = 0, pkGroup_ = 0;   // kind 1 SOURCE, 2 VIA SOURCE, 3 SHAPER; group 0 the top, 1-3 MSEGs / Envelopes / LFOs
    bool pkDirty_ = false;
    flist::List pkL_;
    struct PkItem { int value; int group; const char* text; };   // group > 0: an arrow into that group
    static int groupOf(int src) { return src <= 0 ? 0 : (src <= kM ? 1 : (src <= kEnv ? 2 : 3)); }
    int pkItems(PkItem* it) const
    {
        int n = 0;
        if (pkKind_ == 3) { for (int v = 0; v < dmx::kShapers; ++v) it[n++] = {v, 0, shpName(v)}; return n; }
        if (pkGroup_ == 0)
        {
            it[n++] = {0, 0, "None"}; it[n++] = {-1, 1, "MSEGs"}; it[n++] = {-1, 2, "Envelopes"}; it[n++] = {-1, 3, "LFOs"};
            return n;
        }
        const int lo = pkGroup_ == 1 ? 1 : (pkGroup_ == 2 ? kM + 1 : kEnv + 1), hi = pkGroup_ == 1 ? kM : (pkGroup_ == 2 ? kEnv : kMods);
        for (int v = lo; v <= hi; ++v) it[n++] = {v, 0, srcName(v)};
        return n;
    }
    int pkValue() const
    {
        const Slot s = const_cast<DriftMod*>(this)->slotOf(pkRow_);
        return pkKind_ == 1 ? s.c.src : (pkKind_ == 2 ? s.c.via : s.c.shp);
    }
    void openPicker(int row, int kind)
    {
        pkRow_ = row; pkKind_ = kind;
        const int v = pkValue();
        pkGroup_ = kind == 3 ? 0 : groupOf(v);
        pkShowCurrent();
        echo(mx(mxPkOpen), (float)kind);
        lastSeen_[mx(mxPkOpen)] = getNormalised(mx(mxPkOpen));
    }
    void pkShowCurrent()   // the list shows the current choice (or the group holding it)
    {
        PkItem it[dmx::kShapers + 4];
        const int n = pkItems(it), v = pkValue();
        int at = 0;
        for (int i = 0; i < n; ++i) if ((it[i].group == 0 && it[i].value == v) || (it[i].group > 0 && it[i].group == groupOf(v))) at = i;
        pkL_.rows = kMxPkRows; pkL_.pitch = kMxPkPitch; pkL_.count = n; pkL_.scroll = 0; pkL_.show(at);
        pkDirty_ = true;
    }
    void pickerPass()
    {
        if (changed(mx(mxPkOpen)) && getInt(mx(mxPkOpen)) == 0) pkKind_ = 0;   // a tap outside closed it
        if (pkKind_ == 0) return;
        if (changed(mx(mxPkBack)) && getBool(mx(mxPkBack))) { echo(mx(mxPkBack), 0); pkGroup_ = 0; pkShowCurrent(); }
        bool scroll = false;
        const int t = pkL_.touch(getNormalised(mx(mxPkTX)), getNormalised(mx(mxPkTY)), &scroll);
        if (scroll) pkDirty_ = true;
        if (t >= 0)
        {
            PkItem it[dmx::kShapers + 4];
            const int n = pkItems(it);
            if (t < n && it[t].group > 0) { pkGroup_ = it[t].group; pkShowCurrent(); }
            else if (t < n)
            {
                {
                    std::lock_guard<std::mutex> l(slotM_);
                    dmx::RowCfg& c = slots_[(size_t)pkRow_].c;
                    (pkKind_ == 1 ? c.src : (pkKind_ == 2 ? c.via : c.shp)) = (uint8_t)it[t].value;
                }
                rowsChanged();
                pkKind_ = 0;
                echo(mx(mxPkOpen), 0);
                lastSeen_[mx(mxPkOpen)] = getNormalised(mx(mxPkOpen));
                return;
            }
        }
        if (!pkDirty_) return;
        pkDirty_ = false;
        PkItem it[dmx::kShapers + 4];
        const int n = pkItems(it), v = pkValue();
        static const char* kinds[4] = {"", "SOURCE", "VIA SOURCE", "SHAPER"};
        static const char* groups[4] = {"", "MSEGS", "ENVELOPES", "LFOS"};
        setText(pkTitle_, pkGroup_ ? groups[pkGroup_] : "MOD " + std::to_string(pkRow_ + 1) + " " + kinds[pkKind_], mx(mxPkTitle));
        setDisp(mx(mxPkBackOn), pkGroup_ ? 1.0f : 0.0f);
        for (int r = 0; r < kMxPkRows; ++r)
        {
            const int e = pkL_.scroll + r;
            const bool has = e < n;
            setText(pkRowText_[r], has ? it[e].text : "", mx(mxPkRow0 + r));
            const bool cur = has && ((it[e].group == 0 && it[e].value == v) || (it[e].group > 0 && it[e].group == groupOf(v)));
            setDisp(mx(mxPkSel0 + r), cur ? 1.0f : 0.0f);
            setDisp(mx(mxPkArrow0 + r), has && it[e].group > 0 ? 1.0f : 0.0f);
            setDisp(mx(mxPkTick0 + r), has && it[e].group == 0 && it[e].value == v ? 1.0f : 0.0f);
        }
        float bx[kBar], by[kBar];
        pkL_.bar(bx, by);
        for (int p = 0; p < kBar; ++p) { setDispN(mx(mxPkBar0 + 2 * p), bx[p]); setDispN(mx(mxPkBar0 + 2 * p + 1), by[p]); }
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
