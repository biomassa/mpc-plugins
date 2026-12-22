"""The MATRIX page of our plugins: a copy of the MPC's Track Edit > MOD MATRIX page (measured on the MPC One G2,
MPC OS 3.11, 2026-12-17; notes/mpc-plugins/mockups/modmatrix/mpc-reference), moved up 110 px into the plugin's page
area, plus the SOURCE / VIA / SHAPER picker. First built for driftMod (user decisions 2026-12-16/17).

The plugin's make_skin.py sets H to itself (a module with P, prm, pic, image, value_label, name_label, seen, panel,
DEFS and OUT), then calls matrix_page(head, tab, lists) and, after its own pictures, mx_pictures(). Mirror parameter
indices come from the fixed field order of common/mod_matrix_params.h (the mirrors share their names).
"""
import os

from PIL import Image, ImageDraw

import skin_ui
from skin_ui import _entry, _label, _button, xypad

H = None   # the plugin's make_skin module

# ---- MATRIX (user 2026-12-16/17): a copy of the MPC's Track Edit > MOD MATRIX page (measured on the MPC One G2, MPC OS
# 3.11; notes/mpc-plugins/mockups/modmatrix/mpc-reference), moved up by 110 px into the plugin's page area ----
MX_RED, MX_FOCUS = (0xd3, 0x11, 0x45), "ffe81f40"
MX_ROW_Y, MX_ROW_H, MX_ROW_P = 160, 112, 116
MX_TAB_Y, MX_TAB_H = 8, 68
# (header, cell x0, cell x1, light box x0 or None (a knob cell), kind); the boxes as measured
MX_COLS = [("SOURCE", 8, 168, 8, "src"), ("AMT", 170, 299, None, "amt"), ("TARGET", 301, 460, 301, "tgt"),
           ("DIR", 462, 534, 471, "dir"), ("MIN", 536, 608, 545, "min"), ("MAX", 610, 682, 619, "max"),
           ("VIA SOURCE", 684, 852, 693, "via"), ("AMT", 854, 981, None, "vamt"), ("SHAPER", 983, 1142, 983, "shp"),
           ("AMT", 1144, 1271, None, "samt")]
MX_KNOB = 64
# font heights: the plugin's labels draw at about 2/3 of the MPC's own text at the same height (measured 2026-12-17:
# "None" 11 px high at 26 against the MPC's 17 px), so these are scaled to look as the MPC's page
MX_VAL_PX, MX_HDR_PX, MX_L1_PX, MX_L2_PX, MX_PKT_PX, MX_PKR_PX = 40, 32, 32, 36, 48, 36
MX_PK_W, MX_PK_TITLE, MX_PK_ROWS, MX_PK_PITCH = 426, 110, 6, 80   # the picker (src/dm_params.h kMxPkRows / kMxPkPitch)
MX_PARAM = {"src": "Source", "amt": "Amt", "dir": "Dir", "min": "Min", "max": "Max", "via": "Via", "vamt": "Via Amt",
            "shp": "Shaper", "samt": "Shp Amt", "tgt": "Target"}
MX_OPEN = {"src": "osrc", "tgt": "otgt", "via": "ovia", "shp": "oshp"}


MX_FIELDS = ["Source", "Amt", "Dir", "Min", "Max", "Via", "Via Amt", "Shaper", "Shp Amt", "Target", "osrc", "otgt", "ovia",
             "oshp", "Line 1", "Line 2", "Tgt On"]   # src/dm_params.h MxRowField (the order is fixed)


def mxp(name):
    """'Mx2 Amt' -> 'Parameter N' of shown row 2's AMT mirror, by position (the mirrors share their names)."""
    r, f = name.split(" ", 1)
    return f"Parameter {H.P['Mx Page'] + 1 + (int(r[2:]) - 1) * len(MX_FIELDS) + MX_FIELDS.index(f)}"


def mx_qlink(r, field):
    """The parameter number for the Q-Link of shown row r (0-3): SOURCE, AMT and VIA AMT turn the helper parameters, the
    last ones of the plugin (common/mod_matrix_params.h kMxHelpN), Target its own."""
    if field == "Target":
        return int(mxp(f"Mx{r + 1} Target").split()[1])
    return H.P["Row Used 4"] + 1 + 3 * r + ("Source", "Amt", "Via Amt").index(field)


def mx_def(name, actions, children):
    H.DEFS[name] = {"version": 2, "actions": actions,
                  "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": "00000000", "image": ""},
                                     "unfocussed": {"version": 1, "colour": "00000000", "image": ""}},
                  "ignoreMousePresses": False, "disableCoarseDataWheel": False, "componentsData": children}
    return name


def act(on, handler, handle, extra=""):
    return {"version": 1, "onAction": on, "handler": handler, "handleName": handle, "additionalData": extra}


def mx_focus(w, h):
    e = _entry("focus", "Focus", {"version": 1, "backgroundColour": "0dffffff", "outlineColour": MX_FOCUS,
                                  "backgroundInset": 4.0, "outlineThickness": 1.0}, f"0 0 {w} {h}")
    e["bounds"]["whenVisible"] = "WhenFocussed"
    return e


def mx_cell(r, kind, x, y, w, h):
    """One cell of shown row r: a component with the focus ring; a touch moves the Q frame to the row (user 2026-12-17:
    as our pages, not as the MPC); a double tap / Enter opens the picker / TARGET panel (SOURCE, TARGET, VIA, SHAPER) or
    the knob overlay (MIN, MAX, the AMT knobs; the MPC opens the same overlay, measured 2026-12-17)."""
    row = f"Mx{r + 1} "
    data = mxp(row + MX_PARAM[kind])
    acts = [act("Mouse Down", "Q-Link", mxp(row + "Target"))]   # TARGET: the one mirror a Q-Link turns itself (mx_qlink)
    if kind in MX_OPEN:   # one tap opens the picker / TARGET panel (user 2026-12-18; was a double tap as on the MPC)
        acts += [act("Mouse Down", "Toggle Switch", mxp(row + MX_OPEN[kind])), act("Enter Pressed", "Toggle Switch", mxp(row + MX_OPEN[kind]))]
    elif kind in ("dir", "min", "max"):
        pass   # DIR: the button inside toggles; MIN / MAX drag in place, no knob overlay (user 2026-12-18)
    else:
        acts += [act("Double Click", "Show Overlay", "Data", "knob overlay"), act("Enter Pressed", "Show Overlay", "Data", "knob overlay")]
    kids = [mx_focus(w, h)]
    if kind in ("src", "via", "shp"):
        kids.append(_label("value", "Data", "Value", f"0 0 {w} {h}", MX_VAL_PX, "ffffffff", "horizontallyCentred verticallyCentred"))
    elif kind in ("min", "max"):   # the number itself drags: vertical, up = more (user 2026-12-18; SDK ValueSlider knob)
        kids.append(_entry("value", "Knob", {"version": 4, "knobType": "ValueSlider",
                                              "textStyle": {"version": 1, "font": {"version": 1, "name": "Titillium Web", "style": "Regular",
                                                                                   "height": float(MX_VAL_PX)},
                                                            "colour": "ffffffff", "justification": "horizontallyCentred verticallyCentred",
                                                            "case": "Original"},
                                              "dragOrientation": "Vertical", "handleName": "Data"}, f"0 0 {w} {h}"))
    elif kind == "tgt":   # two lines while the row has a target (white, user 2026-12-17), else "None" in the middle
        on, off = f"IndexedEnabling/1/2/{mxp(row + 'Tgt On')}", f"IndexedEnabling/0/2/{mxp(row + 'Tgt On')}"
        kids += [_label("l1", mxp(row + "Line 1"), "Value", f"4 12 {w - 8} 42", MX_L1_PX, "ffffffff", "horizontallyCentred verticallyCentred", [on]),
                 _label("l2", mxp(row + "Line 2"), "Value", f"4 54 {w - 8} 46", MX_L2_PX, "ffffffff", "horizontallyCentred verticallyCentred", [on]),
                 _label("l0", mxp(row + "Line 2"), "Value", f"0 0 {w} {h}", MX_VAL_PX, "ffffffff", "horizontallyCentred verticallyCentred", [off])]
    elif kind == "dir":   # a two-state button: the MPC draws arrow (off) / +- (on) itself; a tap toggles
        kids.append(_button("d", "Data", "dm_mxdir_bi.png", "dm_mxdir_uni.png", 1, 1, f"{(w - 64) // 2} {(h - 40) // 2} 64 40"))
    else:   # a knob: the MPC's ring with the red arc, the value under it
        strip_ = "dm_mxknob_bi.png" if kind == "amt" else "dm_mxknob_uni.png"
        kids += [_entry("knob", "Knob", {"version": 2, "knobType": "FilmStrip", "filmStrip": strip_, "numFrames": 201 if kind == "amt" else 101,
                                         "invert": False, "handleName": "Data"}, f"{(w - MX_KNOB) // 2} 12 {MX_KNOB} {MX_KNOB}"),
                 _label("value", "Data", "Value", f"0 72 {w} 36", MX_HDR_PX, "ffffffff", "horizontallyCentred verticallyCentred")]
    name = mx_def(f"mx_{kind}{r}", acts, kids)
    e = _entry(f"mxc_{kind}{r}", name, {"version": 1, "handleName": "Data"}, f"{x} {y} {w} {h}")
    e["handle remapping"]["map"] = [{"key": "Data", "value": data}]
    e["bounds"]["acceptsHWFocus"] = "Yes"
    return e


def base_label(tag, rect, text, handle, vis=None):
    """How the rows reach the target (user 2026-12-18): "around CENTRE" in driftMod, "from 0" in the sequencers and
    the MPE plugins; white 28 px (user 2026-12-18; 22 px rendered too small); a fixed-name label on any parameter handle (Text labels do not draw on the G2)."""
    return _label(tag, f"WithName[{text}]/{handle}", "Name", rect, 28, "ffffffff", "left verticallyCentred", vis)


def matrix_page(head, t, lists):
    x = []
    # pages 1-8 (radio buttons on Mx Page): as the MPC (user 2026-12-17): the shown page lighter, white, a red underline
    xs = [round(8 + i * (1272 - 8 + 4) / 8) for i in range(9)]
    # the number orange while the page has a used row, else green (user 2026-12-18: MPC orange, driftMod lime)
    for i in range(8):
        w = xs[i + 1] - 4 - xs[i]
        pu = H.prm(f"Pg Used {i + 1}")
        for st, col in (("u", MX_USED), ("e", MX_EMPTY)):
            on = H.pic(f"dm_mxpg{i}{st}_on.png", w, MX_TAB_H, str(i + 1), (0x2e, 0x2e, 0x33), col, 22)
            off = H.pic(f"dm_mxpg{i}{st}_off.png", w, MX_TAB_H, str(i + 1), (0x23, 0x23, 0x26), col, 22)
            MX_UNDERLINE.append(on)
            x.append(_button(f"mxpg{i}{st}", H.prm("Mx Page"), on, off, i, 8, f"{xs[i]} {MX_TAB_Y} {w} {MX_TAB_H}",
                             [f"IndexedEnabling/{1 if st == 'u' else 0}/2/{pu}"]))
    for k, (hd, x0, x1, _, kind) in enumerate(MX_COLS):
        x.append(_label(f"mxh{k}", f"WithName[{hd}]/{mxp('Mx1 ' + MX_PARAM[kind])}", "Name", f"{x0} 82 {x1 - x0 + 1} 38", MX_HDR_PX, "ffffffff",
                        "horizontallyCentred verticallyCentred"))
        if kind == "tgt":   # the base under the TARGET heading (user 2026-12-18)
            e = base_label("mxbase", f"{x0} 120 {x1 - x0 + 1} 38", H.MX_BASE, mxp('Mx1 ' + MX_PARAM[kind]))
            e["componentData"]["data"]["textStyle"]["justification"] = "horizontallyCentred verticallyCentred"
            x.append(e)
    for r in range(4):
        y = MX_ROW_Y + r * MX_ROW_P
        x.append(H.image(f"mxrow{r}", "0", f"8 {y} 1264 {MX_ROW_H}", img="dm_mxrow.png"))
        ru = H.prm(f"Row Used {r + 1}")   # a 6 px strip at the left: orange used, green empty (user 2026-12-18)
        x += [H.image(f"mxru{r}", "ff%02x%02x%02x" % MX_USED, f"8 {y} 6 {MX_ROW_H}", vis=[f"IndexedEnabling/1/2/{ru}"]),
              H.image(f"mxre{r}", "ff%02x%02x%02x" % MX_EMPTY, f"8 {y} 6 {MX_ROW_H}", vis=[f"IndexedEnabling/0/2/{ru}"])]
        for _, x0, x1, box, kind in MX_COLS:
            if box is not None and kind != "src":
                cx0, cw = box - 1, x1 - box + 3
            elif box is not None:
                cx0, cw = x0, x1 - x0 + 2
            else:
                cx0, cw = x0 + 10, x1 - x0 - 19
            x.append(mx_cell(r, kind, cx0, y, min(cw, 1272 - cx0), MX_ROW_H))
    x += H.panel("x", head, lists) + picker(lists) + H.seen()
    skin_ui.add_to_tab(t, x)
    t["qlinkBoundsData"] = [f"5 {MX_ROW_Y + r * MX_ROW_P - 2} 1270 {MX_ROW_H + 4}" for r in range(4)]


MX_UNDERLINE = []   # the page-button pictures that get the red underline
MX_USED, MX_EMPTY = (0xe8, 0x89, 0x2f), (0x9c, 0xd9, 0x4d)   # used: MPC orange (Q-Link frame); empty: driftMod lime (user 2026-12-18)


def picker(lists):
    """The SOURCE / VIA SOURCE / SHAPER picker, as the MPC's left side panel (user 2026-12-17: 80 px rows): the page
    dimmed behind it (a tap there closes it), a title bar, the rows (the current one lighter with a tick, groups with an
    arrow), a back arrow inside a group. Shown while Pk Open is 1-3."""
    op = f"RangedEnabling/1/3/4/{H.prm('Pk Open')}"
    # review C-13 (user 2026-12-19): the dim layer is a colour rectangle (it was a one-colour 1280 x 628 picture) and the
    # tap that closes the picker a transparent button over it (a button reacts over its whole bounds, measured)
    clear = "dm_mxclear.png"
    kids = [H.image("pkdimc", "b3000000", "0 0 1280 628"),
            _button("pkdim", H.prm("Pk Open"), clear, clear, 0, 4, "0 0 1280 628"),
            H.image("pkbg", "ff171717", f"0 0 {MX_PK_W} 628"),
            H.image("pktitlebg", "ff2f2f34", f"0 0 {MX_PK_W} {MX_PK_TITLE}")]
    bon, boff = f"IndexedEnabling/1/2/{H.prm('Pk Back On')}", f"IndexedEnabling/0/2/{H.prm('Pk Back On')}"
    kids += [H.value_label("pktitle", "Pk Title", f"55 0 {MX_PK_W - 60} {MX_PK_TITLE}", MX_PKT_PX, vis=[boff]),
             H.value_label("pktitleb", "Pk Title", f"100 0 {MX_PK_W - 105} {MX_PK_TITLE}", MX_PKT_PX, vis=[bon])]
    y0 = MX_PK_TITLE
    for r in range(MX_PK_ROWS):
        y = y0 + r * MX_PK_PITCH
        kids += [H.image(f"pksel{r}", "ff6a6a6c", f"0 {y} {MX_PK_W - 12} {MX_PK_PITCH}", vis=[f"IndexedEnabling/1/2/{H.prm(f'Pk Sel {r + 1}')}"]),
                 H.value_label(f"pkrow{r}", f"Pk Row {r + 1}", f"50 {y} 300 {MX_PK_PITCH}", MX_PKR_PX),
                 H.image(f"pktick{r}", "0", f"356 {y + 20} 40 40", vis=[f"IndexedEnabling/1/2/{H.prm(f'Pk Tick {r + 1}')}"], img="dm_mxtick.png"),
                 H.image(f"pkarrow{r}", "0", f"356 {y + 20} 40 40", vis=[f"IndexedEnabling/1/2/{H.prm(f'Pk Arrow {r + 1}')}"], img="dm_mxarrow.png")]
    h = MX_PK_ROWS * MX_PK_PITCH - 4
    # the position bar pieces are XY pads too: they go UNDER the list's touch pad, else they take the drags (seen on
    # the MPC 2026-12-17; percSeq's lists do the same)
    _, bars = skin_ui.bar_pictures(H.OUT, "dm")
    bx = MX_PK_W - 10
    bar = [xypad(f"pkbar{k}", H.prm(f"PkBar X{k}"), H.prm(f"PkBar Y{k}"), bars[k], f"-30 {y0} {bx + 30 + 6} {h + (1 << k)}") for k in range(10)]
    kids[3:3] = bar   # over the panel background, under the rows and the touch pad
    kids.append(xypad("pktouch", f"ResetOnGestureEnd/{H.prm('Pk X')}", f"ResetOnGestureEnd/{H.prm('Pk Y')}", "dm_none.png",
                      f"0 {y0} {MX_PK_W - 12} {h + 16}"))
    kids.append(_button("pkback", H.prm("Pk Back"), "dm_mxback.png", "dm_mxback.png", 1, 1, f"0 0 100 {MX_PK_TITLE}", [bon]))
    for e in kids:
        b = e["bounds"]
        b["version"] = 2
        b["additionalInvalidatingHandles"] = [op] + b.get("additionalInvalidatingHandles", [])
    return lists._container("dm_mxpicker", kids, "0 0 1280 628", [op], hide_qlink=True)


def matrix_line(tag, which, colour, y):
    """The MATRIX line of a modulator page (user 2026-12-17): the heading in the page accent, then the rows this modulator
    feeds and their targets, white 28 px (read-only)."""
    hexc = "ff%02x%02x%02x" % colour
    return [H.name_label(f"{tag}mxh", "MATRIX", which, f"23 {y} 150 50", 28, hexc),
            H.value_label(f"{tag}mxl", which, f"180 {y} 1077 50", 28)]


def mx_pictures():
    """The MATRIX page's pictures: the row background, the knob strips, DIR, the picker's tick / arrow / back / dim."""
    row = Image.new("RGBA", (1264, MX_ROW_H), (0x23, 0x23, 0x26, 255))
    d = ImageDraw.Draw(row)
    for _, x0, x1, box, _k in MX_COLS:
        if box is not None:
            d.rectangle([box - 8, 0, x1 - 8, MX_ROW_H - 1], fill=(0x27, 0x27, 0x2b, 255))
    for gx in (169, 300, 853, 982, 1143):
        d.line([gx - 8, 0, gx - 8, MX_ROW_H - 1], fill=(0x17, 0x17, 0x17, 255))
    row.save(os.path.join(H.OUT, "dm_mxrow.png"))
    # knobs (measured: a 64 px black ring, the track 26-30 px from the centre, a gap at the bottom, the arc MPC red,
    # the inner disc #242428); bipolar from the top, unipolar from the start of the sweep
    S = 4
    for nm, frames, bip in (("dm_mxknob_bi.png", 201, True), ("dm_mxknob_uni.png", 101, False)):
        st = Image.new("RGBA", (MX_KNOB, MX_KNOB * frames), (0, 0, 0, 0))
        for f in range(frames):
            v = f / (frames - 1)
            big = Image.new("RGBA", (MX_KNOB * S, MX_KNOB * S), (0, 0, 0, 0))
            g = ImageDraw.Draw(big)
            c = MX_KNOB * S / 2
            def ring(r):
                return [c - r * S, c - r * S, c + r * S, c + r * S]
            g.ellipse(ring(31.5), fill=(0x05, 0x05, 0x06, 255))
            # PIL angles: 0 = 3 o'clock, clockwise; the sweep runs from 120 (7 o'clock) to 60 (5 o'clock), 300 degrees
            g.arc(ring(28.5), 120, 420, fill=(0x2c, 0x2c, 0x30, 255), width=int(4.5 * S))
            if bip:
                a0, a1 = sorted((270, 270 + (v - 0.5) * 300))
            else:
                a0, a1 = 120, 120 + v * 300
            if a1 - a0 > 0.5:
                g.arc(ring(28.5), a0, a1, fill=MX_RED + (255,), width=int(4.5 * S))
            g.ellipse(ring(24.5), fill=(0x05, 0x05, 0x06, 255))
            g.ellipse(ring(23), fill=(0x24, 0x24, 0x28, 255))
            st.paste(big.resize((MX_KNOB, MX_KNOB), Image.LANCZOS), (0, f * MX_KNOB))
        st.save(os.path.join(H.OUT, nm))
    # DIR: the MPC's arrow (unipolar) and +/- (bipolar), white
    for nm, bi in (("dm_mxdir_uni.png", False), ("dm_mxdir_bi.png", True)):
        im = Image.new("RGBA", (64 * S, 40 * S), (0, 0, 0, 0))
        g = ImageDraw.Draw(im)
        if bi:
            g.line([22 * S, 14 * S, 42 * S, 14 * S], fill=(255, 255, 255, 255), width=int(2.5 * S))
            g.line([32 * S, 4 * S, 32 * S, 24 * S], fill=(255, 255, 255, 255), width=int(2.5 * S))
            g.line([22 * S, 32 * S, 42 * S, 32 * S], fill=(255, 255, 255, 255), width=int(2.5 * S))
        else:
            g.line([17 * S, 20 * S, 40 * S, 20 * S], fill=(255, 255, 255, 255), width=int(2.5 * S))
            g.polygon([(37 * S, 14 * S), (48 * S, 20 * S), (37 * S, 26 * S)], fill=(255, 255, 255, 255))
        im.resize((64, 40), Image.LANCZOS).save(os.path.join(H.OUT, nm))
    # the picker: tick, group arrow, back arrow (white), the dimmed page behind the panel (about 70 % black, measured)
    im = Image.new("RGBA", (40 * S, 40 * S), (0, 0, 0, 0))
    ImageDraw.Draw(im).line([(9 * S, 21 * S), (16 * S, 28 * S), (31 * S, 12 * S)], fill=(255, 255, 255, 255), width=3 * S, joint="curve")
    im.resize((40, 40), Image.LANCZOS).save(os.path.join(H.OUT, "dm_mxtick.png"))
    for nm, flip in (("dm_mxarrow.png", False), ("dm_mxback.png", True)):
        w, h = (40, 40) if not flip else (100, MX_PK_TITLE)
        im = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
        g = ImageDraw.Draw(im)
        cx, cy = w * S / 2, h * S / 2
        sgn = -1 if flip else 1
        g.line([cx - sgn * 12 * S, cy, cx + sgn * 8 * S, cy], fill=(255, 255, 255, 255), width=int(2.5 * S))
        g.polygon([(cx + sgn * 5 * S, cy - 6 * S), (cx + sgn * 14 * S, cy), (cx + sgn * 5 * S, cy + 6 * S)], fill=(255, 255, 255, 255))
        im.resize((w, h), Image.LANCZOS).save(os.path.join(H.OUT, nm))
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(H.OUT, "dm_mxclear.png"))   # review C-13
    for nm in MX_UNDERLINE:   # the shown page: a 4 px red line at the bottom
        im = Image.open(os.path.join(H.OUT, nm))
        ImageDraw.Draw(im).rectangle([1, im.height - 4, im.width - 1, im.height - 1], fill=MX_RED + (255,))
        im.save(os.path.join(H.OUT, nm))


