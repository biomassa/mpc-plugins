#!/usr/bin/env python3
"""Make the hand-written skin of percSeq in skins/.

The HIT, CHANCE, ROW, SETUP and POOL pages come from ui.json through the SDK generator
(tools/gen_ui.py). This script puts the SEQ page (the 16-row roll) in front of them. It is the
scalaSeq SEQ page with fixed rows: same colours, lines and marks. Parameter indices are looked up by
name in build/params.json.

Run from the SDK root after a build (it needs build/params.json), then build again:

    python3 tools/build.py plugins/percSeq
    python3 plugins/percSeq/skin/make_skin.py
    python3 tools/build.py plugins/percSeq
"""
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "common"))
import skin_ui   # noqa: E402
import bits_skin   # noqa: E402  (user 2026-12-15: the BITS page of the seqs)
import search_skin   # noqa: E402  (user 2026-12-16: the PARAM list search)
BIT_NAMES = {"bit": "Bit", "copy": "Copy", "paste": "Paste", "clear": "Clear Bit"}

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
SDK = os.path.dirname(os.path.dirname(PROJECT))
OUT = os.path.join(PROJECT, "skins")

# ---- geometry (must match src/PercSeq.cpp) -------------------------------------------------------
GX, GY, GW, GH = 70, 88, 880, 540      # the roll (1.3: + the old velocity lane; was 476)
ROWS = 16
ROWH = GH / ROWS                        # 33.75
RY, RH = 44, 40                         # ruler
VY, VH = 60, 250                        # 1.3: the lane of the LANE page (velocity or CC bars); 2026-11-24: 260 (was 280), room for the Q badge
PARK, OFF = 40, 1100                    # right strip for parked lines; x-park offset
NOTEH, NOTCHW, GAPW, BADGEW, NUMW, VELW = 24, 4, 2, 16, 40, 5
RULER_PAD_H = 2628
PANELX = GX + GW + PARK + 8             # 998: the Q-Link panel
QCOLW = 68
FREEX, FREEY, FREEW, FREEH = PANELX, 548, 4 * QCOLW, 50   # selection phase: under the tool buttons (was y 488)
TOOLY, TOOLW, TOOLH, TOOL_C = 488, 88, 50, "6cc04a"        # selection phase: DRAW / SELECT / ERASE; the active tool green
MARKW, MARKH, ARML, ARMT = 19, 34, 22, 4                   # selection phase: the bracket and the box corner arms
SHOWN, PIECES, GAPS, STEPLINES, SNAPLINES, GRPLINES, NUMS = 32, 10, 7, 65, 89, 65, 64
BG = "ff1e1d1e"
ZOOMN = 4                                 # Steps/Page 8, 16, 32, 64
TOGX, TOGW = 4, 20                        # row on/off squares
SHADE_C = "a01e1d1e"                      # over an off row (63 % background)
NOTE_C, SEL_C, DARK_C = "d9a64d", "5dcaa5", "1e1d1e"
# 2026-11-25 (user): the selected hit is a dim body (teal at 30 % over the roll) with its ratchet hits on top
# (teal at 30 / 55 / 80 / 100 % over the dim body), as in the Max roll; opaque, so the amber body under it does not show
HIT_LEVELS, HIT_OPACITY, ROLL_BG, BODY_OPACITY = 4, (0.30, 0.55, 0.80, 1.0), "1a1a1a", 0.30


def mix(c0, c1, f):
    a, b = hexc(c0), hexc(c1)
    return tuple(round(a[i] + (b[i] - a[i]) * f) for i in range(3)) + (0xff,)
ROWNUM_C, LABNOTEW = "ffb8b8bc", 30       # 2026-11-22: row numbers (dim grey); width of the note on the SEQ row labels
LNPLAYH = 4                               # 2026-11-22: LANE playhead line height

P = {}   # parameter name -> index (from build/params.json)


def prm(name):
    return f"Parameter {P[name]}"


def named(label, name):
    """A Name label shows this text (the MPC does not draw Text labels on the G2)."""
    return f"WithName[{label}]/{prm(name)}"


def png_pixels(path, w, h, pix):
    raw = b"".join(b"\x00" + b"".join(bytes(pix(x, y)) for x in range(w)) for y in range(h))
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


DIGITS = {  # 3 x 5 pixel font
    "0": ["111", "101", "101", "101", "111"], "1": ["010", "110", "010", "010", "111"],
    "2": ["111", "001", "111", "100", "111"], "3": ["111", "001", "111", "001", "111"],
    "4": ["101", "101", "111", "001", "001"], "5": ["111", "100", "111", "001", "111"],
    "6": ["111", "100", "111", "101", "111"], "7": ["111", "001", "010", "010", "010"],
    "8": ["111", "101", "111", "101", "111"], "9": ["111", "101", "111", "001", "111"]}


def hexc(s):
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4)) + (0xff,)


def bounds(rect, focus="No", show="Show"):
    return {"version": 1, "acceptsHWFocus": focus, "showWhenDataModelInvalid": show,
            "whenVisible": "Always", "boundsType": "Absolute", "bounds": rect}


def entry(name, wtype, data, rect, remap=None):
    return {"version": 2, "componentData": {"version": 1, "name": name, "type": wtype, "data": data},
            "handle remapping": {"version": 1, "map": remap or []}, "bounds": bounds(rect)}


def text_style(h, colour, just="left verticallyCentred", style="Regular"):
    return {"version": 1, "font": {"version": 1, "name": "Titillium Web", "style": style, "height": float(h)},
            "colour": colour, "justification": just, "case": "Original"}


def name_label(nm, handle, rect, h, colour, just="left verticallyCentred", style="Regular"):
    return entry(nm, "Label", {"version": 1, "textStyle": text_style(h, colour, just, style), "type": "Name",
                               "handleName": handle}, rect)


def value_label(nm, handle, rect, h, colour="ffffffff", just="left verticallyCentred"):
    return entry(nm, "Label", {"version": 1, "textStyle": text_style(h, colour, just, "SemiBold"), "type": "Value",
                               "handleName": handle}, rect)


def xypad(nm, xh, yh, img, rect):
    return entry(nm, "XYPad", {"version": 1, "xPositionHandle": xh, "yPositionHandle": yh, "image": img}, rect)


def xpark_rect(base_x, w, y, h):
    """A pad for an x-parked marker: value 0 puts the picture off the screen (see xPark in the code)."""
    return f"{base_x - OFF} {y} {OFF + GW + w} {h}"


def image(nm, colour, rect):
    return entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": "Invalid"}, rect)


def row_top(r):
    """Top of row r (row 0 = row 1 at the bottom) in tab pixels."""
    return GY + GH - (r + 1) * ROWH


SHORT = {"Length": "Len", "Entry Len": "Entry", "Sel Row": "Sel", "Bit": "Bit"}
# 2026-11-24 (user): HIT, SHAPE, ENTRY, ROW; columns 1-2 as on the HIT page. The titles are not drawn
# (the MPC's Q badge covered the title of the active bank).
BANKS = [("HIT", ["Hit", "Row", "Move", "Length"]),
         ("SHAPE", ["VEL", "RATCH", "FADE", "DUTY"]),
         ("ENTRY", ["Nudge", "Entry Len", "Snap", "Page"]),
         ("ROW", ["Sel Row", "Rate", "Steps", "Bit"])]
HCP_W = 100     # 2026-11-26 (user): the COPY and PASTE buttons of the header (before the selection phase)
ACT_X, ACT_W, ACT_GAP = 678, 72, 4   # selection phase: ALL COPY PASTE DEL UNDO DUP
ACTIONS = (("all", "ALL", "All"), ("hcopy", "COPY", "Copy Hit"), ("hpaste", "PASTE", "Paste Hit"),
           ("del", "DEL", "Del"), ("undo", "UNDO", "Undo"), ("dup", "DUP", "Dup"))
TOOLS = ("DRAW", "SELECT", "ERASE")
FOLLOW_W = 74   # the FOLLOW button (its width before 2026-11-24, when it moved left)
# panel cells without drag: values that percSeq limits (they have < > step controls on the other pages)
NO_DRAG = {"Hit", "Row", "Move", "Length", "Sel Row"}


def seq_tab(lists):
    c = []
    ly = prm("Line Y")
    # header: names 24 px, values 30 px
    x = GX
    # 2026-11-24: LAST PAD and PAD 1 moved to SETUP; the page buttons and FOLLOW move left
    for label, pname, nw, vw in (("BIT", "Bit", 58, 46), ("HIT", "Hit", 54, 80), ("ROW", "Sel Row", 62, 46)):
        c.append(name_label(f"h_{label}", named(label, pname), f"{x} 2 {nw} 40", 24, "ffb8b8bc"))
        c.append(value_label(f"v_{label}", prm(pname), f"{x + nw} 2 {vw} 40", 30))
        x += nw + vw + 10
    # 1.1: page buttons < >, the page ("2/4") between them, and FOLLOW (lit amber when on)
    c.append(button("pageprev", prm("Page Prev"), "psq_prev.png", "psq_prev.png", 1, 1, f"{x} 2 40 40"))
    c.append(value_label("v_page", prm("View Text"), f"{x + 42} 2 62 40", 28, "ffffffff", "horizontallyCentred verticallyCentred"))
    c.append(button("pagenext", prm("Page Next"), "psq_next.png", "psq_next.png", 1, 1, f"{x + 106} 2 40 40"))
    c.append(button("follow", prm("Follow"), "psq_followon.png", "psq_followoff.png", 1, 1, f"{x + 152} 2 {FOLLOW_W} 40"))
    # selection phase (user): ALL COPY PASTE DEL UNDO DUP where COPY and PASTE were (COPY, PASTE: the selection, or the
    # lead hit; PASTE lit while armed; ALL lit while every hit is selected)
    assert x + 152 + FOLLOW_W + 6 == ACT_X
    for k, (nm, t, pname) in enumerate(ACTIONS):
        bx = ACT_X + k * (ACT_W + ACT_GAP)
        c.append(button("hitcopy" if nm == "hcopy" else "hitpaste" if nm == "hpaste" else f"act_{nm}", prm(pname),
                        f"psq_a{nm}on.png", f"psq_a{nm}off.png", 1, 1, f"{bx} 2 {ACT_W} 40"))
    ex = ACT_X + 6 * ACT_W + 5 * ACT_GAP + 6   # 1136: "ENTRY" (was STEP ENTRY at the panel) and its value
    c.append(name_label("h_entry", named("ENTRY", "Step Entry"), f"{ex} 2 86 40", 24, "ffb8b8bc"))
    c.append(value_label("v_entry", prm("Step Entry"), f"{ex + 86} 2 {1276 - ex - 86} 40", 30, "ff5dcaa5"))
    # Q-Link panel: the 4 banks as columns (the MPC frames the active bank). The names are labels here;
    # the values are touch cells on top of the page (panel_cells)
    for b, (title, names) in enumerate(BANKS):
        x = PANELX + b * QCOLW
        for k, nm in enumerate(names):
            y = RY + 32 + k * 110
            h = named(SHORT[nm], nm) if nm in SHORT else prm(nm)
            c.append(name_label(f"q{b}_{k}_n", h, f"{x + 2} {y} {QCOLW - 4} 30", skin_ui.SEQ_NAME_PX, skin_ui.SEQ_LEGEND_C))
    # roll background and the row lines (fixed: 16 equal rows, row 1 at the bottom)
    c.append(image("rollbg", "ff1a1a1a", f"{GX} {GY} {GW} {GH}"))
    for i in range(ROWS + 1):
        y = GY + GH - i * ROWH
        c.append(image(f"rowline{i}", "ff303030", f"{GX} {min(y, GY + GH - 1):.2f} {GW} 1"))
    # vertical lines behind the hits: snap steps (dim), whole steps (brighter)
    vpad = f"{GX} {GY} {GW + PARK} {GH}"
    for i in range(SNAPLINES):
        c.append(xypad(f"snapline{i + 1}", prm(f"Snap Line {i + 1}"), ly, "psq_snapline.png", vpad))
    for i in range(STEPLINES):
        c.append(xypad(f"stepline{i + 1}", prm(f"Step Line {i + 1}"), ly, "psq_stepline.png", vpad))
    # 1.1: each row's current step as a square behind the hits, one marker per zoom size (8/16/32/64 steps)
    for r in range(ROWS):
        for k in range(ZOOMN):
            w = round(GW / (8 << k))
            # a roll-high pad (like the hit markers); the row's height comes from a constant y value
            yv = max(0.0, min(1.0, ((r + 0.5) * ROWH - int(ROWH) / 2) / (GH - int(ROWH))))
            fixed_y = (f"Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue {yv:.5f} "
                       f"displayString '' name '' value {yv:.5f}")
            c.append(xypad(f"cell{r + 1}_{k}", prm(f"Cell X {r + 1}.{k}"), fixed_y, f"psq_cell{k}.png",
                           xpark_rect(GX, w, GY, GH)))
    # hits: exact bodies from pieces of 1 .. 512 px (each picture 1 px wider, so pieces overlap);
    # each hit's marks (start notch, ratchet gaps, chance ring) follow its own body
    for j in range(SHOWN):
        hy = prm(f"Hit Y {j + 1}")
        for k in range(PIECES):
            c.append(xypad(f"h{j + 1}p{k}", prm(f"Piece {j + 1}.{k}"), hy, f"psq_p{k}.png",
                           xpark_rect(GX, (1 << k) + 1, GY, GH)))
        c.append(xypad(f"h{j + 1}notch", prm(f"Notch X {j + 1}"), hy, "psq_notch.png", xpark_rect(GX, NOTCHW, GY, GH)))
        for k in range(GAPS):
            c.append(xypad(f"h{j + 1}gap{k + 1}", prm(f"Gap {j + 1}.{k + 1}"), hy, "psq_gap.png", xpark_rect(GX, GAPW, GY, GH)))
        c.append(xypad(f"h{j + 1}chance", prm(f"Chance X {j + 1}"), hy, "psq_chance.png", xpark_rect(GX, BADGEW, GY, GH)))
    # the selected hit again on top, in its own colour, with its marks above the highlight
    for k in range(PIECES):
        c.append(xypad(f"selp{k}", prm(f"Sel Piece {k}"), prm("Sel Y"), f"psq_sp{k}.png", xpark_rect(GX, (1 << k) + 1, GY, GH)))
    # 2026-11-25 (user): the selected hit's ratchet hits on its dim body, one marker set per brightness step
    for lv in range(HIT_LEVELS):
        for k in range(8):
            for pc in range(10 if k == 0 else 9):
                c.append(xypad(f"rhit{lv + 1}_{k + 1}_{pc}", prm(f"RHit X {lv + 1}.{k + 1}.{pc}"), prm("Sel Y"), f"psq_h{lv}_{pc}.png",
                               xpark_rect(GX, (1 << pc) + 1, GY, GH)))
    c.append(xypad("selnotch", prm("Sel Notch X"), prm("Sel Y"), "psq_notch.png", xpark_rect(GX, NOTCHW, GY, GH)))
    for k in range(GAPS):
        c.append(xypad(f"selgap{k + 1}", prm(f"Sel Gap {k + 1}"), prm("Sel Y"), "psq_gap.png", xpark_rect(GX, GAPW, GY, GH)))
    c.append(xypad("selchance", prm("Sel Chance X"), prm("Sel Y"), "psq_chance.png", xpark_rect(GX, BADGEW, GY, GH)))
    # selection phase (user, M2): a teal bracket [ around each selected hit's start, 3 px outside the body; it uses the
    # hit's own Hit Y (its pad is 5 px taller at each end, so the 34 px bracket stays centred on the 24 px hit)
    for j in range(SHOWN):
        c.append(xypad(f"mark{j + 1}", prm(f"Mark X {j + 1}"), prm(f"Hit Y {j + 1}"), "psq_mark.png",
                       xpark_rect(GX, MARKW, GY - (MARKH - NOTEH) // 2, GH + MARKH - NOTEH)))
    # the box: two teal L corners (top left, bottom right), arms pointing in, while a box is drawn
    for k in (1, 2):
        c.append(xypad(f"box{k}h", prm(f"Box {k} hx"), prm(f"Box {k} hy"), "psq_boxh.png", xpark_rect(GX, ARML, GY, GH)))
        c.append(xypad(f"box{k}v", prm(f"Box {k} vx"), prm(f"Box {k} vy"), "psq_boxv.png", xpark_rect(GX, ARMT, GY, GH)))
    # row labels left of the roll: "row note"
    for r in range(ROWS):
        # 2026-11-22 (user): the row number dim grey, the note white (the note right-aligned at the roll)
        c.append(name_label(f"labrow{r + 1}", named(str(r + 1), f"Lab {r + 1}"), f"4 {row_top(r):.2f} {GX - 8 - LABNOTEW - 4} {ROWH:.2f}",
                            18, ROWNUM_C, "right verticallyCentred", "SemiBold"))
        c.append(value_label(f"lab{r + 1}", prm(f"Note Text {r + 1}"), f"{GX - 4 - LABNOTEW} {row_top(r):.2f} {LABNOTEW} {ROWH:.2f}",
                             18, "ffffffff", "right verticallyCentred"))
    # ruler and its numbers
    c.append(image("ruler", "ff262626", f"{GX} {RY} {GW} {RH}"))
    for m in range(NUMS):
        c.append(xypad(f"num{m + 1}", prm(f"Num X {m + 1}"), ly, f"psq_n{m + 1}.png", xpark_rect(GX, NUMW, RY, RH)))
    # (drawn after the ruler, so the ruler does not cover it)
    # "more" (hits that are not drawn) at the right end of the ruler
    c.append(value_label("v_more", prm("More Text"), f"{GX + GW - 70} {RY} 66 {RH}", 22, "ffd9a64d", "right verticallyCentred"))
    # selection phase (user): "SEL n" left of it, teal, while hits are selected, on a ruler-coloured box that hides the step
    # numbers under it (the box's x is Sel Text's value: 1 = in place, 0 = off the screen)
    selx = GX + GW - 70 - 4 - 92
    fixed0 = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
              "displayString '' name '' value 0")
    c.append(xypad("selbg", prm("Sel Text"), fixed0, "psq_selbg.png", f"{selx - OFF} {RY} {OFF + 92} {RH}"))
    c.append(value_label("v_sel", prm("Sel Text"), f"{GX + GW - 70 - 4 - 92} {RY} 92 {RH}", 22, "ff5dcaa5", "right verticallyCentred"))
    # cursor, Group lines, then each row's end bar and playhead (on top of the hits)
    c.append(xypad("cursor", prm("Cursor X"), ly, "psq_cursor.png", vpad))
    for i in range(GRPLINES):
        c.append(xypad(f"grpline{i + 1}", prm(f"Grp Line {i + 1}"), ly, "psq_group.png", vpad))
    # 2026-11-25 (user): a see-through shade from each row's end to the right edge of the roll (Max Steps):
    # one picture as wide as the roll per row, its left edge at the end bar (Shade X = left / roll width);
    # in a container of the roll's size, which clips it (the MPC clips children at their container edge)
    shades = [xypad(f"shade{r + 1}", prm(f"Shade X {r + 1}"), ly, "psq_shade.png", f"{GX} {row_top(r):.2f} {2 * GW} {ROWH:.2f}")
              for r in range(ROWS)]
    c += lists._container("psq_shades", shades, f"{GX} {GY} {GW} {GH}")
    lists.defs[-1][1]["ignoreMousePresses"] = True
    for r in range(ROWS):
        rpad = f"{GX} {row_top(r):.2f} {GW + PARK} {ROWH:.2f}"
        c.append(xypad(f"end{r + 1}", prm(f"End X {r + 1}"), ly, "psq_end.png", rpad))
    c.append(image("parkmask", BG, f"{GX + GW + 1} {GY - 4} {PANELX - (GX + GW) - 6} {GH + 8}"))
    # 2026-11-22 (user): row numbers 1-16 (from the bottom) at the right of the roll, 22 px white, on top of the mask
    for r in range(ROWS):
        c.append(name_label(f"rnum{r + 1}", named(str(r + 1), f"Lab {r + 1}"), f"{GX + GW + 4} {row_top(r):.2f} {PANELX - (GX + GW) - 10} {ROWH:.2f}",
                            22, "ffffffff", "left verticallyCentred", "SemiBold"))
    # 1.3: the velocity lane moved to the LANE page
    # FREE button: grey, lit while held
    c.append(image("freebg", "ff3a3a3c", f"{FREEX} {FREEY} {FREEW} {FREEH}"))
    c.append(xypad("freelit", prm("Free Lit"), ly, "psq_freelit.png", xpark_rect(FREEX, FREEW, FREEY, FREEH)))
    c.append(name_label("freetext", named("FREE", "Free Lit"), f"{FREEX} {FREEY} {FREEW} {FREEH}", 26, "ffffffff",
                        "horizontallyCentred verticallyCentred", "SemiBold"))
    # selection phase (user): the chance lines left the SEQ page (they stay on CHANCE); DRAW / SELECT / ERASE above FREE
    for k, t in enumerate(TOOLS):
        c.append(button(f"tool{k}", prm("Tool"), f"psq_tool{k}on.png", f"psq_tool{k}off.png", k, len(TOOLS),
                        f"{PANELX + k * (TOOLW + 4)} {TOOLY} {TOOLW} {TOOLH}"))
    # touch guard (see scalaSeq): a fixed XYPad over the page, under the touch surfaces
    fixed = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
             "displayString '' name '' value 0")
    c.append(xypad("touchguard", fixed, fixed, "psq_none.png", "0 0 1280 628"))
    def touch(nm, t, rect):
        return xypad(nm, f"ResetOnGestureEnd/{prm(f'Touch {t} X')}", f"ResetOnGestureEnd/{prm(f'Touch {t} Y')}", "psq_none.png", rect)
    c.append(touch("t_ruler", "ruler", f"{GX} {-1000} {GW} {RULER_PAD_H}"))
    c.append(touch("t_roll", "roll", f"{GX} {GY} {GW} {GH}"))
    c.append(touch("t_labels", "labels", f"0 {GY} {GX - 4} {GH}"))   # 1.1: a tap on a label switches the row on/off
    c.append(touch("t_free", "free", f"{FREEX} {FREEY} {FREEW} {FREEH}"))
    # 1.1: row on/off. An off row is shaded (label and hits); the toggle square is on top of everything.
    for r in range(ROWS):
        shade = image(f"offshade{r + 1}", SHADE_C, f"0 {row_top(r):.2f} {GX + GW} {ROWH:.2f}")
        shade["bounds"] = {"version": 2, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show", "whenVisible": "Always",
                           "boundsType": "Absolute", "bounds": shade["bounds"]["bounds"],
                           "additionalInvalidatingHandles": [f"IndexedEnabling/0/2/{prm(f'On {r + 1}')}"]}
        c.insert(c.index(next(e for e in c if e["componentData"]["name"] == "touchguard")), shade)
    for r in range(ROWS):
        y = row_top(r) + (ROWH - TOGW) / 2
        # the square only shows the state (under the label touch area, which takes the taps)
        c.insert(c.index(next(e for e in c if e["componentData"]["name"] == "touchguard")), entry(f"rowon{r + 1}", "Button", {"version": 2, "onImage": "psq_togon.png", "offImage": "psq_togoff.png",
                                                    "buttonId": 1, "numButtonsInGroup": 1, "handleName": prm(f"On {r + 1}"),
                                                    "gestureBehaviour": "Instant"}, f"{TOGX} {y:.2f} {TOGW} {TOGW}"))
    # 2026-11-22: the panel's touch cells, on top of the touch guard
    for b, (title, names) in enumerate(BANKS):
        for k, nm in enumerate(names):
            c.append(lists.seq_cell(f"q{b}_{k}_v", P[nm], f"{PANELX + b * QCOLW} {RY + 32 + k * 110} {QCOLW} 76",
                                    drag=nm not in NO_DRAG))
    # 2026-11-26 (user: the header buttons could not be pressed): the touch guard (whole page) and the ruler
    # pad (it reaches above the ruler) lay over them. The header buttons go on top of everything, as the
    # LANE header buttons do (those work on the MPC).
    top = [e for e in c if e["componentData"]["name"] in ("pageprev", "pagenext", "follow", "hitcopy", "hitpaste")
           or e["componentData"]["name"].startswith(("act_", "tool"))]
    c = [e for e in c if e not in top] + top
    root = {"version": 2, "actions": [],
            "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": BG, "image": ""},
                               "unfocussed": {"version": 1, "colour": BG, "image": ""}},
            "ignoreMousePresses": False, "disableCoarseDataWheel": False, "componentsData": c}
    qb = [f"{PANELX + b * QCOLW} {RY - 2} {QCOLW} {32 + 3 * 110 + 78}" for b in range(4)]
    return {"version": 1, "tabName": "SEQ", "fnKeyIndex": 0, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": qb}


# ---- POOL page: a 4 x 4 grid of pads laid out like the MPC pads (row 1 bottom left) ---------------
SLOT_X, SLOT_Y, SLOT_W, SLOT_H = [23, 343, 663, 983], [45, 196, 346, 497], 278, 107
PADW, PADH = 270, 100
ON_C, OFF_C = "d9a64d", "3a3a3c"


def button(nm, handle, on_img, off_img, bid, n, rect):
    return entry(nm, "Button", {"version": 2, "onImage": on_img, "offImage": off_img, "buttonId": bid,
                                "numButtonsInGroup": n, "handleName": handle, "gestureBehaviour": "Instant"}, rect)


def pool_tab(fn_index):
    c = []
    for r in range(ROWS):
        x = SLOT_X[r % 4] + (SLOT_W - PADW) // 2
        y = SLOT_Y[3 - r // 4] + (SLOT_H - PADH) // 2 + CHANCE_SHIFT   # 2026-11-25: under the header
        # 1.0.1: the label under the button (Open MPC: labels on top of buttons swallow taps); the
        # button pictures are frames with a transparent middle, so the text shows through
        # 2026-11-22 (user): the row number dim grey, the note white, side by side around the pad centre
        cx = x + PADW // 2
        c.append(name_label(f"poolrow{r + 1}", named(str(r + 1), f"Lab {r + 1}"), f"{x} {y} {cx - 6 - x} {PADH}", 44, ROWNUM_C,
                            "right verticallyCentred", "SemiBold"))
        c.append(value_label(f"poollab{r + 1}", prm(f"Note Text {r + 1}"), f"{cx + 6} {y} {x + PADW - cx - 6} {PADH}", 44,
                             "ffffffff", "left verticallyCentred"))
        c.append(button(f"pool{r + 1}", prm(f"Row {r + 1}"), "psq_poolon.png", "psq_pooloff.png", 1, 1, f"{x} {y} {PADW} {PADH}"))
    # 2026-11-25 (user): what the pool is for
    c.append(name_label("pool_hdr", named("ROWS THAT SND+ / SND- / SND? CAN PICK", "Row 1"), f"{SLOT_X[0]} {HDR_Y} {SLOT_X[3] + SLOT_W - SLOT_X[0]} {HDR_H}",
                        24, "ffb8b8bc"))
    root = {"version": 2, "actions": [],
            "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": BG, "image": ""},
                               "unfocussed": {"version": 1, "colour": BG, "image": ""}},
            "ignoreMousePresses": False, "disableCoarseDataWheel": True, "componentsData": c}
    top = HDR_H + 1   # 2026-11-25: frames start under the header (was 2026-11-24: QFRAME_TOP above the pads)
    qb = [f"{SLOT_X[k] - 10} {top} {SLOT_W + 20} {min(627, SLOT_Y[3] + SLOT_H + 10 + CHANCE_SHIFT) - top}" for k in range(4)]
    return {"version": 1, "tabName": "POOL", "fnKeyIndex": fn_index, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": qb}


# ---- ROW page: a 4 x 4 row selector in the empty 4th column ------------------------------------------
MPADW, MPADH, MGAP = 62, 128, 6


def row_pads():
    c = []
    x0, y0 = SLOT_X[3] + 4, SLOT_Y[0]
    for r in range(ROWS):
        x = x0 + (r % 4) * (MPADW + MGAP)
        y = y0 + (3 - r // 4) * (MPADH + MGAP)
        c.append(name_label(f"rowpadlab{r + 1}", f"WithName[{r + 1}]/{prm('Sel Row')}", f"{x} {y} {MPADW} {MPADH}", 36, "ffffffff",
                            "horizontallyCentred verticallyCentred", "SemiBold"))
        c.append(button(f"rowpad{r + 1}", prm("Sel Row"), "psq_rowon.png", "psq_rowoff.png", r, ROWS, f"{x} {y} {MPADW} {MPADH}"))
    return c


def fine_by_default(tui):
    """Knobs, faders and the data wheel move by the fine step without Shift (as scalaSeq)."""
    tui = tui.replace('"disableCoarseDataWheel": false', '"disableCoarseDataWheel": true')
    return re.sub(r'("key": "Data",\s*"value": ")(Parameter \d+")', r'\1DisableCoarseIncrement/\2', tui)


def number_png(path, n):
    """A step number, left-aligned, 3 x 5 pixel font at scale 3 (15 px high)."""
    text, scale, w, h = str(n), 3, NUMW, 17
    lit = set()
    for i, ch in enumerate(text):
        for ry, row in enumerate(DIGITS[ch]):
            for rx, bit in enumerate(row):
                if bit == "1":
                    for dy in range(scale):
                        for dx in range(scale):
                            lit.add((i * 4 * scale + rx * scale + dx, 1 + ry * scale + dy))
    png_pixels(path, w, h, lambda x, y: hexc("b4b2a9") if (x, y) in lit else (0, 0, 0, 0))


def pictures():
    rh = int(ROWH)
    shade = (0x1e, 0x1d, 0x1e, 0xa0)   # 2026-11-25: as SHADE_C (an off row)
    png_pixels(os.path.join(OUT, "psq_shade.png"), GW, rh, lambda x, y: shade)
    png_pixels(os.path.join(OUT, "psq_lnshade.png"), LW, VH, lambda x, y: shade)
    for k in range(PIECES):
        png_pixels(os.path.join(OUT, f"psq_p{k}.png"), (1 << k) + 1, NOTEH, lambda x, y: hexc(NOTE_C))
        body = mix(ROLL_BG, SEL_C, BODY_OPACITY)
        png_pixels(os.path.join(OUT, f"psq_sp{k}.png"), (1 << k) + 1, NOTEH, lambda x, y: body)
    body = mix(ROLL_BG, SEL_C, BODY_OPACITY)
    bodyhex = "%02x%02x%02x" % body[:3]
    for lv in range(HIT_LEVELS):
        col = mix(bodyhex, SEL_C, HIT_OPACITY[lv])
        for pc in range(10):
            png_pixels(os.path.join(OUT, f"psq_h{lv}_{pc}.png"), (1 << pc) + 1, NOTEH, lambda x, y: col)
    png_pixels(os.path.join(OUT, "psq_notch.png"), NOTCHW, NOTEH, lambda x, y: hexc(DARK_C))
    png_pixels(os.path.join(OUT, "psq_gap.png"), GAPW, NOTEH, lambda x, y: hexc(DARK_C))

    def ring(x, y):
        r = math.hypot(x + 0.5 - BADGEW / 2, y + 0.5 - NOTEH / 2)
        return hexc(DARK_C) if 4.5 <= r <= 7 else (0, 0, 0, 0)
    png_pixels(os.path.join(OUT, "psq_chance.png"), BADGEW, NOTEH, ring)
    png_pixels(os.path.join(OUT, "psq_vel.png"), VELW, VH, lambda x, y: hexc(NOTE_C))
    for k in range(ZOOMN):   # 2026-11-24: the lane cursor, see-through teal, one width per Steps/Page size
        png_pixels(os.path.join(OUT, f"psq_lncur{k}.png"), round(LW / (8 << k)), VH, lambda x, y: hexc(SEL_C)[:3] + (0x60,))
    sys.path.insert(0, os.path.join(SDK, "tools"))   # 2026-11-24: the short fader strip of the LOCK page
    import make_ui_kit
    rows = make_ui_kit.render_fader(LOCK_FADER_W, skin_ui.FADER_H, 127, make_ui_kit.make_theme(KIT_THEME), False, False)
    make_ui_kit.write_png(os.path.join(OUT, "fader_h_uni_short.png"), LOCK_FADER_W, rows)
    for k in range(ZOOMN):   # 1.3: CC lane bars (amber), one width per Steps/Page size
        png_pixels(os.path.join(OUT, f"psq_lnplay{k}.png"), round(LW / (8 << k)), LNPLAYH, lambda x, y: hexc("d31145"))   # 2026-11-22: red line
        png_pixels(os.path.join(OUT, f"psq_lnbar{k}.png"), max(2, int(LW / (8 << k)) - 2), VH, lambda x, y: hexc(NOTE_C))
    asz = 24
    while asz > 14 and skin_ui._text_w("ASSIGN", asz) > 84:
        asz -= 1
    skin_ui.text_png(os.path.join(OUT, "psq_asgn_off.png"), 90, 40, "ASSIGN", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), asz)
    skin_ui.text_png(os.path.join(OUT, "psq_asgn_on.png"), 90, 40, "ASSIGN", skin_ui.ON_C, skin_ui.DARK_C, asz)
    skin_ui.text_png(os.path.join(OUT, "psq_lasgn_off.png"), 248, 48, "ASSIGN", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), skin_ui.NAME_PX)
    skin_ui.text_png(os.path.join(OUT, "psq_lasgn_on.png"), 248, 48, "ASSIGN", skin_ui.ON_C, skin_ui.DARK_C, skin_ui.NAME_PX)
    for k in range(10):   # 2026-11-28 (user): the list position bar pieces, 6 px wide, grey
        png_pixels(os.path.join(OUT, f"psq_bar{k}.png"), 6, 1 << k, lambda x, y: (0x8a, 0x88, 0x85, 255))
    for i, nm in enumerate(("VEL", "L1", "L2", "L3", "L4")):   # direct-params: 4 parameter lanes
        skin_ui.text_png(os.path.join(OUT, f"psq_lane{i}_on.png"), 70, HBH, nm, skin_ui.ON_C, skin_ui.DARK_C, 24)
        skin_ui.text_png(os.path.join(OUT, f"psq_lane{i}_off.png"), 70, HBH, nm, skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 24)
    # 2026-11-25: the LANE header's own (bigger) buttons; SEQ and LOCK keep theirs
    skin_ui.text_png(os.path.join(OUT, "psq_lsend_on.png"), 80, HBH, "SEND", skin_ui.ON_C, skin_ui.DARK_C, 24)
    skin_ui.text_png(os.path.join(OUT, "psq_lsend_off.png"), 80, HBH, "SEND", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 24)
    skin_ui.text_png(os.path.join(OUT, "psq_lprev.png"), 64, HBH, "<", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 26)
    skin_ui.text_png(os.path.join(OUT, "psq_lnext.png"), 64, HBH, ">", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 26)
    skin_ui.text_png(os.path.join(OUT, "psq_lfollowon.png"), 80, HBH, "FOLLOW", skin_ui.ON_C, skin_ui.DARK_C, 18)
    skin_ui.text_png(os.path.join(OUT, "psq_lfollowoff.png"), 80, HBH, "FOLLOW", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 18)
    skin_ui.text_png(os.path.join(OUT, "psq_send_on.png"), 90, 40, "SEND", skin_ui.ON_C, skin_ui.DARK_C, 24)
    skin_ui.text_png(os.path.join(OUT, "psq_send_off.png"), 90, 40, "SEND", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 24)
    png_pixels(os.path.join(OUT, "psq_svel.png"), VELW, VH, lambda x, y: hexc(SEL_C))
    for n in range(1, NUMS + 1):
        number_png(os.path.join(OUT, f"psq_n{n}.png"), n)
    png_pixels(os.path.join(OUT, "psq_snapline.png"), 1, GH, lambda x, y: hexc("333333"))
    png_pixels(os.path.join(OUT, "psq_stepline.png"), 1, GH, lambda x, y: hexc("4a4a4a"))
    png_pixels(os.path.join(OUT, "psq_group.png"), 2, GH, lambda x, y: hexc("6a6a6c"))
    png_pixels(os.path.join(OUT, "psq_end.png"), 3, rh, lambda x, y: hexc("8a8885"))
    for k in range(ZOOMN):   # the current step: white at 25 %
        png_pixels(os.path.join(OUT, f"psq_cell{k}.png"), round(GW / (8 << k)), rh, lambda x, y: (0xff, 0xff, 0xff, 0x40))
    skin_ui.text_png(os.path.join(OUT, "psq_prev.png"), 40, 40, "<", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 26)
    skin_ui.text_png(os.path.join(OUT, "psq_next.png"), 40, 40, ">", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 26)
    fw = FOLLOW_W
    skin_ui.text_png(os.path.join(OUT, "psq_followon.png"), fw, 40, "FOLLOW", skin_ui.ON_C, skin_ui.DARK_C, 18)
    skin_ui.text_png(os.path.join(OUT, "psq_followoff.png"), fw, 40, "FOLLOW", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 18)
    for nm, t, _ in ACTIONS:   # selection phase: the header actions, 17 px
        skin_ui.text_png(os.path.join(OUT, f"psq_a{nm}on.png"), ACT_W, 40, t, skin_ui.ON_C, skin_ui.DARK_C, 17)
        skin_ui.text_png(os.path.join(OUT, f"psq_a{nm}off.png"), ACT_W, 40, t, skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 17)
    for k, t in enumerate(TOOLS):   # selection phase: the active tool green with dark text, the others grey
        skin_ui.text_png(os.path.join(OUT, f"psq_tool{k}on.png"), TOOLW, TOOLH, t, hexc(TOOL_C)[:3], skin_ui.DARK_C, 18)
        skin_ui.text_png(os.path.join(OUT, f"psq_tool{k}off.png"), TOOLW, TOOLH, t, skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 18)

    def bracket(x, y):   # 3 px bar at the left, 3 px arms at the top and bottom
        return hexc(SEL_C) if x < 3 or y < 3 or y >= MARKH - 3 else (0, 0, 0, 0)
    png_pixels(os.path.join(OUT, "psq_mark.png"), MARKW, MARKH, bracket)
    png_pixels(os.path.join(OUT, "psq_selbg.png"), 92, RH, lambda x, y: hexc("262626"))   # the ruler's colour
    png_pixels(os.path.join(OUT, "psq_boxh.png"), ARML, ARMT, lambda x, y: hexc(SEL_C))
    png_pixels(os.path.join(OUT, "psq_boxv.png"), ARMT, ARML, lambda x, y: hexc(SEL_C))
    png_pixels(os.path.join(OUT, "psq_togon.png"), TOGW, TOGW, lambda x, y: hexc(ON_C))
    png_pixels(os.path.join(OUT, "psq_togoff.png"), TOGW, TOGW, lambda x, y: hexc(OFF_C))
    png_pixels(os.path.join(OUT, "psq_cursor.png"), 13, GH, lambda x, y: (0x37, 0x8a, 0xdd, 0x60))
    png_pixels(os.path.join(OUT, "psq_freelit.png"), FREEW, FREEH, lambda x, y: hexc("6a6a6c"))
    png_pixels(os.path.join(OUT, "psq_none.png"), 2, 2, lambda x, y: (0, 0, 0, 0))
    def frame(w, h, col, t=6):   # a frame with a transparent middle
        return lambda x, y: hexc(col) if (x < t or y < t or x >= w - t or y >= h - t) else (0, 0, 0, 0)
    png_pixels(os.path.join(OUT, "psq_poolon.png"), PADW, PADH, frame(PADW, PADH, ON_C))
    png_pixels(os.path.join(OUT, "psq_pooloff.png"), PADW, PADH, frame(PADW, PADH, OFF_C))
    png_pixels(os.path.join(OUT, "psq_rowon.png"), MPADW, MPADH, frame(MPADW, MPADH, ON_C))
    png_pixels(os.path.join(OUT, "psq_rowoff.png"), MPADW, MPADH, frame(MPADW, MPADH, OFF_C))


# 1.1: the list controls (common/skin_ui.py) by tab: (slot, kind, parameter, list id or choices)
LIST_IDS = {"Entry Len": 1, "Op 1": 2, "Op 2": 3, "Op 3": 4, "Op 4": 5, "PTN 1": 6, "PTN 2": 7, "PTN 3": 8, "PTN 4": 9, "Rate": 10,
            "Ratio": 11, "Lane Rate": 12, "Lane Ratio": 13, "Restart Rate": 14}
N_LISTS = 15   # list ids 1-14 and 0 = none (the plugin's "List Open" range)
TEAL = (0x5d, 0xca, 0xa5)
RATIOS = ["0.25", "0.33", "0.5", "0.67", "0.75", "0.8", "1", "1.25", "1.33", "1.5", "1.67", "2", "2.5", "3", "4"]
NOT_VEL = "RangedEnabling/1/4/5/{Lane}"   # direct-params: lanes L1-L4 (choices 1-4 of 5)            # LANE settings: hidden while VEL is shown
# 1.3: per list: (title shown, visibility handles, lit colour of each choice); handles use {param name}
LIST_OPTS = {
    "Rate Mode": ("Mode", [], [skin_ui.ON_C, TEAL]),
    "Ratio": (None, ["IndexedEnabling/1/2/{Rate Mode}"], None),
    "Lane Rate": ("Rate", [NOT_VEL], None),
    "Lane Mode": ("Mode", [NOT_VEL], [skin_ui.ON_C, TEAL]),
    "Lane Ratio": ("Ratio", [NOT_VEL, "IndexedEnabling/1/2/{Lane Mode}"], None),
    "Lane Dir": ("Direction", [NOT_VEL], None),
}
# 1.3: titles and visibility of generated controls (by tab)
GEN_OPTS = {
    "LANE": {"Lane CC": ("CC Num", [NOT_VEL]), "Lane Steps": ("Steps", [NOT_VEL]), "Rest": (None, [NOT_VEL]),
             "Lane Fine": ("Fine", [NOT_VEL, "IndexedEnabling/1/2/{Lane Mode}"])},
    # 2026-11-25 (user): the CCs of the SMP REV and CC chance operations (header CHANCE OP CCs)
    "ROW": {"CC Rest": ("CC REST", [])},   # direct-params: Rev CC and CC Num are gone (targets on ASSIGN)
}
# 2026-11-24 (user): new slots (slot k = 4 * row + column)
LISTS = {
    "ASSIGN": [(4, "pads", "Mode"), (0, "pads", "As Op")],   # 2026-11-28: REV / CC instead of Slot   # 2026-11-28: pads (the kit switch drew no captions on the G2)
    # 2026-11-25 (user): Snap above Entry Len; the tall pads were cut in the bottom slot (seen on the MPC One G2)
    "HIT": [(10, "tallpads", "Snap"), (14, "popup", "Entry Len")],
    "CHANCE": [(0, "popup", "Op 1"), (1, "popup", "Op 2"), (2, "popup", "Op 3"), (3, "popup", "Op 4"),
               (8, "popup", "PTN 1"), (9, "popup", "PTN 2"), (10, "popup", "PTN 3"), (11, "popup", "PTN 4")],
    "RATE": [(0, "popup", "Rate"), (4, "pads", "Rate Mode"), (8, "popup", "Ratio"), (13, "pads", "Direction")],
    "LANE": [(10, "popup", "Lane Rate"), (11, "pads", "Lane Mode"), (12, "popup", "Lane Ratio"), (14, "pads", "Lane Dir")],
    "SETUP": [(2, "pads", "PTN Count"), (1, "pads", "Steps/Page"), (13, "popup", "Restart Rate")],   # 2026-11-25 (user): Restart Rate under Group
}


def handles(text):
    """'IndexedEnabling/1/2/{Rate Mode}' -> the handle with the parameter index."""
    return re.sub(r"\{([^}]+)\}", lambda m: prm(m.group(1)), text)


def gen_opts(tab):
    """1.3: titles (WithName) and visibility of the generated controls of a tab (GEN_OPTS)."""
    opts = GEN_OPTS.get(tab["tabName"], {})
    for e in tab["componentDefinition"]["componentsData"]:
        for m in e["handle remapping"]["map"]:
            hit = re.fullmatch(r"Parameter (\d+)", m["value"])
            if not hit:
                continue
            name = next((n for n, i in P.items() if i == int(hit.group(1))), None)
            if name not in opts:
                continue
            title, vis = opts[name]
            if title:
                m["value"] = f"DisableCoarseIncrement/WithName[{title}]/{m['value']}"
            b = e["bounds"]
            extra = [handles(v) for v in vis]
            if extra:
                b["version"] = 2
                b["additionalInvalidatingHandles"] = b.get("additionalInvalidatingHandles", []) + extra


HBH = 56            # 2026-11-25 (user): LANE header button height
LX, LW = 343, 918   # 2026-11-25 (user): the LANE page lane starts at Q-Link column 2 and runs to the right edge


def xpark_lane(base_x, w, y, h):
    """A pad for an x-parked marker on the LANE page lane (as xpark_rect, with the lane width)."""
    return f"{base_x - OFF} {y} {OFF + LW + w} {h}"


def lane_parts():
    """1.3: the LANE page under its generated controls: header, the lane (velocity or CC bars), its
    current step, a mask under the lane, the touch guard and the lane touch pad."""
    c = []
    fixed0 = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
              "displayString '' name '' value 0")
    lane = prm("Lane")
    zoom_vis = lambda k: f"IndexedEnabling/{k}/{ZOOMN}/{prm('Steps/Page')}"
    def vis(e, hs):
        e["bounds"]["version"] = 2
        e["bounds"]["additionalInvalidatingHandles"] = hs
        return e
    c.append(image("lanebg", "ff1a1a1a", f"{LX} {VY} {LW} {VH}"))
    # 2026-11-24: the cursor of the CC lane (Lane Step knob, or the last touch): a see-through teal column
    # as wide as the step (one marker per Steps/Page size), behind the bars
    for k in range(ZOOMN):
        c.append(vis(xypad(f"lncur{k}", prm(f"Lane Cur X {k + 1}"), fixed0, f"psq_lncur{k}.png",
                           xpark_lane(LX, LW / (8 << k), VY, VH)), [zoom_vis(k), f"RangedEnabling/1/4/5/{lane}"]))
    # CC bars: one set per Steps/Page size; bar j of a set sits in step column j of the page
    for k in range(ZOOMN):
        z = 8 << k
        colw = LW / z
        bw = max(2, int(colw) - 2)
        for j in range(z):
            x = LX + j * colw + 1
            c.append(vis(xypad(f"lnbar{k}_{j + 1}", fixed0, prm(f"Lane Bar Y {j + 1}"), f"psq_lnbar{k}.png", f"{x:.2f} {VY} {bw} {2 * VH}"),
                         [zoom_vis(k), f"RangedEnabling/1/4/5/{lane}"]))
    # velocity bars of the selected row's hits (moved from the SEQ page)
    vv = f"IndexedEnabling/0/5/{lane}"
    for j in range(SHOWN):
        c.append(vis(xypad(f"vel{j + 1}", prm(f"Vel X {j + 1}"), prm(f"Vel Y {j + 1}"), "psq_vel.png", xpark_lane(LX, VELW, VY, 2 * VH)), [vv]))
    c.append(vis(xypad("selvel", prm("Sel Vel X"), prm("Sel Vel Y"), "psq_svel.png", xpark_lane(LX, VELW, VY, 2 * VH)), [vv]))
    # 2026-11-25 (user): the shade after Max Steps, over the bars (left edge = Lane Shade X x lane width)
    c.append(xypad("lnshade", prm("Lane Shade X"), fixed0, "psq_lnshade.png", f"{LX} {VY} {2 * LW} {VH}"))
    # the bars reach below the lane: a mask over that part (the generated controls are drawn on top)
    c.append(image("lanemask", BG, f"0 {VY + VH} 1280 {VH + 4}"))
    c.append(image("lanemaskl", BG, f"0 {VY} {LX} {VH}"))
    c.append(image("lanemaskr", BG, f"{LX + LW} {VY} {1280 - LX - LW} {VH}"))
    # 2026-11-22 (user): the current step of the shown lane (VEL: the selected row's step) as a thin red
    # line under the bars, as wide as the step; on top of the mask, so no bar hides it
    for k in range(ZOOMN):
        w = LW / (8 << k)
        c.append(vis(xypad(f"lnplay{k}", prm(f"Lane Play X {k + 1}"), fixed0, f"psq_lnplay{k}.png",
                           xpark_lane(LX, w, VY + VH + 2, LNPLAYH)), [zoom_vis(k)]))
    c.append(xypad("touchguard", fixed0, fixed0, "psq_none.png", "0 0 1280 628"))
    c.append(xypad("t_lane", f"ResetOnGestureEnd/{prm('Touch lane X')}", f"ResetOnGestureEnd/{prm('Touch lane Y')}", "psq_none.png",
                   f"{LX} {VY} {LW} {VH}"))
    # header: lane pads, Row < n >, page < n/m >, FOLLOW
    # 2026-11-25 (user): bigger header buttons, 56 px tall (were 40): lane pads 100 wide, < > 64 wide,
    # FOLLOW and SEND 80 wide; the ROW label stays
    x = LX   # direct-params: no SEND; 5 lane pads
    for i, nm in enumerate(("VEL", "L1", "L2", "L3", "L4")):
        c.append(button(f"lanesel{i}", lane, f"psq_lane{i}_on.png", f"psq_lane{i}_off.png", i, 5, f"{x} 0 70 {HBH}"))
        x += 74
    c.append(name_label("h_row", named("ROW", "Sel Row"), f"{x} 0 62 {HBH}", 24, "ffb8b8bc"))
    x += 62
    c.append(button("rowprev", prm("Sel Row Prev"), "psq_lprev.png", "psq_lprev.png", 1, 1, f"{x} 0 64 {HBH}"))
    c.append(value_label("v_row", prm("Sel Row"), f"{x + 64} 0 46 {HBH}", 30, "ffffffff", "horizontallyCentred verticallyCentred"))
    c.append(button("rownext", prm("Sel Row Next"), "psq_lnext.png", "psq_lnext.png", 1, 1, f"{x + 110} 0 64 {HBH}"))
    x += 180
    c.append(button("pageprev", prm("Page Prev"), "psq_lprev.png", "psq_lprev.png", 1, 1, f"{x} 0 64 {HBH}"))
    c.append(value_label("v_page", prm("View Text"), f"{x + 64} 0 62 {HBH}", 28, "ffffffff", "horizontallyCentred verticallyCentred"))
    c.append(button("pagenext", prm("Page Next"), "psq_lnext.png", "psq_lnext.png", 1, 1, f"{x + 126} 0 64 {HBH}"))
    c.append(button("follow", prm("Follow"), "psq_lfollowon.png", "psq_lfollowoff.png", 1, 1, f"{x + 196} 0 80 {HBH}"))
    return c


def lane_controls(lists):
    """2026-11-25 (user): Q-Link column 1, knobs 1-2 as controls in slots 0 and 4 (left of the lane):
    Lane Step as a < value > control and Lane Value as a fader, named STEP / VALUE (CC lane) or HIT / VEL."""
    lane = prm("Lane")
    out = []
    for tag, vis, t_step, t_val in (("cc", f"RangedEnabling/1/4/5/{lane}", "STEP", "VALUE"),
                                    ("vel", f"IndexedEnabling/0/5/{lane}", "HIT", "VEL")):
        out += lists.step_control(f"ls_{tag}", P["Lane Step"], P["Lane Prev"], P["Lane Next"], 0, t_step, [vis])
        x, y = skin_ui.slot_xy(4)
        e = entry(f"lv_{tag}", "faderUni", {"version": 1, "handleName": "Data"}, f"{x} {y} {skin_ui.SLOT_W} {skin_ui.SLOT_H}",
                  [{"key": "Data", "value": f"DisableCoarseIncrement/WithName[{t_val}]/{prm('Lane Value')}"}])
        e["bounds"].update({"version": 2, "acceptsHWFocus": "Yes", "showWhenDataModelInvalid": "Hide",
                            "additionalInvalidatingHandles": [vis]})
        out.append(e)
    return out


def used_slots(page):
    return {k for k, c in enumerate(page["controls"]) if c != "empty"}


def qlink_bounds(slots, tall=(), top_min=0):
    """One frame per column around its controls. 2026-11-24: the frame starts QFRAME_TOP px above the top
    control, so the MPC's Q badge sits above the name; tall: slots whose pads run TALL_EXTRA px lower;
    top_min: no frame starts above this y (the CHANCE header strip)."""
    out = []
    for col in range(4):
        rows = [k // 4 for k in slots if k % 4 == col]
        if rows:
            y0, y1 = skin_ui.SLOT_Y[min(rows)], skin_ui.SLOT_Y[max(rows)]
            top = max(top_min, y0 - skin_ui.QFRAME_TOP)
            # tall pads add room only when they are the column's bottom control
            bottom = min(627, y1 + skin_ui.SLOT_H + 10 + (skin_ui.TALL_EXTRA if any(k % 4 == col and k // 4 == max(rows) for k in tall) else 0))
            out.append(f"{skin_ui.SLOT_X[col] - 10} {top} {skin_ui.SLOT_W + 20} {bottom - top}")
    return out


# 1.2: step controls: page -> [(slot, parameter, < parameter, > parameter)]
STEPS = {"HIT": [(0, "Hit", "Hit Prev", "Hit Next", None), (4, "Row", "Row Prev", "Row Next", None),
                 (8, "Move", "Move Prev", "Move Next", None), (12, "Length", "Len Prev", "Len Next", None)],
         "LOCK": [(2, "Hit", "Hit Prev", "Hit Next", None), (6, "Sel Row", "Sel Row Prev", "Sel Row Next", "Row")],
         "RATE": [(3, "Sel Row", "Sel Row Prev", "Sel Row Next", "Row")],
         "ASSIGN": [(13, "Sel Row", "Sel Row Prev", "Sel Row Next", "Row")]}   # 2026-11-28: under the Track list   # direct-params: targets are per row


# 2026-11-24 (user): the order of the function keys; a tuple = one key with sub-tabs (press the key again).
# SUBTABS = False gives each page its own key in the same order (the fallback if sub-tabs fail on the MPC).
SUBTABS = True
TAB_ORDER = [("SEQ", "BITS"), "HIT", ("CHANCE", "ASSIGN"), "LANE", "LOCK", ("ROW", "RATE"), "POOL", "MATRIX", "SETUP"]   # MATRIX before SETUP (user 2026-12-17)   # 2026-11-28 (user): ASSIGN under CHANCE   # direct-params: ASSIGN under LOCK
# Program Mode Q-Links (knobs banked to the plugin), one column per set, top to bottom (user, 2026-11-24);
# Range Start, Range End, Direction, Rate, Swing, Ratio and Fine are those of the selected row
PROGRAM_COLUMNS = [["Bit", "Range Start", "Range End", "Direction"], ["Rate", "Swing", "Ratio", "Fine"],
                   ["Prob 1", "Prob 2", "Prob 3", "Prob 4"], ["Sel Row", "Hit", "VEL", "RATCH"]]
LOCK_FADER_W = 150   # 2026-11-24: Lock CC fader strip; the SEND button (90 px) sits right of it
KIT_THEME = "mono"   # as ui.json "kit"
HDR_Y, HDR_H, CHANCE_SHIFT = 0, 30, 17   # CHANCE: header strip, and how far the controls move down


def chance_header(lists):
    """2026-11-24: CHANCE header strip (touch only): Hit < > and Row < >; HIT 1/1 and ROW 1 as on SEQ."""
    lt = lists._img("hdr_prev", 56, HDR_H, "<", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 26)
    gt = lists._img("hdr_next", 56, HDR_H, ">", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 26)
    c, x = [], 23
    for label, pname, prev, nxt, nw, vw in (("HIT", "Hit", "Hit Prev", "Hit Next", 54, 80),
                                            ("ROW", "Sel Row", "Sel Row Prev", "Sel Row Next", 62, 46)):
        c.append(button(f"hdr_{label}_prev", prm(prev), lt, lt, 1, 1, f"{x} {HDR_Y} 56 {HDR_H}"))
        c.append(button(f"hdr_{label}_next", prm(nxt), gt, gt, 1, 1, f"{x + 62} {HDR_Y} 56 {HDR_H}"))
        x += 130
        c.append(name_label(f"ch_{label}", named(label, pname), f"{x} {HDR_Y} {nw} {HDR_H}", 24, "ffb8b8bc"))
        c.append(value_label(f"cv_{label}", prm(pname), f"{x + nw} {HDR_Y} {vw} {HDR_H}", 26))
        x += nw + vw + 20
    return c


def lock_short(tab):
    """2026-11-28 (user): the Lock 1-8 faders get the short strip, for ASSIGN at the right."""
    ids = {f"Parameter {P[f'Lock {k + 1}']}" for k in range(8)}
    for e in tab["componentDefinition"]["componentsData"]:
        vals = [m["value"].split("/")[-1] for m in e["handle remapping"]["map"]]
        if e["componentData"]["type"] == "faderUni" and any(v in ids for v in vals):
            e["componentData"]["type"] = "faderUniShort"


def lock_cc_short(tab):
    """2026-11-24: the Lock CC faders get the short strip (the header stays full width), for SEND at the right."""
    ids = {f"Parameter {P[f'Lock CC {k + 1}']}" for k in range(4)}
    for e in tab["componentDefinition"]["componentsData"]:
        vals = [m["value"].split("/")[-1] for m in e["handle remapping"]["map"]]
        if e["componentData"]["type"] == "faderUni" and any(v in ids for v in vals):
            e["componentData"]["type"] = "faderUniShort"


def vise(e, hs):
    """2026-11-28: visibility handles on one entry (all must hold), as vis() on the LANE page."""
    if hs:
        e["bounds"]["version"] = 2
        e["bounds"]["additionalInvalidatingHandles"] = list(hs)
    return e


def assign_lists(tag="", vis=None):
    """direct-params: the ASSIGN lists (the CHANCE ASSIGN sub-page and the assign panel). 2026-11-28 (user):
    finger-scrolled (one touch pad per list: a tap picks the row under the finger, a drag scrolls in whole rows);
    34 px rows (7 Track, 10 Param); the picked row amber with dark text; a thin grey position bar right of each
    list. tag: a name suffix (the panel), vis: visibility handles of every part. Returns (on top, under)."""
    V = list(vis or [])
    out, under = [], []
    TRW, PRW, ROWH, PITCH, PADB, PADL = 300, 300, 52, 56, 16, 16   # 34 px rows   # PITCH, PADB as kLstPitch, kLstPadB in the code
    tx, px, y0 = skin_ui.SLOT_X[1] - 6, skin_ui.SLOT_X[2] - 6, 52
    out.append(vise(name_label(f"tr_hdr{tag}", named("TRACK", "Track"), f"{tx} 6 {TRW} 40", 24, "ffb8b8bc"), V))
    out.append(vise(name_label(f"pr_hdr{tag}", named("PARAM", "Param"), f"{px} 6 {PRW} 40", 24, "ffb8b8bc"), V))
    # user 2026-12-16: TRACK 4 rows (LAYER under it; TRACK_ROWS as kTrRowsShown in the code)
    for kind, x, w, n, tp, bar in (("Track", tx, TRW, TRACK_ROWS, "trk", "trbar"), ("Param", px, PRW, 10, "prm", "prbar")):
        for r in range(n):
            y = y0 + r * PITCH
            sel = f"IndexedEnabling/1/2/{prm(f'{kind} Sel {r + 1}')}"
            out.append(vise(image(f"{kind[0]}bg{r}{tag}", "ff242426", f"{x} {y} {w} {ROWH}"), V))
            out.append(vise(value_label(f"{kind[0]}row{r}{tag}", prm(f"{kind} Row {r + 1}"), f"{x + 10} {y} {w - 14} {ROWH}", 34), V))
            # user 2026-11-28: the picked row amber with dark text, as the other selections
            out.append(vise(image(f"{kind[0]}hi{r}{tag}", "ffd9a64d", f"{x} {y} {w} {ROWH}"), V + [sel]))
            out.append(vise(value_label(f"{kind[0]}rowd{r}{tag}", prm(f"{kind} Row {r + 1}"), f"{x + 10} {y} {w - 14} {ROWH}", 34, "ff1e1d1e"), V + [sel]))
        h = n * PITCH - 4
        # the touch pad over the rows: PADL px further left and PADB px lower, so no touch on a row gives 0
        out.append(vise(xypad(f"{kind[0]}touch{tag}", f"ResetOnGestureEnd/{prm(f'Touch {tp} X')}", f"ResetOnGestureEnd/{prm(f'Touch {tp} Y')}",
                              "psq_none.png", f"{x - PADL} {y0} {w + PADL} {h + PADB}"), V))
        bx = x + w + 4   # the position bar, 6 px wide, in the gap right of the list
        for k in range(10):
            under.append(vise(xypad(f"{bar}{k}{tag}", prm(f"{bar} X{k}"), prm(f"{bar} Y{k}"), f"psq_bar{k}.png",
                                    f"{-30} {y0} {bx + 30 + 6} {h + (1 << k)}"), V))
    # column 4 (user 2026-11-28): the scroll hint, the target text and the paramBridge state, 28 px, up to 2 lines
    c4 = skin_ui.SLOT_X[3]
    # user 2026-12-16: under DONE of the search; the hint 4 lines (with Layer)
    # user 2026-12-16: the MPC draws a label on one line, so the hint is one line per Q-Link (fixed texts per page)
    for i, line in enumerate(HINTS[tag]):
        out.append(vise(name_label(f"as_hint{i}{tag}", f"WithName[{line}]/{prm('Assign Hint')}", f"{c4} {368 + 34 * i} {skin_ui.SLOT_W} 34",
                                   28, "ffb4b2a9"), V))
    out.append(vise(value_label(f"as_text{tag}", prm("Assign"), f"{c4} 508 {skin_ui.SLOT_W} 60", 28), V))
    out.append(vise(value_label(f"as_pb{tag}", prm("paramBridge"), f"{c4} 572 {skin_ui.SLOT_W} 34", 28, "ffb8b8bc"), V))
    return out, under


TGT_ON = None   # set in main() (needs the parameter indices)
TRACK_ROWS = 4   # user 2026-12-16
HINTS = {   # the MPC's Q-Link numbering (column x 4 + row); as the Assign Hint text in the code
    "": ["Q-Link 5: TRACK", "Q-Link 9: PARAM", "Q-Link 10: PAGE", "Q-Link 7: Layer"],
    "_LANE": ["Q-Link 14: scroll", "Q-Link 13: page", "Q-Link 3: Target", "Q-Link 6: Layer"],
    "_LOCK": ["Q-Link 15: scroll", "Q-Link 14: page", "Q-Link 11: Target", "Q-Link 12: Layer"],
    # MATRIX (2026-12-17): the active row's four knobs drive the panel (their Q-Link numbers depend on the row)
    "_MATRIX": ["Row knob 1: TRACK", "Row knob 2: PARAM", "Row knob 3: Target", "Row knob 4: Layer"],
}
SEARCH_PICS = {}   # the search keyboard's pictures (common/search_skin.py)
KB_COVER = (20, 52, 636, 418)   # user 2026-12-16: what the open keyboard (and its SEARCH heading) covers: x0 y0 x1 y1


def add_vis(e, hs):
    """Appends visibility handles to an entry (vise() replaces them)."""
    b = e["bounds"]
    b["version"] = 2
    b["additionalInvalidatingHandles"] = list(b.get("additionalInvalidatingHandles", [])) + list(hs)
    return e


def hide_under_keyboard(entries, skip=()):
    """user 2026-12-16: the controls under the open keyboard hide while it is open (not full-page backgrounds and
    guards, not the search's own entries)."""
    closed = f"IndexedEnabling/0/2/{prm('Search Open')}"
    for e in entries:
        nm = e["componentData"]["name"]
        if any(nm.startswith(k) for k in tuple(skip) + ("prbar",)):   # PARAM's position bar stays (it is right of the keyboard)
            continue
        x, y, w, h = (float(v) for v in e["bounds"]["bounds"].split())
        if w >= 1280:
            continue
        if x < KB_COVER[2] and x + w > KB_COVER[0] and y < KB_COVER[3] and y + h > KB_COVER[1]:
            add_vis(e, [closed])
    return entries


def search_layer(tag, target_e, vis=()):
    """user 2026-12-16 (mockups/search_all/1): LAYER under the TRACK list (as TARGET, shown while Layer On), the search
    field right of the PARAM heading, DONE in column 4 under ALL ROWS, the keyboard, "no match" in PARAM's second row.
    vis: the panel's visibility handles."""
    import copy
    lay = copy.deepcopy(target_e)
    lay["componentData"]["name"] = f"Layer{tag}"
    lay["handle remapping"]["map"] = [{"key": "Data", "value": f"DisableCoarseIncrement/{prm('Layer')}"}]
    lay["bounds"]["bounds"] = f"{skin_ui.SLOT_X[1]} 284 {skin_ui.SLOT_W} {skin_ui.SLOT_H}"
    lay["bounds"]["additionalInvalidatingHandles"] = []
    add_vis(lay, list(vis) + [f"IndexedEnabling/1/2/{prm('Layer On')}"])
    px = skin_ui.SLOT_X[2] - 6
    srch, pics = search_skin.search_entries(f"sr{tag}", P, (745, 8, 212, 40), (skin_ui.SLOT_X[3] + 15, 316, 248, 40),
                                            "psq_none.png", img="psq")
    SEARCH_PICS.update(pics)
    srch.append(search_skin.no_match(f"sr{tag}", P, f"{px + 10} {52 + 56} 286 52"))
    for e in srch:
        add_vis(e, vis)
    return [lay], srch
GUARD = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
         "displayString '' name '' value 0")


def assign_panel(lists, tab, target_e, learn_e, choices):
    """2026-11-28 (user): the assign panel over LANE / LOCK, shown while Assign Open = On: as the ASSIGN sub-page
    without the slot choice (the ASSIGN button chose the slot), title "ASSIGN L2", X closes it."""
    import copy
    op = f"IndexedEnabling/1/2/{prm('Assign Open')}"
    bg = lists._img("aspanel_bg", 1280, 628, "", skin_ui.PANEL_C, (0, 0, 0))
    x_img = lists._img("close", 44, 44, "X", skin_ui.OFF_C, (0xe4, 0xe4, 0xe6), 24)
    x0, y0 = skin_ui.slot_xy(0)
    base = [button(f"asp_bg{tab}", prm("Assign Open"), bg, bg, 1, 2, "0 0 1280 628"),
            value_label(f"asp_title{tab}", prm("Assign Title"), f"{x0 + 15} {y0 + 4} 248 44", skin_ui.TITLE_PX, "ffb4b2a9"),
            skin_ui._label(f"asp_base{tab}", f"WithName[from 0]/{prm('Assign Title')}", "Name", f"{x0 + 15} {y0 + 52} 248 30", 22, "ffffffff",
                           "left verticallyCentred")]   # how the MATRIX rows reach a target, under the title (user 2026-12-18)
    add_vis(base[1], [f"IndexedEnabling/0/2/{prm('Search Open')}"])
    add_vis(base[2], [f"IndexedEnabling/0/2/{prm('Search Open')}"])   # user 2026-12-16: the keyboard's SEARCH heading takes its place
    out = lists._container(f"psq_aspanel_{tab}", base, "0 0 1280 628", [op], hide_qlink=True)
    lf, under = assign_lists(f"_{tab}", [op])
    out += under + [vise(xypad(f"asp_guard{tab}", GUARD, GUARD, "psq_none.png", "0 0 1280 628"), [op])] + lf
    out += lists.pad_list(f"asp_m{tab}", P["Mode"], choices["Mode"], 4, None, [op])
    for e, nm in ((target_e, "Target"), (learn_e, "Learn")):
        c = copy.deepcopy(e)
        c["componentData"]["name"] = f"asp_{nm}{tab}"
        out.append(vise(c, [op] + ([TGT_ON] if nm == "Target" else [])))   # user 2026-11-29: no Target on plugin tracks
    out += lists.step_control(f"asp_r{tab}", P["Sel Row"], P["Sel Row Prev"], P["Sel Row Next"], 13, "Row", [op])
    for pname, label, k in (("Populate", "POPULATE", 3), ("All Rows", "ALL ROWS", 7)):
        out += [vise(e, [op]) for e in lists.text_button(f"t{P[pname]}{tab}", P[pname], label, k)]
    lay, srch = search_layer(f"_{tab}", target_e, [op])
    out += lay
    hide_under_keyboard(out, skip=(f"asp_guard{tab}",))
    out += srch
    # 2026-11-28: X last, on top (the touch guard over the bar pieces covered it inside the panel layer)
    out.append(vise(button(f"asp_x{tab}", prm("Assign Open"), x_img, x_img, 0, 2, "1226 0 44 44"), [op]))
    return out


# ---- the MATRIX page (user 2026-12-17; common/matrix_skin.py) through an adapter: this script's own helpers have
# other signatures ----
MX_PICS, MX_DEFS = {}, {}


def mx_adapter(lists, panel_fn):
    import types
    import matrix_skin

    def pic(name, w, h, text_, bg, fg, size=24):
        MX_PICS[name] = (w, h, text_, bg, fg, size)
        return name
    def image_(nm, colour, rect, vis=None, img=""):
        return skin_ui._entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": (img or "Invalid")}, rect, vis)
    def name_label_(nm, text_, any_param, rect, px=34, colour="ffffffff", vis=None):
        return skin_ui._label(nm, f"WithName[{text_}]/{prm(any_param)}", "Name", rect, px, colour, "left verticallyCentred", vis)
    def value_label_(nm, param, rect, px=34, colour="ffffffff", just="left verticallyCentred", vis=None, handle=None):
        return skin_ui._label(nm, handle or prm(param), "Value", rect, px, colour, just, vis)
    matrix_skin.H = types.SimpleNamespace(MX_BASE="from 0", P=P, prm=prm, pic=pic, image=image_, name_label=name_label_, value_label=value_label_,
                                          seen=lambda: [], panel=lambda tag, head, lists_: panel_fn(), DEFS=MX_DEFS, OUT=OUT)
    return matrix_skin


def main():
    params = os.path.join(PROJECT, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("build/params.json is missing: build the plugin first")
    pj = json.load(open(params))
    choices = {}
    for e in (pj if isinstance(pj, list) else pj["params"]):
        P[e["name"]] = e["index"]
        choices[e["name"]] = e.get("choices") or []
    # 1.3: the host simulator lists choices that look like numbers as a float; the ratio list (src/perc_model.h)
    for nm in ("Ratio", "Lane Ratio"):
        choices[nm] = choices[nm] or RATIOS
    # Op 1-4 and PTN 1-4 show "-" while no hit is selected (12d), so the host simulator's dump finds no choices for
    # them: rebuild the lists as the plugin's constructor does (src/perc_model.h: opInfo in kOpOrder, ptnOf)
    model = open(os.path.join(PROJECT, "src", "perc_model.h")).read()
    enum = re.search(r"enum Op : int\s*\{(.*?)kNumOps", model, re.S).group(1)
    op_ids = [t.strip().split("=")[0].strip() for t in enum.split(",") if t.strip()]
    op_name = dict(zip(op_ids, re.findall(r'\{"([^"]*)", -?\d+, -?\d+, -?\d+, U_', model)))
    order = re.search(r"kOpOrder\[kNumOps\] = \{(.*?)\};", model, re.S).group(1)
    op_names = [op_name[t.strip()] for t in order.split(",") if t.strip()]
    ptn_names = ["always"] + [f"{a}:{b}" for b in range(2, 9) for a in range(1, b + 1)]
    for n in range(1, 5):
        choices[f"Op {n}"] = choices[f"Op {n}"] or op_names
        choices[f"PTN {n}"] = choices[f"PTN {n}"] or ptn_names
    ui = json.load(open(os.path.join(PROJECT, "ui.json")))
    global TGT_ON
    TGT_ON = f"IndexedEnabling/1/2/{prm('Target On')}"
    tmp = tempfile.mkdtemp()
    try:
        subprocess.run([sys.executable, os.path.join(SDK, "tools", "gen_ui.py"), "--params", params,
                        "--ui", os.path.join(PROJECT, "ui.json"), "--out", tmp,
                        "--kit-cache", os.path.join(PROJECT, "build"), "--quiet"], check=True)
        if os.path.isdir(OUT):
            shutil.rmtree(OUT)
        os.makedirs(OUT)
        tui = open(os.path.join(tmp, "TUI.json")).read()
        head, tabs, tail = skin_ui.split_tabs(tui)
        head = skin_ui.enlarge_kit(head)   # 1.2 text sizes of the generated faders and switches
        head = skin_ui.short_fader_definition(head, LOCK_FADER_W)
        lists = skin_ui.Lists(OUT, "psq", P["List Open"], N_LISTS)
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        # the generated Q-Link map of each page, by page name (generated Tab n = ui.json page n)
        qmap = {t["tabName"]: next(m["Q-Links"] for m in ql["Screen Mode Q-Links"]["map"] if m["Tab"] == ti + 1)
                for ti, t in enumerate(tabs)}
        def set_q(page, k, pidx):
            qmap[page][f"Q-Link {skin_ui.qlink_of_slot(k)}"] = pidx
        assign_src, panel_tabs = {}, []   # 2026-11-28: the ASSIGN controls the panel copies; the tabs that get it
        # list controls in the empty slots of the generated pages; their panels on top
        for t in tabs:
            name = t["tabName"]
            page = next(pg for pg in ui["pages"] if pg["name"] == name)
            slots = used_slots(page)
            tall = set()
            fields, panels = [], []
            for k, kind, pname in LISTS.get(name, []):
                pidx = P[pname]
                title, vis, cols = LIST_OPTS.get(pname, (None, [], None))
                vis = [handles(v) for v in vis] or None
                if kind in ("pads", "tallpads"):
                    fields += lists.pad_list(f"l{pidx}", pidx, choices[pname], k, title, vis, cols, tall=kind == "tallpads")
                    if kind == "tallpads":
                        tall.add(k)
                else:
                    fields += lists.popup_field(f"l{pidx}", pidx, LIST_IDS[pname], k, title, vis)
                    panels += lists.popup_panel(f"p{pidx}", pidx, choices[pname], LIST_IDS[pname], (title or pname).upper())
                set_q(name, k, pidx)
                slots.add(k)
            # 1.2: < value > step controls where percSeq limits the value (a fader handle would spring back)
            for k, pname, prev, nxt, title in STEPS.get(name, []):
                fields += lists.step_control(f"s{P[pname]}", P[pname], P[prev], P[nxt], k, title)
                set_q(name, k, P[pname])
                slots.add(k)
            gen_opts(t)
            if name == "LANE":
                t["componentDefinition"]["componentsData"][0:0] = lane_parts()
                set_q(name, 0, P["Lane Step"])    # 2026-11-24: drawing knobs; 2026-11-25: their controls left of the lane
                set_q(name, 4, P["Lane Value"])
                fields += lane_controls(lists)
                slots |= {0, 4}
                # 2026-11-28 (user): ASSIGN for the shown lane (only while L1-L4 is shown); Q-Link 12 scrolls the panel's PARAM
                # user 2026-11-28: half-height ASSIGN (amber while the shown lane has a target) and the target name under it
                x8, y8 = skin_ui.slot_xy(8)
                lon, loff = f"IndexedEnabling/1/2/{prm('Lane On')}", f"IndexedEnabling/0/2/{prm('Lane On')}"
                fields.append(vise(button("laneas", prm("Lane Assign"), "psq_lasgn_off.png", "psq_lasgn_off.png", 1, 1, f"{x8 + 15} {y8 + 4} 248 48"), [handles(NOT_VEL), loff]))
                fields.append(vise(button("laneasa", prm("Lane Assign"), "psq_lasgn_on.png", "psq_lasgn_on.png", 1, 1, f"{x8 + 15} {y8 + 4} 248 48"), [handles(NOT_VEL), lon]))
                fields.append(vise(value_label("lanename", prm("Lane Name"), f"{x8 + 15} {y8 + 56} 248 64", 28), [handles(NOT_VEL)]))
                for i in range(4):   # a thin amber line under each assigned lane pad
                    fields.append(vise(image(f"lanemark{i + 1}", "ffd9a64d", f"{LX + 74 * (i + 1)} 56 70 3"), [f"IndexedEnabling/1/2/{prm(f'Lane Mark {i + 1}')}"]))
                set_q(name, 7, P["Param Scroll"])
                set_q(name, 3, P["Param Page"])   # user 2026-12-12: MPC Q-Link 13 pages the panel's PARAM
                set_q(name, 8, P["Target"])   # 2026-11-29 (user): MPC Q-Link 3 drives the panel's Target
                set_q(name, 5, P["Layer"])    # user 2026-12-16: MPC Q-Link 6 drives the panel's LAYER
            if name == "LOCK":   # 2026-11-28 (user): ASSIGN right of each short Lock fader; Q-Link 8 scrolls the panel's PARAM
                lock_short(t)
                for k in range(8):
                    x, y = skin_ui.slot_xy([0, 4, 8, 12, 1, 5, 9, 13][k])
                    on = f"IndexedEnabling/1/2/{prm(f'Lock On {k + 1}')}"
                    off = f"IndexedEnabling/0/2/{prm(f'Lock On {k + 1}')}"
                    r = f"{x + 15 + LOCK_FADER_W + 8} {y + 52} 90 40"
                    # user 2026-11-28: amber while the lock has a target; its name under the fader (in the gap under the slot)
                    fields.append(vise(button(f"lockas{k + 1}", prm(f"Lock Assign {k + 1}"), "psq_asgn_off.png", "psq_asgn_off.png", 1, 1, r), [off]))
                    fields.append(vise(button(f"lockasa{k + 1}", prm(f"Lock Assign {k + 1}"), "psq_asgn_on.png", "psq_asgn_on.png", 1, 1, r), [on]))
                    fields.append(value_label(f"lockname{k + 1}", prm(f"Lock Name {k + 1}"), f"{x + 15} {y + 97} 248 34", 28))
                set_q(name, 11, P["Param Scroll"])
                set_q(name, 7, P["Param Page"])   # user 2026-12-12: MPC Q-Link 14 pages the panel's PARAM
                set_q(name, 10, P["Target"])   # 2026-11-29 (user): MPC Q-Link 11 drives the panel's Target
                set_q(name, 14, P["Layer"])    # user 2026-12-16: MPC Q-Link 12 (under TARGET's 11) drives the panel's LAYER
            if name == "ROW":
                fields += row_pads()
                slots |= {3, 7, 11, 15}
            if name == "ASSIGN":   # direct-params (user 2026-11-29): Track and Param as scrollable lists
                lf, under = assign_lists()
                fields += lf
                for i in range(2):   # user 2026-11-28: a thin amber line under an assigned REV / CC pad
                    fields.append(vise(image(f"opmark{i + 1}", "ffd9a64d", f"{38 + i * 127} 143 121 3"), [f"IndexedEnabling/1/2/{prm(f'Op Mark {i + 1}')}"]))
                assign_src.update({e["componentData"]["name"]: e for e in t["componentDefinition"]["componentsData"]})
                vise(assign_src["Target"], [TGT_ON])   # user 2026-11-29: Target hidden while the browsed track is a plugin track
                # the bar pieces under everything, and a fixed guard pad over them (marker pads are touchable)
                guard = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
                         "displayString '' name '' value 0")
                t["componentDefinition"]["componentsData"][0:0] = under + [xypad("as_guard", guard, guard, "psq_none.png", "0 0 1280 628")]
                fields += lists.text_button(f"t{P['Populate']}", P["Populate"], "POPULATE", 3)
                fields += lists.text_button(f"t{P['All Rows']}", P["All Rows"], "ALL ROWS", 7)
                assign_lay, assign_srch = search_layer("", assign_src["Target"])   # user 2026-12-16
                fields += assign_lay
                set_q(name, 9, P["Layer"])   # user 2026-12-16: MPC Q-Link 7 (right of TARGET's 3)
                set_q(name, 1, P["Track Scroll"])   # 2026-11-28 (user): Q-Links scroll, only a touch selects
                set_q(name, 2, P["Param Scroll"])
                set_q(name, 6, P["Param Page"])   # user 2026-12-12: MPC Q-Link 10 pages PARAM
                slots |= {1, 2, 5, 6, 9, 10, 13, 14}
            if name == "SETUP":   # (user 2026-12-15: COPY, PASTE, CLEAR moved to the BITS page; slots 4, 8, 12 stay empty)
                x, y = skin_ui.slot_xy(3)   # LAST PAD under the Pad 1 Note fader (moved from the SEQ header)
                fields.append(name_label("lastpad_n", named("LAST PAD", "Last Note"), f"{x + 15} {y + 90} 110 18", 20, "ffb8b8bc"))
                fields.append(value_label("lastpad_v", prm("Last Note"), f"{x + 125} {y + 90} 60 18", 20))
            if name == "HIT":   # 2026-11-24: Delete as a text button (one touch; no Q-Link, a knob must not delete)
                fields += lists.text_button(f"t{P['Delete']}", P["Delete"], "DELETE", 7)
            if name == "CHANCE":   # 2026-11-24: header strip; the controls and frames move down under it (not the list panels)
                skin_ui.add_to_tab(t, fields)
                skin_ui.shift_tab(t, CHANCE_SHIFT)
                skin_ui.add_to_tab(t, chance_header(lists) + panels)
            elif name == "ROW":   # 2026-11-25 (user): header over column 2; the controls move down under it, as on CHANCE
                skin_ui.add_to_tab(t, fields)
                skin_ui.shift_tab(t, CHANCE_SHIFT)
                x, _ = skin_ui.slot_xy(1)
                skin_ui.add_to_tab(t, [name_label("row_ophdr", named("CC OP", "CC Rest"), f"{x} {HDR_Y} {skin_ui.SLOT_W} {HDR_H}",
                                                  24, "ffb8b8bc")] + panels)
            else:
                skin_ui.add_to_tab(t, fields + panels)
            if name == "ASSIGN":   # user 2026-12-16: the controls under the keyboard hide while it is open; the search on top
                hide_under_keyboard(t["componentDefinition"]["componentsData"], skip=("as_guard",))
                skin_ui.add_to_tab(t, assign_srch)
            if name in ("LANE", "LOCK"):
                panel_tabs.append(t)
            if name == "CHANCE":
                top = HDR_H + 1
                t["qlinkBoundsData"] = [f"{skin_ui.SLOT_X[c] - 10} {top} {skin_ui.SLOT_W + 20} {627 - top}" for c in range(4)]
            elif name == "LANE":   # frames start under the red playhead line (it runs just under the lane)
                t["qlinkBoundsData"] = qlink_bounds(slots, tall, top_min=VY + VH + 2 + LNPLAYH + 2)
                t["qlinkBoundsData"][0] = qlink_bounds({0, 4, 8, 12})[0]   # 2026-11-25: column 1 is left of the lane
            else:
                t["qlinkBoundsData"] = qlink_bounds(slots, tall)
            if name == "ROW":   # column 4 holds the row pads: frame them (room for the Q badge on top)
                x0, y0 = skin_ui.SLOT_X[3] + 4, skin_ui.SLOT_Y[0]
                w, h = 4 * MPADW + 3 * MGAP, 4 * MPADH + 3 * MGAP
                t["qlinkBoundsData"][-1] = f"{x0 - 10} {y0 - skin_ui.QFRAME_TOP} {w + 20} {h + 10 + skin_ui.QFRAME_TOP}"
                # 2026-11-25: every frame moves down with the controls and starts under the header
                fr = []
                for b in t["qlinkBoundsData"]:
                    bx, by, bw, bh = (float(v) for v in b.split())
                    top = max(HDR_H + 1, by + CHANCE_SHIFT)
                    fr.append(f"{bx:g} {top:g} {bw:g} {min(627, by + bh + CHANCE_SHIFT) - top:g}")
                t["qlinkBoundsData"] = fr
        # 2026-11-28 (user): the assign panel on top of LANE and LOCK (after the loop: it copies the ASSIGN controls)
        for pt in panel_tabs:
            skin_ui.add_to_tab(pt, assign_panel(lists, pt["tabName"], assign_src["Target"], assign_src["Learn"], choices))
        # MATRIX (user 2026-12-17): the MPC's Mod Matrix page; its TARGET panel is the assign panel
        mxs = mx_adapter(lists, lambda: assign_panel(lists, "MATRIX", assign_src["Target"], assign_src["Learn"], choices))
        mtab = {"version": 1, "tabName": "MATRIX", "fnKeyIndex": 0, "fnKeySubIndex": 0,
                "componentDefinition": {"version": 2, "actions": [], "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": BG, "image": ""},
                                        "unfocussed": {"version": 1, "colour": BG, "image": ""}}, "ignoreMousePresses": False,
                                        "disableCoarseDataWheel": True, "componentsData": []}, "qlinkBoundsData": []}
        mxs.matrix_page(head, mtab, lists)
        for n, d in MX_DEFS.items():
            lists.defs.append((n, d))
        qmap["MATRIX"] = {f"Q-Link {n}": -1 for n in range(1, 17)}
        for r in range(4):   # row r -> SOURCE, AMT, TARGET, VIA AMT (as the MPC), top row = Q-Links 13-16
            for c, f in enumerate(("Source", "Amt", "Target", "Via Amt")):
                qmap["MATRIX"][f"Q-Link {13 - 4 * r + c}"] = int(mxs.mxp(f"Mx{r + 1} {f}").split()[1])
        by_name = {t["tabName"]: t for t in tabs}
        by_name["MATRIX"] = mtab
        by_name["SEQ"] = seq_tab(lists)
        by_name["POOL"] = pool_tab(0)
        by_name["BITS"] = bits_skin.bits_tab("psq", P, BIT_NAMES, 0, 1)   # user 2026-12-15: SEQ key, second page
        qmap["BITS"] = bits_skin.bits_qlinks(P, BIT_NAMES)
        seq_q = {f"Q-Link {n}": -1 for n in range(1, 17)}
        # one bank per column, top to bottom = Q-Link 13, 9, 5, 1 (column 1), 14, 10, 6, 2 (column 2) ...
        for b, (title, names) in enumerate(BANKS):
            for k, nm in enumerate(names):
                seq_q[f"Q-Link {13 + b - 4 * k}"] = P[nm]
        qmap["SEQ"] = seq_q
        # POOL: Q-Link n = row n (the knob grid and the pad grid have the same layout)
        qmap["POOL"] = {f"Q-Link {n}": P[f"Row {n}"] for n in range(1, 17)}
        order = TAB_ORDER if SUBTABS else [n for e in TAB_ORDER for n in (e if isinstance(e, tuple) else (e,))]
        final, qentries = [], []
        for key, e in enumerate(order):
            for sub, nm in enumerate(e if isinstance(e, tuple) else (e,)):
                t = by_name.pop(nm)
                t["fnKeyIndex"], t["fnKeySubIndex"] = key, sub
                final.append(t)
                qentries.append({"Tab": key + 1, "SubTab": sub + 1, "Bank Direction": "RowTopDown" if nm == "MATRIX" else "Column",
                                 "Q-Links": qmap[nm]})
        assert not by_name, f"pages missing from TAB_ORDER: {list(by_name)}"
        ql["Screen Mode Q-Links"]["map"] = qentries
        prog = {f"Q-Link {n}": -1 for n in range(1, 17)}
        for col, names in enumerate(PROGRAM_COLUMNS):
            for r, nm in enumerate(names):
                prog[f"Q-Link {13 + col - 4 * r}"] = P[nm]
        ql["Program Mode Q-Links"] = prog
        tui = skin_ui.add_definitions(head, lists) + json.dumps(final, indent=4) + tail
        # Sel Row steps through 16 rows (the row pads are a 16-button radio group)
        rs = '"replacementStrings": ['
        assert rs in tui, "no replacementStrings in the generated TUI.json"
        tui = tui.replace(rs, rs + "\n" + json.dumps({"key": prm("Sel Row"), "value": [str(i) for i in range(1, ROWS + 1)]}) + ",", 1)
        # MATRIX: one value per wheel detent, as the MPC's matrix (the source names as src/PercSeq.cpp mxSrcName)
        slots = ["L1", "L2", "L3", "L4"] + [f"Lock {i}" for i in range(1, 9)] + ["REV", "CC"]
        srcs = ["None"] + [f"All {x}" for x in slots] + [f"R{r} {x}" for r in range(1, 17) for x in slots]
        shps = ["Linear", "Square", "Cubic", "Inv Square", "Inv Cubic", "Square Root", "Cube Root", "Sine", "Double Sine",
                "Quantize 0025", "Quantize 0050", "Quantize 0075", "Quantize 2550", "Quantize 5075"]
        mrs = [{"key": prm("Mx Page"), "value": [str(i) for i in range(1, 9)]}]
        for r in range(1, 5):
            mrs += [{"key": mxs.mxp(f"Mx{r} Source"), "value": srcs}, {"key": mxs.mxp(f"Mx{r} Via"), "value": srcs},
                    {"key": mxs.mxp(f"Mx{r} Shaper"), "value": shps}, {"key": mxs.mxp(f"Mx{r} Amt"), "value": [str(i) for i in range(-100, 101)]}]
            mrs += [{"key": mxs.mxp(f"Mx{r} {f}"), "value": [str(i) for i in range(0, 101)]} for f in ("Min", "Max", "Via Amt", "Shp Amt")]
        tui = tui.replace(rs, rs + "\n" + ",\n".join(json.dumps(r) for r in mrs) + ",", 1)
        tui = fine_by_default(tui)
        # the ROW page shows "Sel Row" as "Row" (the generated pages are the only place with this remap)
        # (2026-11-22: the SEQ panel's Sel Row cell binds it too; rename only inside the ROW tab)
        sel = f'"DisableCoarseIncrement/Parameter {P["Sel Row"]}"'
        r0 = tui.index('"tabName": "ROW"')
        r1 = tui.find('"tabName": ', r0 + 10)
        r1 = len(tui) if r1 < 0 else r1
        assert tui[r0:r1].count(sel) == 1, tui[r0:r1].count(sel)
        tui = tui[:r0] + tui[r0:r1].replace(sel, f'"DisableCoarseIncrement/WithName[Row]/Parameter {P["Sel Row"]}"') + tui[r1:]
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(tui)
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        for n in os.listdir(tmp):
            if n.lower().endswith(".png"):
                shutil.copy(os.path.join(tmp, n), OUT)
        pictures()
        bits_skin.bits_pictures(OUT, "psq")
        for n, a in MX_PICS.items():
            skin_ui.text_png(os.path.join(OUT, n), *a)
        mxs.mx_pictures()
        lists.write_images()
        search_skin.write_pictures(OUT, SEARCH_PICS, skin_ui.text_png)   # user 2026-12-16
        print(f"skin written to {OUT}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
