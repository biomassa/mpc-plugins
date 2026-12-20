#!/usr/bin/env python3
"""Make the hand-written skin of tempoDrift in skins/.

The knobs come from ui.json through the SDK generator (tools/gen_ui.py); this script adds the rest: the MODE switch and
the tempo text on every page, the timeline (columns, markers, touch pads, playhead, labels), the pads and buttons, the
SHAPE pop-up, the DRIFT preview, the wide MACRO fader and the SETUP status line. Layouts as approved by the user
(notes/mpc-plugins/mockups/tempodrift). Parameter indices come from build/params.json. Geometry must match
src/td_control.inc and src/td_params.h.

Run from the SDK root after a build, then build again:

    python3 tools/build.py plugins/tempoDrift
    python3 plugins/tempoDrift/skin/make_skin.py
    python3 tools/build.py plugins/tempoDrift
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "common"))
import skin_ui   # noqa: E402
from skin_ui import _entry, _label, _button, xypad, slot_xy, text_png   # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
SDK = os.path.dirname(os.path.dirname(PROJECT))
OUT = os.path.join(PROJECT, "skins")

# ---- geometry (src/td_control.inc kTW / kTH / kPadM, src/td_params.h) ----
TX, TY, TW, TH, PADM = 70, 58, 1190, 374, 16   # TY, TH: under the 40 px header (user 2026-12-13), as kTH
COLS, COLW, LEVELS = 238, 5, 96
DCOLS, DCOLW, DLEVELS, DX, DY, DH = 121, 10, 41, 37, 360, 220
MARKS, HANDLE, SELH = 32, 24, 34
HDR_H = 40   # the header buttons (user 2026-12-13: 40 px, as driftLoop's MSEG pages)
AMBER, CYAN, GREYB, DARK, LIGHT, GREY = (0xd9, 0xa6, 0x4d), (0x4d, 0xc3, 0xd9), (0x3a, 0x3a, 0x3c), (0x1e, 0x1d, 0x1e), (0xe4, 0xe4, 0xe6), (0x8a, 0x8a, 0x8c)
CANVAS, FIELD = "ff141414", "ff2e2d33"
GUARD = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
         "displayString '' name '' value 0")
FIXED_Y = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0.5 "
           "displayString '' name '' value 0.5")
MODES = ["OFF", "MARKS", "CURVE", "DRIFT", "MACRO"]   # OFF first (user 2026-12-12)
P = {}
PICS = {}   # file -> (w, h, text, bg, fg, size)


def prm(name):
    return f"Parameter {P[name]}"


def pic(name, w, h, text, bg, fg, size=24):
    PICS[name] = (w, h, text, bg, fg, size)
    return name


def image(nm, colour, rect, vis=None, img=""):
    return _entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": (img or "Invalid")}, rect, vis)


def strip(nm, img, frames, handle, rect, vis=None):
    return _entry(nm, "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": img, "numFrames": frames,
                                "handleName": handle}, rect, vis)


def name_label(nm, text, any_param, rect, px=34, colour="ffffffff", just="left verticallyCentred", vis=None):
    """A fixed text (Text labels do not draw on the G2: a Name label with WithName)."""
    return _label(nm, f"WithName[{text}]/{prm(any_param)}", "Name", rect, px, colour, just, vis)


def value_label(nm, param, rect, px=34, colour="ffffffff", just="left verticallyCentred", vis=None, handle=None):
    return _label(nm, handle or prm(param), "Value", rect, px, colour, just, vis)


def toggle(nm, param, text, rect, size=22):
    x, y, w, h = (int(v) for v in rect.split())
    on = pic(f"td_{nm}_on.png", w, h, text, AMBER, DARK, size)
    off = pic(f"td_{nm}_off.png", w, h, text, GREYB, LIGHT, size)
    return _button(nm, prm(param), on, off, 1, 1, rect)


def header(tag):
    """MODE switch (4 segments) and the MPC tempo, the same on every page (mock-ups)."""
    out = []
    for i, m in enumerate(MODES):
        on = pic(f"td_mode{i}_on.png", 100, HDR_H, m, AMBER, DARK, 22)
        off = pic(f"td_mode{i}_off.png", 100, HDR_H, m, GREYB, LIGHT, 22)
        out.append(_button(f"{tag}mode{i}", prm("Mode"), on, off, i, len(MODES), f"{20 + i * 104} 0 100 {HDR_H}"))
    # LEARN TEMPO (RELATIVE only; user 2026-12-12): takes the MPC sequence's tempo as its BASE while stopped; touched
    # while playing it shows STOP FIRST in red for 1.5 s
    rel_on = f"IndexedEnabling/1/2/{prm('Relative')}"
    learn = pic("td_learn.png", 190, HDR_H, "LEARN TEMPO", GREYB, LIGHT, 22)
    stop = pic("td_learn_stop.png", 190, HDR_H, "STOP FIRST", (0xd9, 0x4d, 0x4d), DARK, 22)
    out.append(_button(f"{tag}learn", prm("Learn Tempo"), learn, learn, 1, 1, f"556 0 190 {HDR_H}",
                       [rel_on, f"IndexedEnabling/0/2/{prm('Learn State')}"]))
    out.append(_button(f"{tag}learnx", prm("Learn Tempo"), stop, stop, 1, 1, f"556 0 190 {HDR_H}",
                       [rel_on, f"IndexedEnabling/1/2/{prm('Learn State')}"]))
    # the MPC tempo; RELATIVE: "SEQ 3 BASE 120.00 · NOW 132.00" (wider field for the longer text)
    out.append(value_label(f"{tag}tempo", "Tempo Text", "760 0 500 40", 30, just="right verticallyCentred"))
    return out


def timeline(tag, cols_param, lo_param, strip_img, markers):
    """The timeline: canvas, BPM lines and labels, bar numbers, columns, (marks: markers + ring + BPM text),
    playhead strip, touch guard and touch pad (as driftMod's envelope canvas)."""
    c = [image(f"{tag}bg", CANVAS, f"{TX} {TY} {TW} {TH}")]
    # per column: the line from the bottom up to the span top, a canvas mask up to the span bottom, the grid line
    # (round 14: connects jumps and steep parts; the grid and the BPM lines are drawn over it)
    # review C-2 audit (user 2026-12-19): the three strips per column hide while a finger is on the timeline (T Drag)
    drag = [f"IndexedEnabling/0/2/{prm('T Drag')}"]
    for col in range(COLS):
        r = f"{TX + col * COLW} {TY} {COLW} {TH}"
        c.append(strip(f"{tag}c{col}", strip_img, 2 * (LEVELS + 1), f"Parameter {P[cols_param] + col}", r, drag))
        c.append(strip(f"{tag}l{col}", "td_lo.png", LEVELS + 1, f"Parameter {P[lo_param] + col}", r, drag))
        c.append(strip(f"{tag}g{col}", "td_grid.png", 4, f"Parameter {P['GR 0'] + col}", r, drag))
    for k in range(5):
        y = TY + round(TH * k / 4)
        c.append(image(f"{tag}h{k}", "ff28282a", f"{TX} {min(y, TY + TH - 1)} {TW} 1"))
        c.append(value_label(f"{tag}ax{k}", None, f"0 {y - 14} {TX - 8} 28", 20, "ffffffff", "right verticallyCentred",
                             handle=f"Parameter {P['Axis 1'] + k}"))
    length = prm("Length")
    for n in range(1, 17):          # bar numbers for LENGTH n (one set per length)
        vis = [f"IndexedEnabling/{n - 1}/16/{length}"]
        for b in range(n):
            x = TX + round(TW * b / n) + 6
            c.append(name_label(f"{tag}bar{n}_{b}", str(b + 1), "Length", f"{x} {TY + 2} 40 24", 20, "ffffffff", vis=vis))
    if markers:
        cnt = prm("Marks")
        for k in range(MARKS):   # the dot shows the mark's SHAPE (round 14): one marker per shape, shown by MS k
            for sh in range(4):
                c.append(xypad(f"{tag}mk{k}_{sh}", f"Parameter {P['MX0'] + k}", f"Parameter {P['MY0'] + k}", f"td_mk{sh}.png",
                               f"{TX - HANDLE // 2} {TY - HANDLE // 2} {TW + HANDLE} {TH + HANDLE}",
                               [f"RangedEnabling/{k + 1}/32/33/{cnt}", f"IndexedEnabling/{sh}/4/Parameter {P['MS0'] + k}"]))
        c.append(xypad(f"{tag}sel", prm("Sel X"), prm("Sel Y"), "td_sel.png",
                       f"{TX - SELH // 2} {TY - SELH // 2} {TW + SELH} {TH + SELH}", [f"NonZero/{prm('Sel Mark')}"]))
        c.append(value_label(f"{tag}seltxt", "Sel Text", f"{TX + TW - 210} {TY + 2} 200 30", 24, just="right verticallyCentred"))
    c.append(image(f"{tag}phbg", FIELD, f"{TX} {TY + TH + 6} {TW} 16"))
    c.append(xypad(f"{tag}head", prm("Head"), FIXED_Y, "td_head.png", f"{TX - 2} {TY + TH + 6} {TW + 4} 16"))
    touch = ("Marks Touch X", "Marks Touch Y") if markers else ("Curve Touch X", "Curve Touch Y")
    c.append(xypad(f"{tag}guard", GUARD, GUARD, "td_none.png", f"0 {TY - 12} 1280 {TH + 24}"))
    c.append(xypad(f"{tag}touch", f"ResetOnGestureEnd/{prm(touch[0])}", f"ResetOnGestureEnd/{prm(touch[1])}", "td_none.png",
                   f"{TX - PADM} {TY - PADM} {TW + 2 * PADM} {TH + 2 * PADM}"))
    return c


def drift_preview():
    c = [image("dpbg", CANVAS, f"{DX} {DY} {DCOLS * DCOLW} {DH}")]
    for j in range(DCOLS):
        c.append(strip(f"dpc{j}", "td_dcol.png", DLEVELS + 1, f"Parameter {P['DC 0'] + j}", f"{DX + j * DCOLW} {DY} {DCOLW} {DH}"))
    return c


def macro_fader():
    """MACRO: one full-width fader (a horizontal-drag film-strip knob), name and value above it."""
    x0, y0 = slot_xy(0)
    w = 1218
    return [name_label("mcname", "MACRO", "Macro", f"{x0 + 15} {y0 + 4} 300 44"),
            value_label("mcval", "Macro", f"{x0 + 15} {y0 + 4} {w - 30} 44", 38, just="right verticallyCentred"),
            _entry("mcfader", "Knob", {"version": 3, "knobType": "FilmStrip", "filmStrip": "td_macro.png", "numFrames": 101,
                                       "invert": False, "dragOrientation": "Horizontal", "handleName": prm("Macro")},
                   f"{x0 + 15} {y0 + 56} {w - 30} 30")]


def shift_entries(entries, dy):
    for e in entries:
        x, y, w, h = e["bounds"]["bounds"].split()
        e["bounds"]["bounds"] = f"{x} {float(y) + dy:g} {w} {h}"
    return entries


DEFS = {}


def block(head, key):
    """A localComponentDefinition of the generated TUI.json text (no duplicate keys inside) as an object."""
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
                break
        elif ch == '"':
            j += 1
            while head[j] != '"':
                j += 2 if head[j] == "\\" else 1
        j += 1
    return json.loads(head[start:j + 1])["value"]


def entry_of(tab, param):
    for e in tab["componentDefinition"]["componentsData"]:
        for m in e.get("handle remapping", {}).get("map", []):
            if m["value"] == prm(param):
                return e
    raise KeyError(param)


def rename(tab, param, text):
    """A generated control's name shown as text (the value is unchanged; ui-reference 7.2 WithName)."""
    e = entry_of(tab, param)
    for m in e["handle remapping"]["map"]:
        if m["value"] == prm(param):
            m["value"] = f"WithName[{text}]/{prm(param)}"


def mode_names(head, tab, param, abs_text, rel_text, comp="knobUni"):
    """A knob whose name depends on VALUES (user 2026-12-12): the kit knob without its name, and two names shown by mode
    (geometry as driftMod's dynamic_name)."""
    if comp + "NoName" not in DEFS:
        d = block(head, comp)
        d["componentsData"] = [e for e in d["componentsData"] if e["componentData"]["name"] != "name"]
        DEFS[comp + "NoName"] = d
    e = entry_of(tab, param)
    e["componentData"]["type"] = comp + "NoName"
    sx, sy = (float(v) for v in e["bounds"]["bounds"].split()[:2])
    rect = f"{sx + 110:g} {sy + 12:g} 156 36"
    return [name_label(f"mn{P[param]}a", abs_text, param, rect, 26, vis=[f"IndexedEnabling/0/2/{prm('Relative')}"]),
            name_label(f"mn{P[param]}r", rel_text, param, rect, 26, vis=[f"IndexedEnabling/1/2/{prm('Relative')}"])]


def seen():
    # review TD-7 (user 2026-12-19): no dim layer in OFF: a layer over the page takes every touch (measured), and editing in
    # OFF is wanted; OFF shows in the header's MODE buttons only
    return [value_label("seen", "Seen", "1200 616 30 12", 12, "00000000")]


def pictures():
    for n, a in PICS.items():
        text_png(os.path.join(OUT, n), *a)
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(OUT, "td_none.png"))
    # mark dots with a tiny drawing of the SHAPE inside (round 14): JUMP step, LIN slash, EXP slow rise, LOG fast rise
    for sh in range(4):
        big = 4 * HANDLE
        im = Image.new("RGBA", (big, big), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        d.ellipse([6, 6, big - 7, big - 7], fill=DARK + (255,), outline=AMBER + (255,), width=12)
        x0, x1, y0, y1 = 0.30 * big, 0.70 * big, 0.68 * big, 0.32 * big
        if sh == 0:
            pts = [(x0, y0), ((x0 + x1) / 2, y0), ((x0 + x1) / 2, y1), (x1, y1)]
        elif sh == 1:
            pts = [(x0, y0), (x1, y1)]
        else:
            pts = []
            for i in range(17):
                f = i / 16
                g = f ** 3 if sh == 2 else 1 - (1 - f) ** 3
                pts.append((x0 + (x1 - x0) * f, y0 + (y1 - y0) * g))
        d.line(pts, fill=LIGHT + (255,), width=9, joint="curve")
        im.resize((HANDLE, HANDLE), Image.LANCZOS).save(os.path.join(OUT, f"td_mk{sh}.png"))
    im = Image.new("RGBA", (SELH, SELH), (0, 0, 0, 0))
    ImageDraw.Draw(im).ellipse([2, 2, SELH - 3, SELH - 3], outline=(255, 255, 255, 255), width=4)
    im.save(os.path.join(OUT, "td_sel.png"))
    Image.new("RGBA", (4, 16), (255, 255, 255, 255)).save(os.path.join(OUT, "td_head.png"))
    # timeline columns (round 14). "hi" strip: frame = lit * (LEVELS + 1) + level: the line colour (white when lit) from
    # the level's dot top down to the bottom; level LEVELS = empty. "lo" strip: the canvas colour from just below the
    # level's dot down to the bottom (LEVELS = none). Together they leave the span between two levels: a line only.
    def yv(lv):
        return TH - 3 - round(lv / (LEVELS - 1) * (TH - 6))
    canvas = (0x14, 0x14, 0x14)
    for name, colour in (("td_mcol.png", AMBER), ("td_ccol.png", CYAN)):
        st = Image.new("RGBA", (COLW, TH * 2 * (LEVELS + 1)), (0, 0, 0, 0))
        d = ImageDraw.Draw(st)
        for lit in range(2):
            for lv in range(LEVELS):
                top = (lit * (LEVELS + 1) + lv) * TH
                d.rectangle([0, top + yv(lv) - 2, COLW - 1, top + TH - 1], fill=((255, 255, 255) if lit else colour) + (255,))
        st.save(os.path.join(OUT, name))
    st = Image.new("RGBA", (COLW, TH * (LEVELS + 1)), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for lv in range(LEVELS):
        top = lv * TH
        if yv(lv) + 2 <= TH - 1:
            d.rectangle([0, top + yv(lv) + 2, COLW - 1, top + TH - 1], fill=canvas + (255,))
    st.save(os.path.join(OUT, "td_lo.png"))
    # grid: 0 none, 1 a 1/16 line (faint), 2 a beat line (dim), 3 a bar line (bright, 2 px)
    grid_c = [None, (0x24, 0x24, 0x26), (0x3a, 0x3a, 0x3c), (0x8a, 0x8a, 0x8c)]
    st = Image.new("RGBA", (COLW, TH * 4), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for g in range(1, 4):
        d.rectangle([0, g * TH, 0 if g < 3 else 1, g * TH + TH - 1], fill=grid_c[g] + (255,))
    st.save(os.path.join(OUT, "td_grid.png"))
    # DRIFT preview: frames 0..40 a dot at the level (bottom = -1, top = +1), 41 = empty; cyan
    st = Image.new("RGBA", (DCOLW, DH * (DLEVELS + 1)), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for lv in range(DLEVELS):
        top = lv * DH
        yv = top + DH - 4 - round(lv / (DLEVELS - 1) * (DH - 8))
        d.rectangle([0, yv - 2, DCOLW - 1, yv + 1], fill=CYAN + (255,))
    st.save(os.path.join(OUT, "td_dcol.png"))
    # MACRO fader: 101 frames, a grey track filled amber from the left
    w, h = 1188, 30
    st = Image.new("RGBA", (w, h * 101), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for f in range(101):
        top = f * h
        d.rectangle([0, top + 3, w - 1, top + h - 4], fill=GREYB + (255,))
        if f:
            d.rectangle([0, top + 3, round((w - 1) * f / 100), top + h - 4], fill=AMBER + (255,))
    st.save(os.path.join(OUT, "td_macro.png"))


def main():
    params = os.path.join(PROJECT, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("build/params.json is missing: build the plugin first")
    choices = {}
    for p in json.load(open(params))["params"]:
        P[p["name"]] = p["index"]
        choices[p["name"]] = p.get("choices") or []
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
        lists = skin_ui.Lists(OUT, "td", P["List Open"], 2)
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        qmap = {m["Tab"]: m["Q-Links"] for m in ql["Screen Mode Q-Links"]["map"]}

        def q(tab_no, k, name):
            qmap[tab_no][f"Q-Link {skin_ui.qlink_of_slot(k)}"] = P[name]

        marks, curve, drift, macro, setup = tabs
        TOP = 15   # the pages with knob rows at the top: below the MODE header (mock-ups: first row at y 60)
        for t in (drift, macro, setup):
            skin_ui.shift_tab(t, TOP)
        offon = ["OFF", "ON"]
        # mirrored knobs keep the names of the values they show (user 2026-12-12)
        rename(drift, "Centre M", "Centre"); rename(drift, "Depth M", "Depth")
        rename(macro, "Low M", "Low"); rename(macro, "High M", "High")
        rename(setup, "View Low M", "View Low"); rename(setup, "View High M", "View High")
        # ---- MARKS ----
        x = header("m") + timeline("m", "MC 0", "ML 0", "td_mcol.png", True)
        x += mode_names(head, marks, "Mark BPM", "Mark BPM", "Mark %")
        x += lists.pad_list("mshape", P["Mark Shape"], ["JUMP", "LIN", "EXP", "LOG"], 13, title="SHAPE")
        sx, sy = slot_xy(15)
        x += [value_label("mcount", "Mark Count", f"{sx + 15} {sy + 4} 248 44", 34, "ffffffff"),
              toggle("mdel", "Delete", "DELETE", f"{sx + 15} {sy + 52} 120 44"),
              toggle("mclr", "Clear", "CLEAR", f"{sx + 143} {sy + 52} 120 44")]
        x += seen()
        skin_ui.add_to_tab(marks, x)
        q(1, 13, "Mark Shape")
        # ---- CURVE ----
        x = header("c") + timeline("c", "CC 0", "CL 0", "td_ccol.png", False)
        x += mode_names(head, curve, "Fill M", "Fill BPM", "Fill %")
        x += lists.pad_list("cdraw", P["Draw"], ["DRAW", "ERASE"], 12, title="DRAW")
        sx, sy = slot_xy(14)
        x += [toggle("cfill", "Fill", "FILL", f"{sx + 15} {sy + 52} 120 44"),
              toggle("cclr", "Curve Clear", "CLEAR", f"{sx + 143} {sy + 52} 120 44")]
        x += seen()
        skin_ui.add_to_tab(curve, x)
        q(2, 12, "Draw")
        # ---- DRIFT ----
        x = header("d")
        y = len(x)
        x += lists.popup_field("dshape", P["Shape"], 1, 2, title="SHAPE")
        x += lists.pad_list("dsync", P["Sync"], offon, 4, title="SYNC")
        x += lists.pad_list("drestart", P["Restart"], offon, 7, title="RESTART")
        shift_entries(x[y:], TOP)
        x += drift_preview()
        x += lists.popup_panel("dshapep", P["Shape"], choices["Shape"], 1, "SHAPE")
        x += seen()
        skin_ui.add_to_tab(drift, x)
        q(3, 2, "Shape"); q(3, 4, "Sync"); q(3, 7, "Restart")
        # ---- MACRO ----
        sx, sy = slot_xy(7)
        x = header("a") + shift_entries(macro_fader() + [name_label("atgtn", "TARGET", "Target", f"{sx + 15} {sy + 4} 248 44"),
                                                       value_label("atgt", "Target", f"{sx + 15} {sy + 52} 248 50", 38)], TOP)
        x += seen()
        skin_ui.add_to_tab(macro, x)
        q(4, 0, "Macro")
        q(5, 4, "Relative M")
        # ---- SETUP ----
        x = header("s")
        # VALUES: ABSOLUTE / RELATIVE (user 2026-12-12) in row 2; the status line moves to row 3
        y0 = len(x)
        x += lists.pad_list("svalues", P["Relative M"], ["ABSOLUTE", "RELATIVE"], 4, title="VALUES")
        shift_entries(x[y0:], TOP)
        _, sy = slot_xy(8)
        x += [image("sstbg", FIELD, f"37 {sy + 10} 1210 60"),
              value_label("sstatus", "Status", f"57 {sy + 10} 1170 60", 28)]
        x += seen()
        skin_ui.add_to_tab(setup, x)
        # Q-Link frames: one full-width rectangle per used bank row
        row = [f"13 {y - 10} 1258 127" for y in skin_ui.SLOT_Y]
        low = [f"13 {y + TOP - 10} 1258 127" for y in skin_ui.SLOT_Y]
        marks["qlinkBoundsData"] = [f"13 {skin_ui.SLOT_Y[3] - 10} 1243 127"]
        curve["qlinkBoundsData"] = [row[3]]
        drift["qlinkBoundsData"] = low[:2]
        y0 = skin_ui.SLOT_Y[0] + TOP
        macro["qlinkBoundsData"] = [f"28 {y0 - 6} 1218 102", f"13 {skin_ui.SLOT_Y[1] + TOP - 10} 1243 127"]
        setup["qlinkBoundsData"] = [low[0], f"13 {skin_ui.SLOT_Y[1] + TOP - 10} 298 127"]   # row 2: the VALUES cell only
        for n, t in enumerate(tabs):
            t["fnKeyIndex"], t["fnKeySubIndex"] = n, 0
        rs = [{"key": prm("Mode"), "value": MODES},
              {"key": prm("Mark Shape"), "value": ["JUMP", "LIN", "EXP", "LOG"]},
              {"key": prm("Draw"), "value": ["DRAW", "ERASE"]},
              {"key": prm("Shape"), "value": choices["Shape"]},
              {"key": prm("Snap"), "value": choices["Snap"]},
              {"key": prm("Relative M"), "value": ["ABSOLUTE", "RELATIVE"]},
              {"key": prm("Length"), "value": [f"{n} bar" if n == 1 else f"{n} bars" for n in range(1, 17)]}]
        rs += [{"key": prm(n), "value": ["Off", "On"]} for n in ("Sync", "Restart", "Delete", "Clear", "Fill", "Curve Clear")]
        key3 = '"replacementStrings": ['
        body = ",\n".join(json.dumps(r) for r in rs)
        if '"replacementStrings": []' in head:
            head = head.replace('"replacementStrings": []', '"replacementStrings": [\n' + body + "]", 1)
        elif key3 in head:
            head = head.replace(key3, key3 + "\n" + body + ",", 1)
        else:
            head = head.replace('"info": {', '"replacementStrings": [' + body + "],\n" + '"info": {', 1)
        head = skin_ui.add_definitions(head, lists)
        if DEFS:
            key2 = '"localComponentDefinitions": ['
            head = head.replace(key2, key2 + "\n" + ",\n".join(json.dumps({"key": n, "value": d}) for n, d in DEFS.items()) + ",", 1)
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(head + "[\n" + ",\n".join(json.dumps(t, indent=1) for t in tabs) + "\n]" + tail)
        for m in ql["Screen Mode Q-Links"]["map"]:
            m["Q-Links"] = qmap[m["Tab"]]
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        for n in os.listdir(tmp):
            if n.lower().endswith(".png"):
                shutil.copy(os.path.join(tmp, n), OUT)
        lists.write_images()
        pictures()
        print(f"skin written to {OUT}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
