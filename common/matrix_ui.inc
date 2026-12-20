// matrix_ui.inc - the MATRIX page on the control thread, shared by our plugins (driftMod first; user decisions
// 2026-12-16/17, memory project-driftmod-modmatrix, notes/mpc-plugins/mockups/modmatrix). Included INSIDE the plugin
// class body, after common/mod_matrix_params.h has given the parameter layout.
//
// SPDX-License-Identifier: MIT
//
// A copy of the MPC's own Mod Matrix page (Track Edit > MOD MATRIX): 32 rows on 8 pages, 4 shown through mirror
// parameters (row page * 4 + r) that the cells and the Q-Links bind to. A mirror change writes the row; a page switch
// or a row change elsewhere (rowsGen_) refreshes the mirrors. SOURCE / VIA SOURCE / SHAPER: a double tap / Enter
// toggles an "open" parameter and the plugin opens the picker (a finger list as the MPC's side panel: groups, a tick
// on the current choice, a back arrow; a pick closes it, a tap outside closes it). TARGET: a double tap / Enter
// opens the plugin's target panel; Q-Link 15 steps the row's target.
//
// The plugin provides (the hooks):
//   mmx::RowCfg mxCfg(int row);  void mxSetCfg(int row, const mmx::RowCfg& c);   the row store (any thread-safety
//                                                                                    is the plugin's)
//   bool mxTargetOn(int row);                                                     the row has a target (any thread)
//   bool mxTarget(int row, std::string& line1, std::string& line2);              its two lines (formatValue's thread)
//   const char* mxSrcName(int v);                                                 SOURCE / VIA names (0 = "None")
//   int mxSrcItems(int group, MxPkItem* it, int max);                             the SOURCE tree: group 0 the top,
//   int mxSrcGroupOf(int v);  const char* mxSrcGroupTitle(int group);             >0 a group (items with group > 0
//                                                                                    open that group)
//   void mxOpenPanel(int row);  bool mxPanelOpen();  void mxPanelKnobs(int r);    the target panel
//   void mxStepTarget(int row, int dir);                                          Q-Link 15
// and the usual helpers: getNormalised / getInt / getBool, echo / echoNorm / setDisp / setDispN, changed, textNotify,
// lastSeen_[].
//
// Real time: a pass allocates nothing and takes no lock of its own: every text (row lines, picker title and rows) is
// made when the host asks for it (mxText, from formatValue) out of plain state, so the pass can run on an audio thread
// (scalaSeq, percSeq) as well as on a control thread. Cost: a pass reads ~70 parameters unless one moved.
// Review C-6: on an audio thread, the plugin's hooks must not lock, block or allocate either: mxCfg, mxSetCfg,
// mxTargetOn, rowsChanged, mxOpenPanel and mxStepTarget run inside the pass (percSeq and scalaSeq hand their texts and
// names to their worker); mxTarget, mxSrcName and the text hooks run on formatValue's thread.

    struct MxPkItem { int value; int group; const char* text; };   // group > 0: an arrow into that group
    static constexpr int kMxPkMax = 40;                              // the most items one picker list shows

    // the texts of the MATRIX mirrors and picker (formatValue; f = index - kMx0). False: not a shared MATRIX field.
    bool mxText(int f, int v, std::string& out)
    {
        if (f == mxPage) { out = std::to_string(v + 1); return true; }
        if (f >= mxRow0 && f < mxRow0 + mmx::kRowsShown * kMxRowF)
        {
            const int r = (f - mxRow0) / kMxRowF, k = (f - mxRow0) % kMxRowF;
            switch (k)
            {
                case rSrc: case rVia: out = mxSrcName(v); return true;
                case rShp: out = mmx::shaperName(v); return true;
                case rDir: out = v ? "Bipolar" : "Unipolar"; return true;
                case rAmt: case rMin: case rMax: case rVamt: case rSamt: out = std::to_string(v); return true;
                case rLine1: case rLine2: case rTgtStep:
                {
                    std::string l1, l2;
                    if (!mxTarget(rowOfShown(r), l1, l2)) { l1.clear(); l2 = "None"; }
                    out = k == rLine1 ? l1 : l2;
                    return true;
                }
                default: return false;
            }
        }
        const int kind = pkKindA_.load(std::memory_order_relaxed), group = pkGroupA_.load(std::memory_order_relaxed);
        if (f == mxPkTitle)
        {
            static const char* kinds[4] = {"", "SOURCE", "VIA SOURCE", "SHAPER"};
            out = kind && group ? std::string(mxSrcGroupTitle(group))
                                : "MOD " + std::to_string(pkRowA_.load(std::memory_order_relaxed) + 1) + " " + kinds[kind & 3];
            return true;
        }
        if (f >= mxPkRow0 && f < mxPkRow0 + kMxPkRows)
        {
            MxPkItem it[kMxPkMax];
            const int n = pkItemsOf(kind, group, it), e = pkScrollA_.load(std::memory_order_relaxed) + f - mxPkRow0;
            out = kind && e >= 0 && e < n ? it[e].text : "";
            return true;
        }
        return false;
    }

    // ---- rows: a generation counter tells the plugin's send cache and the mirrors that a row changed ----
    std::atomic<unsigned> rowsGen_{1};   // atomic: driftMod's send thread reads it (review DM-2)
    unsigned mxShownGen_ = 0;
    int mxShownPage_ = -1;
    int shownPage() const { return std::max(0, std::min(mmx::kPages - 1, getInt(mx(mxPage)))); }
    int rowOfShown(int r) const { return shownPage() * mmx::kRowsShown + r; }
    void mirrorsFromRow(int r)
    {
        const int j = rowOfShown(r);
        const mmx::RowCfg c = mxCfg(j);
        echo(mxr(r, rSrc), c.src); echo(mxr(r, rAmt), (float)std::lround(c.amt * 100.0f)); echo(mxr(r, rDir), c.bip ? 1.0f : 0.0f);
        echo(mxr(r, rMin), (float)std::lround(c.mn * 100.0f)); echo(mxr(r, rMax), (float)std::lround(c.mx * 100.0f));
        echo(mxr(r, rVia), c.via); echo(mxr(r, rVamt), (float)std::lround(c.vamt * 100.0f));
        echo(mxr(r, rShp), c.shp); echo(mxr(r, rSamt), (float)std::lround(c.samt * 100.0f));
        echoNorm(mxr(r, rTgtStep), 0.5f);
        setDisp(mxr(r, rTgtOn), mxTargetOn(j) ? 1.0f : 0.0f);
        textNotify(mxr(r, rLine1)); textNotify(mxr(r, rLine2)); textNotify(mxr(r, rTgtStep));
    }
    // a mirror turned / touched: the row takes it
    void rowFromMirrors(int r)
    {
        const int j = rowOfShown(r);
        mmx::RowCfg c = mxCfg(j);
        c.src = (uint8_t)getInt(mxr(r, rSrc)); c.amt = getInt(mxr(r, rAmt)) / 100.0f; c.bip = getBool(mxr(r, rDir));
        c.mn = getInt(mxr(r, rMin)) / 100.0f; c.mx = getInt(mxr(r, rMax)) / 100.0f;
        c.via = (uint8_t)getInt(mxr(r, rVia)); c.vamt = getInt(mxr(r, rVamt)) / 100.0f;
        c.shp = (uint8_t)getInt(mxr(r, rShp)); c.samt = getInt(mxr(r, rSamt)) / 100.0f;
        mxSetCfg(j, c);
        rowsChanged();
        mxShownGen_ = rowsGen_;   // the mirrors already show it
    }
    void mxPass()
    {
        if (mxShownPage_ < 0)   // the first pass: the toggles' stored states are no touch
            for (int r = 0; r < mmx::kRowsShown; ++r)
                for (int k : {rOpenSrc, rOpenTgt, rOpenVia, rOpenShp}) lastSeen_[mxr(r, k)] = getNormalised(mxr(r, k));
        const int page = shownPage();
        if (page != mxShownPage_)   // a page switch: the mirrors show the page's rows (a turn in the same pass is dropped)
        {
            mxShownPage_ = page; mxShownGen_ = rowsGen_;
            for (int r = 0; r < mmx::kRowsShown; ++r) mirrorsFromRow(r);
            lastSeen_[mx(mxPage)] = getNormalised(mx(mxPage));
        }
        const bool panel = mxPanelOpen();
        for (int r = 0; r < mmx::kRowsShown; ++r)
        {
            if (panel) { mxPanelKnobs(r); continue; }
            bool moved = false;
            for (int k : {rSrc, rAmt, rDir, rMin, rMax, rVia, rVamt, rShp, rSamt}) if (changed(mxr(r, k))) moved = true;
            if (moved) rowFromMirrors(r);
            if (changed(mxr(r, rTgtStep)))   // Q-Link 15: one step per detent through the row's PARAM list
            {
                const float v = getNormalised(mxr(r, rTgtStep));
                if (v != 0.5f) { mxStepTarget(rowOfShown(r), v > 0.5f ? 1 : -1); echoNorm(mxr(r, rTgtStep), 0.5f); }
            }
            if (changed(mxr(r, rOpenTgt))) mxOpenPanel(rowOfShown(r));
            if (changed(mxr(r, rOpenSrc))) openPicker(rowOfShown(r), 1);
            if (changed(mxr(r, rOpenVia))) openPicker(rowOfShown(r), 2);
            if (changed(mxr(r, rOpenShp))) openPicker(rowOfShown(r), 3);
        }
        pickerPass();
        if (mxShownGen_ != rowsGen_)   // a row changed elsewhere (a pick, the panel, a load): the mirrors follow
        {
            mxShownGen_ = rowsGen_;
            for (int r = 0; r < mmx::kRowsShown; ++r) mirrorsFromRow(r);
        }
        if (mxUsedGen_ != rowsGen_ || mxUsedPage_ != page) usedPass(page);
    }
    // the page tabs and the shown rows show used (a SOURCE or a TARGET) / empty (user 2026-12-18): only when a row changed
    unsigned mxUsedGen_ = 0; int mxUsedPage_ = -1;
    void usedPass(int page)
    {
        mxUsedGen_ = rowsGen_; mxUsedPage_ = page;
        bool used[mmx::kRows];
        for (int j = 0; j < mmx::kRows; ++j) used[j] = mxCfg(j).src != 0 || mxTargetOn(j);
        for (int p = 0; p < mmx::kPages; ++p)
        {
            bool u = false;
            for (int r = 0; r < mmx::kRowsShown; ++r) u = u || used[p * mmx::kRowsShown + r];
            setDisp(mx(mxPgUsed0 + p), u ? 1.0f : 0.0f);
        }
        for (int r = 0; r < mmx::kRowsShown; ++r) setDisp(mx(mxRowUsed0 + r), used[page * mmx::kRowsShown + r] ? 1.0f : 0.0f);
    }
    // after a project load (the host calls it where it resets its other touch state): the picker is closed, the restored
    // touch pad and open toggles are no touch, the mirrors show the loaded rows (a finger down before the load picks nothing)
    void mxAfterLoad()
    {
        pkKind_ = 0; pkGroup_ = 0;
        pkKindA_.store(0, std::memory_order_relaxed);
        echo(mx(mxPkOpen), 0);
        pkL_.down = false;
        pkL_.lastX = getNormalised(mx(mxPkTX)); pkL_.lastY = getNormalised(mx(mxPkTY));
        for (int r = 0; r < mmx::kRowsShown; ++r)
            for (int k : {rOpenSrc, rOpenTgt, rOpenVia, rOpenShp}) lastSeen_[mxr(r, k)] = getNormalised(mxr(r, k));
        mxShownPage_ = -1;
        ++rowsGen_;
    }
    // while the target panel is open the mirrors keep the row's values: drop the moves of the cells the panel does not use
    void mxSwallow(int r, std::initializer_list<int> fields) { for (int k : fields) changed(mxr(r, k)); }

    // ---- the SOURCE / VIA SOURCE / SHAPER picker (as the MPC's side panel; a finger list) ----
    int pkRow_ = 0, pkKind_ = 0, pkGroup_ = 0;   // kind 1 SOURCE, 2 VIA SOURCE, 3 SHAPER; group 0 the top
    int pkPrev_ = 0;   // the group a group was entered from (back returns there; percSeq: Other rows, 2026-12-18)
    std::atomic<int> pkRowA_{0}, pkKindA_{0}, pkGroupA_{0}, pkScrollA_{0};   // their copies for the texts (formatValue)
    bool pkDirty_ = false;
    flist::List pkL_;
    int pkItemsOf(int kind, int group, MxPkItem* it)
    {
        if (kind == 3) { int n = 0; for (int v = 0; v < mmx::kShapers; ++v) it[n++] = {v, 0, mmx::shaperName(v)}; return n; }
        return mxSrcItems(group, it, kMxPkMax);
    }
    int pkItems(MxPkItem* it) { return pkItemsOf(pkKind_, pkGroup_, it); }
    int pkValue()
    {
        const mmx::RowCfg c = mxCfg(pkRow_);
        return pkKind_ == 1 ? c.src : (pkKind_ == 2 ? c.via : c.shp);
    }
    int pkGroupOf(int v) { return pkKind_ == 3 ? 0 : mxSrcGroupOf(v); }
    void openPicker(int row, int kind)
    {
        pkRow_ = row; pkKind_ = kind;
        pkGroup_ = pkGroupOf(pkValue());
        pkPrev_ = 0;
        pkShowCurrent();
        echo(mx(mxPkOpen), (float)kind);
        lastSeen_[mx(mxPkOpen)] = getNormalised(mx(mxPkOpen));
    }
    void pkShowCurrent()   // the list shows the current choice (or the group holding it)
    {
        MxPkItem it[kMxPkMax];
        const int n = pkItems(it), v = pkValue(), g = pkGroupOf(v);
        int at = 0;
        for (int i = 0; i < n; ++i) if ((it[i].group == 0 && it[i].value == v) || (it[i].group > 0 && it[i].group == g)) at = i;
        pkL_.rows = kMxPkRows; pkL_.pitch = kMxPkPitch; pkL_.count = n; pkL_.scroll = 0; pkL_.show(at);
        pkDirty_ = true;
    }
    void pickerPass()
    {
        if (changed(mx(mxPkOpen)) && getInt(mx(mxPkOpen)) == 0) pkKind_ = 0;   // a tap outside closed it
        if (pkKind_ == 0) return;
        if (changed(mx(mxPkBack)) && getBool(mx(mxPkBack))) { echo(mx(mxPkBack), 0); pkGroup_ = pkPrev_; pkPrev_ = 0; pkShowCurrent(); }
        bool scroll = false;
        const int t = pkL_.touch(getNormalised(mx(mxPkTX)), getNormalised(mx(mxPkTY)), &scroll);
        if (scroll) pkDirty_ = true;
        if (t >= 0)
        {
            MxPkItem it[kMxPkMax];
            const int n = pkItems(it);
            if (t < n && it[t].group > 0) { pkPrev_ = pkGroup_; pkGroup_ = it[t].group; pkShowCurrent(); }
            else if (t < n)
            {
                mmx::RowCfg c = mxCfg(pkRow_);
                (pkKind_ == 1 ? c.src : (pkKind_ == 2 ? c.via : c.shp)) = (uint8_t)it[t].value;
                mxSetCfg(pkRow_, c);
                rowsChanged();
                pkKind_ = 0;
                echo(mx(mxPkOpen), 0);
                lastSeen_[mx(mxPkOpen)] = getNormalised(mx(mxPkOpen));
                return;
            }
        }
        if (!pkDirty_) return;
        pkDirty_ = false;
        MxPkItem it[kMxPkMax];
        const int n = pkItems(it), v = pkValue(), g = pkGroupOf(v);
        pkRowA_.store(pkRow_, std::memory_order_relaxed); pkKindA_.store(pkKind_, std::memory_order_relaxed);
        pkGroupA_.store(pkGroup_, std::memory_order_relaxed); pkScrollA_.store(pkL_.scroll, std::memory_order_relaxed);
        textNotify(mx(mxPkTitle));
        setDisp(mx(mxPkBackOn), pkGroup_ ? 1.0f : 0.0f);
        for (int r = 0; r < kMxPkRows; ++r)
        {
            const int e = pkL_.scroll + r;
            const bool has = e < n;
            textNotify(mx(mxPkRow0 + r));
            const bool cur = has && ((it[e].group == 0 && it[e].value == v) || (it[e].group > 0 && it[e].group == g));
            setDisp(mx(mxPkSel0 + r), cur ? 1.0f : 0.0f);
            setDisp(mx(mxPkArrow0 + r), has && it[e].group > 0 ? 1.0f : 0.0f);
            setDisp(mx(mxPkTick0 + r), has && it[e].group == 0 && it[e].value == v ? 1.0f : 0.0f);
        }
        float bx[flist::kBarPieces], by[flist::kBarPieces];
        pkL_.bar(bx, by);
        for (int p = 0; p < flist::kBarPieces; ++p) { setDispN(mx(mxPkBar0 + 2 * p), bx[p]); setDispN(mx(mxPkBar0 + 2 * p + 1), by[p]); }
    }
