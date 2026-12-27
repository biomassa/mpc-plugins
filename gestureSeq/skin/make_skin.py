#!/usr/bin/env python3
"""gestureSeq skin (hand-written, in skins/): run after parameter or ui.json changes. Needs build/params.json.

Pages (user, 2026-12-01; Q-Link groups are ROWS, bank direction RowTopDown; the SEQ page: COLUMNS):
- SEQ (first tab, user 2026-12-06; plan sections 15-18, mock-up G3_seq_decided.png): the piano roll of the edited
  sequence (rows = mapped pad keys, labels "octave.degree"), the ruler, the header (SEQ, NOTE, DEG, page < n/m >,
  ALL COPY PASTE DEL UNDO DUP, SELECT ERASE) and the Q-Link panel (columns Note Deg Move PROB / Seq Steps Page /
  Rate Zoom Nudge / COPY SEQ PASTE SEQ CLEAR SEQ TRIM), REC DUB PLAY STOP and the SNAP / FREE switch.
- TUNE: SCALE list (7 rows) over MAPPING list (2 rows) on the left; on the right two rows of four value cells
  (Root, Root Tune, Voices, First Track / Bend Up, Bend Down, Curve, Velocity); the status line at the bottom.
- SETUP row 2 (0.2.0): Bend Up, Bend Down, Curve, Input.
  Q-Links 13-16 and 9-12: the cells; Q-Link 5 scrolls SCALE, Q-Link 6 scrolls MAPPING.
- EXPR: rows X, Y, Z, R (R = release velocity, 0.2.0; rows as on FADERS); FADERS (sub-pages F1-F4, F5-F8): rows F1 .. F8. Each row: two slots, each a half-height ASSIGN
  button (amber while assigned), the target name under it, and a Min and a Max fader. Row Q-Links: 1 Min, 1 Max,
  2 Min, 2 Max (EXPR bank 4 = row R, 0.2.0).
- CC OUT (third FADERS sub-page): F1 CC .. F8 CC, the CC each fader sends (Off = none).
- The assign panel (over EXPR and FADERS while Assign Open = On): title "ASSIGN X1", PARAM list (9 rows); right column
  LEARN, the status text, UNLINK, POPULATE; X closes it.

The kit components (knob overlay, faderUni ...) come from the SDK generator (tools/gen_ui.py) run on ui.json.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
SDK = os.path.normpath(os.path.join(PROJECT, "..", ".."))
OUT = os.path.join(PROJECT, "skins")
sys.path.insert(0, os.path.join(PROJECT, "..", "common"))
sys.path.insert(0, os.path.join(SDK, "tools"))
import skin_ui  # noqa: E402
import bits_skin  # noqa: E402  (user 2026-12-15: the BITS page of the seqs)
import search_skin  # noqa: E402  (user 2026-12-16: the PARAM list search)
import matrix_skin  # noqa: E402  the MATRIX page (user 2026-12-17)
MX_BASE = "from 0"   # how the MATRIX rows reach a target (user 2026-12-18)
from matrix_skin import mxp, matrix_page, mx_pictures  # noqa: E402
BIT_NAMES = {"bit": "Bit", "copy": "Copy Bit", "paste": "Paste Bit", "clear": "Clear Bit"}
import make_ui_kit  # noqa: E402

TAG = "smp"
P = {}
KIT_THEME = "mono"
FADER_W = 200              # the narrow Min / Max faders (slot width); strip FADER_W - 30
ASSIGN_W, ASSIGN_H = 130, 44
SLOT_GAP = 8
LABEL_X, LABEL_W = 10, 48
SLOT_X0 = (64, 630)        # the two slots of a row
FADERS_Y = (40, 190, 340, 490)   # row tops (a fader is 107 px tall)
EXPR_Y = FADERS_Y          # 0.2.0: four rows X, Y, Z, R (was 44, 244, 444 for three)
WHITE, DARK = "ffffffff", "ff1e1d1e"   # (light grey labels are white: user 2026-12-19)


def prm(name):
    return f"Parameter {P[name]}"


def entry(name, wtype, data, rect, remap=None, focus="No", vis=None):
    e = skin_ui._entry(name, wtype, data, rect, vis)
    e["bounds"]["acceptsHWFocus"] = focus
    if remap:
        e["handle remapping"]["map"] = [{"key": "Data", "value": remap}]
    return e


def label(name, handle, kind, rect, h, colour, just="left verticallyCentred", vis=None, text=None):
    e = skin_ui._label(name, handle, kind, rect, h, colour, just, vis)
    if text is not None:
        e["componentData"]["data"]["text"] = text
    return e


def text(name, t, rect, h, colour, just="left verticallyCentred", vis=None):
    return label(name, "Invalid", "Text", rect, h, colour, just, vis, t)


def button(name, handle, on_img, off_img, bid, n, rect, vis=None):
    return skin_ui._button(name, handle, on_img, off_img, bid, n, rect, vis)


def block(head, key):
    """(start, end) of the {"key": key, "value": ...} object in the TUI text."""
    i = head.index(f'"key": "{key}"')
    start = head.rindex("{", 0, i)
    depth, j = 0, start
    while True:
        ch = head[j]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return start, j + 1
        elif ch == '"':
            j += 1
            while head[j] != '"':
                j += 2 if head[j] == "\\" else 1
        j += 1


def narrow_fader(head):
    """faderNarrow: the generated faderUni at FADER_W px (name left, value right on one line, strip under it)."""
    a, b = block(head, "faderUni")
    d = json.loads(head[a:b])
    d["key"] = "faderNarrow"
    for e in d["value"]["componentsData"]:
        n = e["componentData"]["name"]
        if n == "focus":
            e["bounds"]["bounds"] = f"0 0 {FADER_W} 107"
        elif n in ("name", "value"):   # as driftLoop: names 34 px white, values 4 px larger than the kit's (user)
            st = e["componentData"]["data"]["textStyle"]
            st["font"]["height"] = 34.0 if n == "name" else 30.0
            st["colour"] = "ffffffff"
            st["justification"] = ("left" if n == "name" else "right") + " verticallyCentred"
            e["bounds"]["bounds"] = f"10 4 {FADER_W - 20} 44"
        elif n == "fader":
            e["componentData"]["data"]["filmStrip"] = f"{TAG}_fader.png"
            e["bounds"]["bounds"] = f"15 54 {FADER_W - 30} 36"
    return head[:b] + ",\n" + json.dumps(d) + head[b:]


def tab(name, key, sub, children, qbounds):
    return {"version": 1, "tabName": name, "fnKeyIndex": key, "fnKeySubIndex": sub,
            "componentDefinition": {"version": 2, "actions": [],
                                    "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": "ff1e1d1e", "image": ""},
                                                       "unfocussed": {"version": 1, "colour": "ff1e1d1e", "image": ""}},
                                    "ignoreMousePresses": False, "disableCoarseDataWheel": True, "componentsData": children},
            "qlinkBoundsData": qbounds}


# ---- the SEQ page ---------------------------------------------------------------------------------------------
# geometry: must match src/GestureSeq.cpp (kGW, kGH, kPARK, kPARKT, kOFF, kNoteH ...)
GX, GY, GW, GH = 70, 88, 880, 540
RY, RH = 44, 40
PARK, PARKT, OFF = 40, 44, 1100
NOTEH, NOTCHW, NUMW, LABH = 24, 4, 40, 17
MARKW, MARKH, ARML, ARMT = 19, 34, 22, 4
RULER_PAD_H = 2628
PANELX, QCOLW = 998, 68
SHOWN, PIECES, LEVELS, ROWS, STEPLINES, NUMS = 64, 10, 4, 16, 65, 64
OCT_MIN, OCT_N, OCT_COPIES = -2, 15, 16
DOTX = 36                                  # user: the dot of "octave.degree" in one column
SELBG_W, STAT_W = 130, 360                 # the boxes behind "SEL n" and the status text (the longest text fits)
ROLL_C, RULER_C, AMBER, TEAL, GREEN = "1a1a1a", "262626", "d9a64d", "5dcaa5", "6cc04a"
REC_C, DUB_C, PLAY_C = "ff3b30", "ff9500", "d31145"   # user: recording full colour, armed about 40 %; playhead red
LEVEL_F = (1.0, 0.75, 0.5, 0.3)            # user: PROB 100 %; 70-95 %; 35-65 %; 0-30 %
TRANS_Y, TRANS_H, SNAP_Y, SNAP_H = 488, 50, 548, 50
ACTIONS = (("all", "ALL", "All"), ("copy", "COPY", "Copy"), ("paste", "PASTE", "Paste"), ("del", "DEL", "Del"),
           ("undo", "UNDO", "Undo"), ("dup", "DUP", "Dup"))
# Q-Link columns (user, plan sec. 15): the names on the page
SEQ_BANKS = [[("Note", "Note"), ("Deg", "Deg"), ("Move", "Move"), ("PROB", "PROB")],
             [("Bit", "Bit"), ("Steps", "Steps"), ("Page", "Page")],
             [("Rate", "Rate"), ("Zoom", "Steps/Page"), ("Nudge", "Nudge")]]
NO_DRAG = {"Note", "Move"}                 # as scalaSeq: values the plugin limits get no drag
FIXED0 = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
          "displayString '' name '' value 0")


def hexc(c):
    return tuple(int(c[i:i + 2], 16) for i in (0, 2, 4))


def mix(c0, c1, f):
    a, b = hexc(c0), hexc(c1)
    return tuple(round(a[i] + (b[i] - a[i]) * f) for i in range(3))


def fill_png(name, w, h, rgb, alpha=255):
    from PIL import Image
    Image.new("RGBA", (w, h), tuple(rgb) + (alpha,)).save(os.path.join(OUT, name))
    return name


def font(size, bold=False):
    return skin_ui._font(size, bold)   # Titillium Web (common/fonts; user 2026-12-19)


def text_pic(name, w, h, text, rgb, size, bold=False, align="centre", bg=None):
    """A picture with text (transparent unless bg); lines split at '\n'; align centre / left / right."""
    from PIL import Image, ImageDraw
    im = Image.new("RGBA", (w, h), (0, 0, 0, 0) if bg is None else tuple(bg) + (255,))
    d = ImageDraw.Draw(im)
    f = font(size, bold)
    lines = text.split("\n")
    boxes = [d.textbbox((0, 0), t, font=f) for t in lines]
    lh = max(b[3] - b[1] for b in boxes) if boxes else 0
    gap = 4
    y = (h - (lh * len(lines) + gap * (len(lines) - 1))) / 2
    for t, b in zip(lines, boxes):
        tw = b[2] - b[0]
        x = (w - tw) / 2 if align == "centre" else (0 if align == "left" else w - tw)
        d.text((x - b[0], y - b[1]), t, font=f, fill=tuple(rgb) + (255,))
        y += lh + gap
    im.save(os.path.join(OUT, name))
    return name


def number_pic(n):
    """A ruler step number (user: Helvetica 20 px; white since 2026-12-19, no dark grey text), left-aligned, centred in the ruler."""
    return text_pic(f"gsq_n{n}.png", NUMW, RH, str(n), hexc("ffffff"), 20, False, "left")   # white (user 2026-12-19: no dark grey text)


def xpark_rect(base_x, w, y, h):
    """A pad for an x-parked marker: value 0 puts the picture off the screen (xPark in seq_page.inc)."""
    return f"{base_x - OFF} {y} {OFF + GW + w} {h}"


def img_entry(name, colour, rect):
    return entry(name, "Image", {"version": 2, "imageType": "Regular", "colour": "ff" + colour, "image": "Invalid"}, rect)


def bpic(name, w, h, t, bg, fg, size):
    """A SEQ page button picture: bold caption (user: as the mock-up G3) on a filled box."""
    return text_pic(name, w, h, t, fg, size, True, bg=bg)


def seq_tab(lists):
    c, top = [], []
    xy = skin_ui.xypad
    grey_txt, dark_txt = (0xe4, 0xe4, 0xe6), skin_ui.DARK_C
    # ---- header (mock-up G3): names 24 px grey, values 30 px white
    x = GX
    for lab, pname, nw, vw in (("BIT", "Bit", 58, 40), ("NOTE", "Note Text", 70, 70), ("DEG", "Deg Text", 58, 50)):
        c.append(label(f"h_{lab}", f"WithName[{lab}]/{prm(pname)}", "Name", f"{x} 2 {nw} 40", 24, "ffffffff"))
        c.append(skin_ui._label(f"v_{lab}", prm(pname), "Value", f"{x + nw} 2 {vw} 40", 30, WHITE, "left verticallyCentred", style="Bold"))
        x += nw + vw + 8
    for k, (pname, t) in enumerate((("Page Prev", "<"), ("Page Next", ">"))):
        on = bpic(f"gsq_pg{k}_on.png", 40, 40, t, skin_ui.ON_C, dark_txt, 24)
        off = bpic(f"gsq_pg{k}_off.png", 40, 40, t, skin_ui.OFF_C, grey_txt, 24)
        top.append(button(f"page{k}", prm(pname), on, off, 1, 1, f"{x + k * 92} 2 40 40"))
    c.append(skin_ui._label("v_page", prm("Page Text"), "Value", f"{x + 42} 2 48 40", 25, WHITE, "horizontallyCentred verticallyCentred", style="Bold"))
    ax = x + 138
    aw = (992 - ax - 5 * 4) // 6
    for k, (nm, t, pname) in enumerate(ACTIONS):
        on = bpic(f"gsq_a{nm}_on.png", aw, 40, t, skin_ui.ON_C, dark_txt, 17)
        off = bpic(f"gsq_a{nm}_off.png", aw, 40, t, skin_ui.OFF_C, grey_txt, 17)
        top.append(button(f"act_{nm}", prm(pname), on, off, 1, 1, f"{ax + k * (aw + 4)} 2 {aw} 40"))
    for k, t in enumerate(("SELECT", "ERASE")):   # the active tool green (user)
        on = bpic(f"gsq_tool{k}_on.png", 136, 40, t, hexc(GREEN), dark_txt, 18)
        off = bpic(f"gsq_tool{k}_off.png", 136, 40, t, skin_ui.OFF_C, grey_txt, 18)
        top.append(button(f"tool{k}", prm("Tool"), on, off, k, 2, f"{PANELX + k * 140} 2 136 40"))
    # ---- the roll: background, row lines and period lines (they park above the roll, under the ruler)
    c.append(img_entry("rollbg", ROLL_C, f"{GX} {GY} {GW} {GH}"))
    rpad = f"{GX} {GY - PARKT} {GW} {GH + PARKT}"
    for i in range(17):
        c.append(xy(f"rowline{i + 1}", FIXED0, prm(f"Row Line {i + 1}"), "gsq_rowline.png", rpad))
    for i in range(4):
        c.append(xy(f"perline{i + 1}", FIXED0, prm(f"Per Line {i + 1}"), "gsq_period.png", rpad))
    vpad = f"{GX} {GY} {GW + PARK} {GH}"
    for i in range(STEPLINES):
        c.append(xy(f"stepline{i + 1}", prm(f"Step Line {i + 1}"), FIXED0, "gsq_stepline.png", vpad))
    # ---- notes: bodies from pieces of 1 .. 512 px (each picture 1 px wider), one layer per PROB level (the level's
    # y parks the other layers under the ruler); the start bar in full colour (user)
    lpad_y, lpad_h = GY - PARKT, GH + PARKT
    for j in range(SHOWN):
        for lv in range(LEVELS):
            ly = prm(f"Lv Y {j + 1}.{lv}")
            for k in range(PIECES):
                c.append(xy(f"n{j + 1}l{lv}p{k}", prm(f"Piece {j + 1}.{k}"), ly, f"gsq_p{lv}_{k}.png",
                            xpark_rect(GX, (1 << k) + 1, lpad_y, lpad_h)))
        c.append(xy(f"n{j + 1}notch", prm(f"Notch X {j + 1}"), prm(f"Note Y {j + 1}"), "gsq_notch.png",
                    xpark_rect(GX, NOTCHW, GY, GH)))
    # the first selected note again on top, teal, at its PROB level (user)
    for lv in range(LEVELS):
        for k in range(PIECES):
            c.append(xy(f"first_l{lv}p{k}", prm(f"First Piece {k}"), prm(f"First Lv Y {lv}"), f"gsq_t{lv}_{k}.png",
                        xpark_rect(GX, (1 << k) + 1, lpad_y, lpad_h)))
    c.append(xy("first_notch", prm("First Notch X"), prm("First Y"), "gsq_tnotch.png", xpark_rect(GX, NOTCHW, GY, GH)))
    # selection marks (as scalaSeq): a teal bracket at each selected note's start; the box corners
    for j in range(SHOWN):
        c.append(xy(f"mark{j + 1}", prm(f"Mark X {j + 1}"), prm(f"Note Y {j + 1}"), "gsq_mark.png",
                    xpark_rect(GX, MARKW, GY - (MARKH - NOTEH) // 2, GH + MARKH - NOTEH)))
    for k in range(2):
        b = 4 * k
        c.append(xy(f"box{k + 1}h", prm(f"Box {b}"), prm(f"Box {b + 1}"), "gsq_boxh.png", xpark_rect(GX, ARML, GY, GH)))
        c.append(xy(f"box{k + 1}v", prm(f"Box {b + 2}"), prm(f"Box {b + 3}"), "gsq_boxv.png", xpark_rect(GX, ARMT, GY, GH)))
    # ---- row labels "octave.degree" (user: the dot in one column; root row white bold): octave prefixes right of x 2
    # up to the dot, degree numbers from the dot; they park above the roll under a mask
    opad = f"2 {GY - PARKT} {DOTX - 2} {GH + PARKT}"
    dpad = f"{DOTX} {GY - PARKT} {GX - 6 - DOTX} {GH + PARKT}"
    for o in range(OCT_N):
        for k in range(OCT_COPIES):
            c.append(xy(f"oct{o}_{k}", FIXED0, prm(f"Oct {o}.{k}"), f"gsq_oct{o}.png", opad))
        c.append(xy(f"octb{o}", FIXED0, prm(f"Oct Bold {o}"), f"gsq_octb{o}.png", opad))
    for d in range(1, 32):
        for k in range((16 + d - 1) // d):
            c.append(xy(f"deg{d}_{k}", FIXED0, prm(f"Deg {d}.{k}"), f"gsq_deg{d}.png", dpad))
    c.append(img_entry("labmask", "1e1d1e", f"0 {RY - 4} {GX - 2} {GY - RY + 2}"))
    # ---- ruler, step numbers, "SEL n" (teal) and "+N" (amber) as scalaSeq; the status box covers them (user)
    c.append(img_entry("ruler", RULER_C, f"{GX} {RY} {GW} {RH}"))
    for m in range(NUMS):
        c.append(xy(f"num{m + 1}", prm(f"Num X {m + 1}"), FIXED0, f"gsq_n{m + 1}.png", xpark_rect(GX, NUMW, RY, RH)))
    selx = GX + GW - 100 - 4 - 92
    c.append(xy("selbg", prm("Sel Text"), FIXED0, "gsq_selbg.png", f"{selx - OFF} {RY} {OFF + SELBG_W} {RH}"))
    c.append(label("v_sel", prm("Sel Text"), "Value", f"{selx} {RY} 92 {RH}", 22, "ff" + TEAL, "right verticallyCentred"))
    c.append(label("v_more", prm("More Text"), "Value", f"{GX + GW - 100} {RY} 96 {RH}", 22, "ff" + AMBER, "right verticallyCentred"))
    sx = GX + GW - STAT_W
    c.append(xy("statbg", prm("Status Box"), FIXED0, "gsq_statbg.png", f"{sx - OFF} {RY} {OFF + STAT_W} {RH}"))
    c.append(label("v_status", prm("Seq Status"), "Value", f"{sx} {RY} {STAT_W - 4} {RH}", 22, "ff" + AMBER, "right verticallyCentred"))
    # ---- end line, playhead, the mask over the parked lines
    c.append(xy("endline", prm("End X"), FIXED0, "gsq_end.png", vpad))
    c.append(xy("playhead", prm("Play X"), FIXED0, "gsq_play.png", vpad))
    c.append(img_entry("parkmask", "1e1d1e", f"{GX + GW + 1} {GY - 4} {PANELX - (GX + GW) - 6} {GH + 8}"))
    # ---- Q-Link panel: names (labels) here, the value cells on top (below)
    for b, col in enumerate(SEQ_BANKS):
        for k, (short, pname) in enumerate(col):
            y = RY + 32 + k * 110
            c.append(label(f"q{b}_{k}_n", f"WithName[{short}]/{prm(pname)}", "Name", f"{PANELX + b * QCOLW + 2} {y} {QCOLW - 4} 30",
                           skin_ui.SEQ_NAME_PX, skin_ui.SEQ_LEGEND_C))
    # ---- REC / DUB: a grey picture, the dim (armed) and full (recording) backgrounds as x-parked pads, a button on top
    bw = (4 * QCOLW - 12) // 4
    for i, (pname, t, colour) in enumerate((("Rec", "REC", REC_C), ("Dub", "DUB", DUB_C), ("Play", "PLAY", GREEN), ("Stop", "STOP", None))):
        bx = PANELX + i * (bw + 4)
        rect = f"{bx} {TRANS_Y} {bw} {TRANS_H}"
        if pname in ("Rec", "Dub"):
            c.append(xy(f"tr{i}_bg", FIXED0, FIXED0, text_pic(f"gsq_tr{i}_off.png", bw, TRANS_H, t, grey_txt, 18, True, bg=skin_ui.OFF_C), rect))
            dim = text_pic(f"gsq_tr{i}_dim.png", bw, TRANS_H, t, grey_txt, 18, True, bg=mix("3a3a3c", colour, 0.4))
            full = text_pic(f"gsq_tr{i}_full.png", bw, TRANS_H, t, dark_txt, 18, True, bg=hexc(colour))
            prect = f"{-bw - 10} {TRANS_Y} {bx + 2 * bw + 10} {TRANS_H}"   # value 0 parks the picture left of the screen
            c.append(xy(f"tr{i}_dim", prm(f"{pname} Dim"), FIXED0, dim, prect))
            c.append(xy(f"tr{i}_full", prm(f"{pname} Look"), FIXED0, full, prect))
            clear = fill_png(f"gsq_clear{i}.png", bw, TRANS_H, (0, 0, 0), 1)   # nearly transparent: the looks show
            top.append(button(f"tr{i}", prm(pname), clear, clear, 1, 1, rect))
        else:
            on = bpic(f"gsq_tr{i}_on.png", bw, TRANS_H, t, hexc(colour) if colour else skin_ui.OFF_C, dark_txt if colour else grey_txt, 18)
            off = bpic(f"gsq_tr{i}_off.png", bw, TRANS_H, t, skin_ui.OFF_C, grey_txt, 18)
            top.append(button(f"tr{i}", prm(pname), on, off, 1, 1, rect))
    on = bpic(f"gsq_snap_on.png", 4 * QCOLW, SNAP_H, "SNAP", skin_ui.ON_C, dark_txt, 24)
    off = bpic(f"gsq_snap_off.png", 4 * QCOLW, SNAP_H, "FREE", skin_ui.OFF_C, grey_txt, 24)
    top.append(button("snap", prm("Snap"), on, off, 1, 1, f"{PANELX} {SNAP_Y} {4 * QCOLW} {SNAP_H}"))
    # column 4, slots 1-3: empty (user 2026-12-15: COPY / PASTE / CLEAR BIT moved to the BITS page)
    # column 4, slot 4: TRIM (Beg Trim), yellow #FFCC00 while on (user)
    r = f"{PANELX + 3 * QCOLW + 2} {RY + 32 + 3 * 110} {QCOLW - 4} 76"
    on = text_pic("gsq_trim_on.png", QCOLW - 4, 76, "TRIM", dark_txt, 17, True, bg=hexc("ffcc00"))
    off = text_pic("gsq_trim_off.png", QCOLW - 4, 76, "TRIM", grey_txt, 17, True, bg=skin_ui.OFF_C)
    top.append(button("begtrim", prm("Beg Trim"), on, off, 1, 1, r))
    # columns 2-3, slot 4: PREVIEW (lit = On, yellow #FFCC00 like TRIM; user)
    pw = 2 * QCOLW - 4
    r = f"{PANELX + QCOLW + 2} {RY + 32 + 3 * 110} {pw} 76"
    on = text_pic("gsq_prev_on.png", pw, 76, "PREVIEW", dark_txt, 17, True, bg=hexc("ffcc00"))
    off = text_pic("gsq_prev_off.png", pw, 76, "PREVIEW", grey_txt, 17, True, bg=skin_ui.OFF_C)
    top.append(button("preview", prm("Preview"), on, off, 1, 1, r))
    # ---- touch: a guard over the page (so a touch cannot move a marker pad), then the touch surfaces
    c.append(xy("touchguard", FIXED0, FIXED0, "gsq_none.png", "0 0 1280 628"))
    def touch(nm, t, rect):
        return xy(nm, f"ResetOnGestureEnd/{prm(f'Touch {t} X')}", f"ResetOnGestureEnd/{prm(f'Touch {t} Y')}", "gsq_none.png", rect)
    c.append(touch("t_ruler", "Ruler", f"{GX} -1000 {GW} {RULER_PAD_H}"))
    c.append(touch("t_roll", "Roll", f"{GX} {GY} {GW} {GH}"))
    c.append(touch("t_labels", "Labels", f"0 {GY} {GX - 4} {GH}"))
    for b, col in enumerate(SEQ_BANKS):
        for k, (short, pname) in enumerate(col):
            c.append(lists.seq_cell(f"q{b}_{k}_v", P[pname], f"{PANELX + b * QCOLW} {RY + 32 + k * 110} {QCOLW} 76",
                                    drag=short not in NO_DRAG, quiet_knob=True))
    # buttons on top of everything (the touch guard and the tall ruler pad would take their touches)
    qb = [f"{PANELX + b * QCOLW} {RY - 2} {QCOLW} {32 + (len(SEQ_BANKS[b]) - 1) * 110 + 78}" for b in range(3)]   # user: cols 2-3 end above row 4
    t = tab("SEQ", 0, 0, c + top, qb)
    # Q-Links: one bank per column, top to bottom = Q-Link 13, 9, 5, 1 (column 1), 14, 10, 6, 2 ... (as scalaSeq)
    q = {f"Q-Link {n}": -1 for n in range(1, 17)}
    for b, col in enumerate(SEQ_BANKS):
        for k, (short, pname) in enumerate(col):
            q[f"Q-Link {13 + b - 4 * k}"] = P[pname]
    return t, q


def seq_pictures():
    for lv in range(LEVELS):
        a, t = mix(ROLL_C, AMBER, LEVEL_F[lv]), mix(ROLL_C, TEAL, LEVEL_F[lv])
        for k in range(PIECES):
            fill_png(f"gsq_p{lv}_{k}.png", (1 << k) + 1, NOTEH, a)
            fill_png(f"gsq_t{lv}_{k}.png", (1 << k) + 1, NOTEH, t)
    fill_png("gsq_notch.png", NOTCHW, NOTEH, hexc(AMBER))
    fill_png("gsq_tnotch.png", NOTCHW, NOTEH, hexc(TEAL))
    from PIL import Image
    im = Image.new("RGBA", (MARKW, MARKH), (0, 0, 0, 0))
    for yy in range(MARKH):
        for xx in range(MARKW):
            if xx < 3 or yy < 3 or yy >= MARKH - 3:
                im.putpixel((xx, yy), hexc(TEAL) + (255,))
    im.save(os.path.join(OUT, "gsq_mark.png"))
    fill_png("gsq_boxh.png", ARML, ARMT, hexc(TEAL))
    fill_png("gsq_boxv.png", ARMT, ARML, hexc(TEAL))
    fill_png("gsq_rowline.png", GW, 1, hexc("303030"))
    fill_png("gsq_period.png", GW, 2, hexc("8a8885"))
    fill_png("gsq_stepline.png", 1, GH, hexc("4a4a4a"))
    fill_png("gsq_end.png", 3, GH, hexc("8a8885"))
    fill_png("gsq_play.png", 2, GH, hexc(PLAY_C))
    fill_png("gsq_selbg.png", SELBG_W, RH, hexc(RULER_C))
    fill_png("gsq_statbg.png", STAT_W, RH, hexc(RULER_C))
    fill_png("gsq_none.png", 2, 2, (0, 0, 0), 0)
    for m in range(1, NUMS + 1):
        number_pic(m)
    for o in range(OCT_N):   # user: Helvetica 18 px, grey b4b2a9; the root row white bold
        text_pic(f"gsq_oct{o}.png", DOTX - 2, LABH, f"{o + OCT_MIN}.", hexc("b4b2a9"), 18, False, "right")
        text_pic(f"gsq_octb{o}.png", DOTX - 2, LABH, f"{o + OCT_MIN}.", hexc("ffffff"), 18, True, "right")
    for d in range(1, 32):
        text_pic(f"gsq_deg{d}.png", GX - 6 - DOTX, LABH, str(d), hexc("ffffff") if d == 1 else hexc("b4b2a9"), 18, d == 1, "left")


# ---------------------------------------------------------------------------------------------------------------
def bank_frame(xs, w, y):
    """The frame of one Q-Link bank: around its cells (x positions xs, width w, name at y - 6, cell to y + 100), with
    room above for the MPC's Q badge."""
    return f"{min(xs) - 10} {y - 36} {max(xs) + w + 10 - (min(xs) - 10)} {136 + 10}"


def name_cell(lists, cell, name_p):
    """0.3.0 (user 2026-12-06, as scalaMPE): a copy of the seq cell whose value text is the name parameter (the knob
    itself has 64 fixed steps); a double-tap or Enter does nothing (the list is the picker)."""
    import copy
    base = next(d for n, d in lists.defs if n == cell["componentData"]["type"])
    name = cell["componentData"]["type"] + "Read"
    if not any(n == name for n, _ in lists.defs):
        d = copy.deepcopy(base)
        d["actions"] = [a for a in d["actions"] if a["handler"] != "Show Overlay"]
        for e in d["componentsData"]:
            if e["componentData"]["type"] == "Label" and e["componentData"]["data"].get("type") == "Value":
                e["componentData"]["data"]["handleName"] = "Read"
        lists.defs.append((name, d))
    cell["componentData"]["type"] = name
    cell["componentData"]["name"] = name
    cell["handle remapping"]["map"].append({"key": "Read", "value": f"Parameter {name_p}"})
    return cell


def tune_tab(lists, none, bars):
    c, under = [], []
    lx, lw = 23, 300
    top, u = skin_ui.finger_list(f"{TAG}_sc", "SCALE", P["Scale Row 1"], P["Scale Sel 1"], P["Scale Touch X"],
                                 P["Scale Bar X0"], lx, 2, 44, lw, 7, none, bars, head_px=34, head_colour=WHITE)
    c += top; under += u
    top, u = skin_ui.finger_list(f"{TAG}_mp", "MAPPING", P["Mapping Row 1"], P["Mapping Sel 1"], P["Mapping Touch X"],
                                 P["Mapping Bar X0"], lx, 438, 480, lw, 2, none, bars, head_px=34, head_colour=WHITE)
    c += top; under += u
    # the value cells, one row per Q-Link bank (bank n = row n, top knob = leftmost): name over a 64 px value cell.
    # User 2026-12-02: row 1 tuning, row 2 the LinnStrument light pattern, row 3 the pad layout, row 4 SEND / DEFAULT.
    cols = [370, 600, 830, 1060]
    rows = [(40, ["Root", "Root Tune", "Scale", "Mapping"]), (190, ["Pattern", "Primes", "Harm", "Subharm"]),
            (340, ["Bottom-Left", "Row Offset", None, None])]
    pat = P["Pattern"]
    vis = {"Primes": [f"RangedEnabling/1/3/7/Parameter {pat}"],            # ji, kite, factors
           "Harm": [f"IndexedEnabling/6/7/Parameter {pat}"], "Subharm": [f"IndexedEnabling/6/7/Parameter {pat}"]}
    for y, names in rows:
        for x, nm in zip(cols, names):
            if nm:
                n_e = label(f"n_{P[nm]}", prm(nm), "Name", f"{x} {y - 6} 200 40", 34, WHITE)
                c_e = lists.seq_cell(f"c_{P[nm]}", P[nm], f"{x} {y + 36} 200 64", quiet_knob=True)
                if nm in ("Scale", "Mapping"):   # 0.3.0: the knob is the list entry; the cell shows the name in use
                    c_e = name_cell(lists, c_e, P[f"{nm} Name"])
                if nm in vis:
                    n_e = vis_(n_e, vis[nm]); c_e = vis_(c_e, vis[nm])
                c += [n_e, c_e]
    # row 4: SEND and DEFAULT, the legend (2 lines) and the status of the last send
    by = 470
    for k, (pname, lab) in enumerate((("Send", "SEND"), ("Default", "DEFAULT"))):
        on = lists._img(f"lt_{lab}_on", 200, 64, lab, skin_ui.ON_C, skin_ui.DARK_C, 30)
        off = lists._img(f"lt_{lab}_off", 200, 64, lab, skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 30)
        c.append(button(f"lt_{lab}", prm(pname), on, off, 1, 1, f"{cols[k]} {by} 200 64"))
    c.append(label("legend1", prm("Legend 1"), "Value", f"{cols[2]} {by - 6} 430 36", 26, WHITE))
    c.append(label("legend2", prm("Legend 2"), "Value", f"{cols[2]} {by + 30} 430 36", 26, WHITE))
    c.append(label("lightstatus", prm("Lights"), "Value", f"{cols[0]} {by + 80} 890 36", 26, "ffffffff"))
    guard = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
             "displayString '' name '' value 0")
    children = under + [skin_ui.xypad("guard", guard, guard, none, "0 0 1280 628")] + c
    q = [bank_frame([x for x, nm in zip(cols, names) if nm], 200, y) for y, names in rows]
    return tab("TUNE", 1, 0, children, q), [names for _, names in rows]


def setup_tab(lists):
    """SETUP (user 2026-12-02): row 1 Voices, First Track, Velocity, Smooth; row 2 Bend Up, Bend Down, Curve, Input; row 3
    SEND CONFIG, FADERS (lit while the LinnStrument shows faders), IGNORE JUMPS (MPC Jump, 2026-12-06), PREVIEW and the config
    status; the voice-track status lines."""
    c = []
    cols = [40, 340, 640, 940]
    rows = [(40, ["Voices", "First Track", "Velocity", "Smooth"]), (210, ["Bend Up", "Bend Down", "Curve", "Input"])]
    for y, names in rows:
        for x, nm in zip(cols, names):
            if nm:
                c.append(label(f"n_{P[nm]}", prm(nm), "Name", f"{x} {y - 6} 260 40", 34, WHITE))
                c.append(lists.seq_cell(f"c_{P[nm]}", P[nm], f"{x} {y + 36} 260 64", quiet_knob=True))
    by = 380
    bx = [40 + 243 * i for i in range(5)]   # five buttons
    on = lists._img("sc_on", 228, 64, "SEND CONFIG", skin_ui.ON_C, skin_ui.DARK_C, 30)
    off = lists._img("sc_off", 228, 64, "SEND CONFIG", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 30)
    c.append(button("sendconfig", prm("Send Config"), on, off, 1, 1, f"{bx[0]} {by} 228 64"))
    on = lists._img("fd_on", 228, 64, "FADERS", skin_ui.ON_C, skin_ui.DARK_C, 30)
    off = lists._img("fd_off", 228, 64, "FADERS", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 30)
    c.append(button("faders", prm("Faders"), on, off, 1, 1, f"{bx[1]} {by} 228 64"))
    # user 2026-12-06: MPC Jump as a toggle after FADERS (lit = Ignore); the config status on its own line under row 3
    on = lists._img("ij_on", 228, 64, "IGNORE JUMPS", skin_ui.ON_C, skin_ui.DARK_C, 30)
    off = lists._img("ij_off", 228, 64, "IGNORE JUMPS", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 30)
    c.append(button("mpcjump", prm("MPC Jump"), on, off, 1, 1, f"{bx[2]} {by} 228 64"))
    # the release velocity also as CC 119 (lit = On)
    on = lists._img("rc_on", 228, 64, "REL CC 119", skin_ui.ON_C, skin_ui.DARK_C, 30)
    off = lists._img("rc_off", 228, 64, "REL CC 119", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 30)
    c.append(button("relcc", prm("Rel CC 119"), on, off, 1, 1, f"{bx[3]} {by} 228 64"))
    # all voices on one track, an MPE instrument (lit = On)
    on = lists._img("ot_on", 228, 64, "MPEtoOneTrk", skin_ui.ON_C, skin_ui.DARK_C, 30)
    off = lists._img("ot_off", 228, 64, "MPEtoOneTrk", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 30)
    c.append(button("onetrk", prm("MPEtoOneTrk"), on, off, 1, 1, f"{bx[4]} {by} 228 64"))
    c.append(label("configstatus", prm("Config"), "Value", f"{cols[0]} {by + 66} 1200 44", 30, WHITE))   # user: its own line
    c.append(label("status", prm("Status"), "Value", f"{cols[0]} 490 1200 44", 32, WHITE))
    c.append(label("status2", prm("Status 2"), "Value", f"{cols[0]} 536 1200 44", 32, WHITE))
    q = [bank_frame([x for x, nm in zip(cols, names) if nm], 260, y) for y, names in rows]
    return tab("SETUP", 5, 0, c, q), [names for _, names in rows]   # key 6: MATRIX is key 5 (user 2026-12-17)


def ccout_tab(lists):
    """CC OUT (user, 2026-12-01): the CC each fader sends, F1-F4 CC on row 1, F5-F8 CC on row 2, as the TUNE cells."""
    c = []
    cols = [40, 340, 640, 940]
    rows = [(40, [1, 2, 3, 4]), (210, [5, 6, 7, 8])]
    for y, fs in rows:
        for x, f in zip(cols, fs):
            nm = f"F{f} CC"
            c.append(label(f"n_{P[nm]}", prm(nm), "Name", f"{x} {y - 6} 260 40", 34, WHITE))
            c.append(lists.seq_cell(f"c_{P[nm]}", P[nm], f"{x} {y + 36} 260 64", quiet_knob=True))
    q = [bank_frame(cols, 260, y) for y, _ in rows]
    return tab("CC OUT", 3, 2, c, q), [[f"F{f} CC" for f in fs] for _, fs in rows]


def slot_row(lists, label_text, slots, y):
    c = []
    c.append(label(f"lbl_{label_text}", f"WithName[{label_text}]/{prm(slots[0] + ' Min')}", "Name", f"{LABEL_X} {y + 6} {LABEL_W} 44", 34, WHITE))
    for x0, s in zip(SLOT_X0, slots):
        on = f"IndexedEnabling/1/2/{prm(f'{s} On')}"
        off = f"IndexedEnabling/0/2/{prm(f'{s} On')}"
        r = f"{x0} {y + 8} {ASSIGN_W} {ASSIGN_H}"
        c.append(button(f"as_{s}", prm(f"{s} Assign"), f"{TAG}_asgn_off.png", f"{TAG}_asgn_off.png", 1, 1, r, [off]))
        c.append(button(f"asa_{s}", prm(f"{s} Assign"), f"{TAG}_asgn_on.png", f"{TAG}_asgn_on.png", 1, 1, r, [on]))
        c.append(label(f"nm_{s}", prm(f"{s} Name"), "Value", f"{x0} {y + 56} {ASSIGN_W} 50", 28, WHITE))
        fx = x0 + ASSIGN_W + SLOT_GAP
        for k, part in enumerate(("Min", "Max")):
            c.append(entry(f"f_{s}_{part}", "faderNarrow", {"version": 1, "handleName": "Data"},
                           f"{fx + k * (FADER_W + SLOT_GAP)} {y} {FADER_W} 107", prm(f"{s} {part}"), focus="Yes"))
    return c


def slot_tab(lists, name, key, sub, rows, ys):
    c = []
    for (lt, slots), y in zip(rows, ys):
        c += slot_row(lists, lt, slots, y)
    x1 = SLOT_X0[1] + ASSIGN_W + SLOT_GAP + 2 * FADER_W + SLOT_GAP
    q = [f"{LABEL_X - 6} {y - 32} {x1 + 10 - (LABEL_X - 6)} {107 + 40}" for y in ys]
    return tab(name, key, sub, c, q), [[f"{sl[0]} Min", f"{sl[0]} Max", f"{sl[1]} Min", f"{sl[1]} Max"] for _, sl in rows]


def assign_panel(lists, name, none, bars):
    op = f"IndexedEnabling/1/2/{prm('Assign Open')}"
    bg = lists._img("aspanel_bg", 1280, 628, "", skin_ui.PANEL_C, (0, 0, 0))
    x_img = lists._img("close", 44, 44, "X", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 24)
    base = [button(f"asp_bg_{name}", prm("Assign Open"), bg, bg, 1, 2, "0 0 1280 628"),
            label(f"asp_title_{name}", prm("Assign Title"), "Value", "38 8 600 44", skin_ui.TITLE_PX, WHITE),
            matrix_skin.base_label(f"asp_base_{name}", "440 8 300 44", MX_BASE, prm("Assign Title"))]   # user 2026-12-18
    out = lists._container(f"{TAG}_aspanel_{name}", base, "0 0 1280 628", [op], hide_qlink=True)
    # user 2026-12-16 (mockups/search_all/2): PARAM at x 641-957 (heading y 52, rows from 96 as before)
    top, under = skin_ui.finger_list(f"{TAG}_pr_{name}", "PARAM", P["Param Row 1"], P["Param Sel 1"], P["Param Touch X"],
                                     P["Param Bar X0"], PR_X, 52, 96, PR_W, 9, none, bars, [op], head_px=34, head_colour=WHITE)
    guard = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
             "displayString '' name '' value 0")
    out += under + [skin_ui.xypad(f"asp_guard_{name}", guard, guard, none, "0 0 1280 628", [op])] + top
    # right column (user 2026-12-01): LEARN, the status under it, UNLINK, POPULATE
    for pname, lab, k in (("Learn", "LEARN", 3), ("Unlink", "UNLINK", 11), ("Populate", "POPULATE", 15)):
        out += [vis(e, [op]) for e in lists.text_button(f"t{P[pname]}_{name}", P[pname], lab, k)]
    # user 2026-12-16: DONE (search) at 156-204 under LEARN, the status one line under it (the MPC draws one line)
    out.append(label(f"asp_text_{name}", prm("Assign"), "Value", f"{skin_ui.SLOT_X[3] + 15} 212 248 40", 32, WHITE,
                     "left verticallyCentred", [op]))
    out += target_layer(name, op)
    out.append(button(f"asp_x_{name}", prm("Assign Open"), x_img, x_img, 0, 2, "1226 0 44 44", [op]))
    return out


# ---- the PARAM list search, TARGET and LAYER of the assign panel (user 2026-12-16, mockups/search_all/2) ----
PR_X, PR_W = 641, 316
SEARCH_PICS = {}
KNOB_DEF = None   # the kit's knobUni definition (no generated page uses a knob; main() takes it from a one-knob page)


def knob(name, param, title, rect, hs):
    e = skin_ui._entry(name, "knobUni", {"version": 1, "handleName": "Data"}, rect, hs)
    e["handle remapping"]["map"] = [{"key": "Data", "value": f"WithName[{title}]/{prm(param)}"}]
    e["bounds"]["acceptsHWFocus"] = "Yes"
    return e


def target_layer(name, op):
    """TARGET and LAYER in the left column (hidden while the keyboard covers them), the search field right of the
    PARAM heading, DONE in the right column under LEARN, "no match" in PARAM's second row."""
    closed = f"IndexedEnabling/0/2/{prm('Search Open')}"
    x = skin_ui.SLOT_X[0]
    out = [knob(f"asp_tgt_{name}", "Target", "TARGET", f"{x} 60 {skin_ui.SLOT_W} {skin_ui.SLOT_H}",
                [op, f"IndexedEnabling/1/2/{prm('Target On')}", closed]),
           knob(f"asp_lay_{name}", "Layer", "LAYER", f"{x} 190 {skin_ui.SLOT_W} {skin_ui.SLOT_H}",
                [op, f"IndexedEnabling/1/2/{prm('Layer On')}", closed])]
    srch, pics = search_skin.search_entries(f"sr{name}", P, (760, 52, PR_X + PR_W - 760, 40), (skin_ui.SLOT_X[3] + 15, 160, 248, 40),
                                            f"{TAG}_none.png", img=TAG)
    SEARCH_PICS.update(pics)
    srch.append(search_skin.no_match(f"sr{name}", P, f"{PR_X + 10} {96 + 56} {PR_W - 14} 52"))
    for e in srch:
        vis(e, [op])
    return out + srch


def knob_definition(params, tmp):
    """The kit's knobUni definition and picture from a one-knob page (gen_ui writes a definition only for the widgets
    a page uses)."""
    ui = {"kit": "mono", "qlinkGroups": "rows", "style": {"muted": "ffffffff"},
          "pages": [{"name": "K", "controls": [{"param": "Target", "widget": "knob"}] + ["empty"] * 15}]}
    d = os.path.join(tmp, "knob")
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "ui.json"), "w") as f:
        json.dump(ui, f)
    subprocess.run([sys.executable, os.path.join(SDK, "tools", "gen_ui.py"), "--params", params, "--ui", os.path.join(d, "ui.json"),
                    "--out", d, "--kit-cache", os.path.join(PROJECT, "build"), "--quiet"], check=True)
    t = open(os.path.join(d, "TUI.json")).read()
    s = t.rfind("{", 0, t.index('"key": "knobUni"'))
    depth, j = 0, s
    while True:
        if t[j] == "{":
            depth += 1
        elif t[j] == "}":
            depth -= 1
            if depth == 0:
                break
        elif t[j] == '"':
            j += 1
            while t[j] != '"':
                j += 2 if t[j] == "\\" else 1
        j += 1
    shutil.copy(os.path.join(d, "knob_uni.png"), OUT)
    return json.dumps(json.loads(t[s:j + 1]))


def vis_(e, hs):
    return vis(e, hs)


def vis(e, hs):
    b = e["bounds"]
    b["version"] = 2
    b["additionalInvalidatingHandles"] = list(b.get("additionalInvalidatingHandles", [])) + list(hs)
    return e


def one_step_per_detent(tui):
    """Seq, Steps, Zoom and Page: one value per Q-Link detent and data wheel step (user). Without discrete steps a
    detent moves about 1/128 of the range (measured on the MPC: Steps 1-1024 moved by 8). replacementStrings make the
    parameter discrete (ui-reference 3.3); the strings are the plugin's own value texts."""
    rs = '"replacementStrings": ['
    assert rs in tui, "no replacementStrings in the generated TUI.json"
    add = ""
    for name, hi in (("Bit", 32), ("Steps", 1024), ("Steps/Page", 1024), ("Page", 1024),
                     ("Scale", 64), ("Mapping", 64)):   # 0.3.0: Scale / Mapping = list entries 1-64 (user 2026-12-06)
        add += "\n" + json.dumps({"key": prm(name), "value": [str(i) for i in range(1, hi + 1)]}) + ","
    return tui.replace(rs, rs + add, 1)


def fine_by_default(tui):
    """Knobs, faders and the data wheel move by the fine step without Shift (as the other blackdingus plugins)."""
    import re
    tui = tui.replace('"disableCoarseDataWheel": false', '"disableCoarseDataWheel": true')
    return re.sub(r'("key": "Data",\s*"value": ")(Parameter \d+")', r'\1DisableCoarseIncrement/\2', tui)


# ---- the helpers common/matrix_skin.py uses (as driftMod's make_skin.py) ----
PICS, DEFS, NONE_BARS = {}, {}, [None, None]


def pic(name, w, h, text_, bg, fg, size=24):
    PICS[name] = (w, h, text_, bg, fg, size)
    return name


def image(nm, colour, rect, vis=None, img=""):
    return skin_ui._entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": (img or "Invalid")}, rect, vis)


def name_label(nm, text_, any_param, rect, px=34, colour=WHITE, vis=None):
    return skin_ui._label(nm, f"WithName[{text_}]/{prm(any_param)}", "Name", rect, px, colour, "left verticallyCentred", vis)


def value_label(nm, param, rect, px=34, colour=WHITE, just="left verticallyCentred", vis=None, handle=None):
    return skin_ui._label(nm, handle or prm(param), "Value", rect, px, colour, just, vis)


def seen():
    return []


def panel(tag, head, lists):
    """The MATRIX page's TARGET panel: the assign panel (title "MOD n TARGET")."""
    return assign_panel(lists, tag, NONE_BARS[0], NONE_BARS[1])


def main():
    matrix_skin.H = sys.modules[__name__]
    params = os.path.join(PROJECT, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("build/params.json is missing: build the plugin first")
    pj = json.load(open(params))
    for e in (pj if isinstance(pj, list) else pj["params"]):
        P[e["name"]] = e["index"]
    tmp = tempfile.mkdtemp()
    try:
        subprocess.run([sys.executable, os.path.join(SDK, "tools", "gen_ui.py"), "--params", params,
                        "--ui", os.path.join(PROJECT, "ui.json"), "--out", tmp,
                        "--kit-cache", os.path.join(PROJECT, "build"), "--quiet"], check=True)
        if os.path.isdir(OUT):
            shutil.rmtree(OUT)
        os.makedirs(OUT)
        tui = open(os.path.join(tmp, "TUI.json")).read()
        head, _tabs, tail = skin_ui.split_tabs(tui)
        head = narrow_fader(head)
        lists = skin_ui.Lists(OUT, TAG, 0, 1)
        none, bars = skin_ui.bar_pictures(OUT, TAG)
        expr_rows = [("X", ["X1", "X2"]), ("Y", ["Y1", "Y2"]), ("Z", ["Z1", "Z2"]), ("R", ["R1", "R2"])]
        fa = [(f"F{f}", [f"F{f}.1", f"F{f}.2"]) for f in (1, 2, 3, 4)]
        fb = [(f"F{f}", [f"F{f}.1", f"F{f}.2"]) for f in (5, 6, 7, 8)]
        NONE_BARS[:] = [none, bars]
        mtab = tab("MATRIX", 4, 0, [], [])
        matrix_page(head, mtab, lists)
        built = [tune_tab(lists, none, bars),
                 slot_tab(lists, "EXPR", 2, 0, expr_rows, EXPR_Y),
                 slot_tab(lists, "FADERS", 3, 0, fa, FADERS_Y),
                 slot_tab(lists, "FADERS", 3, 1, fb, FADERS_Y),
                 ccout_tab(lists),
                 (mtab, None),
                 setup_tab(lists)]
        seq_t, seq_q = seq_tab(lists)   # user 2026-12-06: SEQ is the first tab
        tabs = [seq_t] + [t for t, _ in built]
        tabs.append(bits_skin.bits_tab(TAG, P, BIT_NAMES, 0, 1))   # user 2026-12-15: SEQ key, second page (last in the list: tabs[2:5] below)
        for t in tabs[2:5]:   # EXPR, FADERS 1-4, FADERS 5-8
            skin_ui.add_to_tab(t, assign_panel(lists, f"{t['fnKeyIndex']}{t['fnKeySubIndex']}", none, bars))

        # Q-Links (user 2026-12-02): the MPC One G2 has 4 knobs in one column (top = knob 1); bank n = the n-th row on
        # the page, top knob = leftmost control. With Bank Direction RowTopDown, bank 1 = Q-Links 13-16, bank 2 = 9-12,
        # bank 3 = 5-8, bank 4 = 1-4 (ui-reference 8.3). The banks come from the same row lists that place the controls.
        def qmap(banks):
            m = {f"Q-Link {n}": -1 for n in range(1, 17)}
            assert len(banks) <= 4
            for b, names in enumerate(banks):
                assert len(names) <= 4
                for k, nm in enumerate(names):
                    if nm:
                        m[f"Q-Link {13 - 4 * b + k}"] = P[nm]
            return m

        def mx_qmap():   # MATRIX: row r -> SOURCE, AMT, TARGET, VIA AMT (as the MPC), top row = Q-Links 13-16
            m = {f"Q-Link {n}": -1 for n in range(1, 17)}
            for r in range(4):
                for c, f in enumerate(("Source", "Amt", "Target", "Via Amt")):
                    m[f"Q-Link {13 - 4 * r + c}"] = matrix_skin.mx_qlink(r, f)
            return m
        entries = [{"Tab": 1, "SubTab": 1, "Bank Direction": "Column", "Q-Links": seq_q},
                   {"Tab": 1, "SubTab": 2, "Bank Direction": "Column", "Q-Links": bits_skin.bits_qlinks(P, BIT_NAMES)}]
        for t, banks in built:
            entries.append({"Tab": t["fnKeyIndex"] + 1, "SubTab": t["fnKeySubIndex"] + 1, "Bank Direction": "RowTopDown",
                            "Q-Links": mx_qmap() if t is mtab else qmap(banks)})
        ql = {"version": 4, "info": {"version": 1, "type": "CompleteDescription"},
              "Screen Mode Q-Links": {"version": 4, "map": entries},
              "Program Mode Q-Links": qmap(built[0][1])}
        rkey = '"replacementStrings": ['
        assert head.count(rkey) == 1
        # MATRIX (user 2026-12-17): one value per wheel detent, as the MPC's matrix
        srcs = ["None", "Bend X", "Slide Y", "Press Z", "Velocity", "Release R", "Note"] + [f"Fader {i}" for i in range(1, 9)]
        shps = ["Linear", "Square", "Cubic", "Inv Square", "Inv Cubic", "Square Root", "Cube Root", "Sine", "Double Sine",
                "Quantize 0025", "Quantize 0050", "Quantize 0075", "Quantize 2550", "Quantize 5075"]
        rs = [{"key": prm("Mx Page"), "value": [str(i) for i in range(1, 9)]}]
        for r in range(1, 5):
            rs += [{"key": mxp(f"Mx{r} Source"), "value": srcs}, {"key": mxp(f"Mx{r} Via"), "value": srcs},
                   {"key": mxp(f"Mx{r} Shaper"), "value": shps}, {"key": mxp(f"Mx{r} Amt"), "value": [str(i) for i in range(-100, 101)]}]
            rs += [{"key": mxp(f"Mx{r} {f}"), "value": [str(i) for i in range(0, 101)]} for f in ("Min", "Max", "Via Amt", "Shp Amt")]
        head = head.replace(rkey, rkey + "\n" + ",\n".join(json.dumps(r) for r in rs) + ",", 1)
        for n, d in DEFS.items():
            lists.defs.append((n, d))
        if '"key": "knobUni"' not in head:   # user 2026-12-16: TARGET / LAYER knobs
            key = '"localComponentDefinitions": ['
            assert head.count(key) == 1
            head = head.replace(key, key + "\n" + knob_definition(params, tmp) + ",", 1)
        tui = skin_ui.add_definitions(head, lists) + json.dumps(tabs, indent=4) + tail
        tui = fine_by_default(one_step_per_detent(tui))
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(tui)
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        for n in os.listdir(tmp):
            if n.lower().endswith(".png"):
                shutil.copy(os.path.join(tmp, n), OUT)
        rows = make_ui_kit.render_fader(FADER_W - 30, 36, 127, make_ui_kit.make_theme(KIT_THEME), False, False)
        make_ui_kit.write_png(os.path.join(OUT, f"{TAG}_fader.png"), FADER_W - 30, rows)
        skin_ui.text_png(os.path.join(OUT, f"{TAG}_asgn_off.png"), ASSIGN_W, ASSIGN_H, "ASSIGN", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 26)
        skin_ui.text_png(os.path.join(OUT, f"{TAG}_asgn_on.png"), ASSIGN_W, ASSIGN_H, "ASSIGN", skin_ui.ON_C, skin_ui.DARK_C, 26)
        lists.write_images()
        search_skin.write_pictures(OUT, SEARCH_PICS, skin_ui.text_png)   # user 2026-12-16
        seq_pictures()
        for n, a in PICS.items():
            skin_ui.text_png(os.path.join(OUT, n), *a)
        mx_pictures()
        bits_skin.bits_pictures(OUT, TAG)
        print(f"skin written to {OUT}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
    skin_ui.touch_pass(OUT)   # 48 px touch areas (user 2026-12-19, review DM-9 / GT-19)
