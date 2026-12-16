#!/usr/bin/env python3
"""Make the hand-written skin of driftMod in skins/.

The knobs and faders come from ui.json through the SDK generator (tools/gen_ui.py); this script adds the rest:
selectors, header buttons, the SHAPE list, the pad switches, the SLOT fields, the LFO picture, the envelope canvas,
OVERVIEW, the SETUP header and the ASSIGN panel. Layouts as approved by the user (notes/mpc-plugins/mockups/driftmod).
Parameter indices come from build/params.json. Geometry must match src/dm_control.inc and src/dm_params.h.

Run from the SDK root after a build, then build again:

    python3 tools/build.py plugins/driftMod
    python3 plugins/driftMod/skin/make_skin.py
    python3 tools/build.py plugins/driftMod
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "common"))
import mseg_skin   # noqa: E402  the MSEG editor (user 2026-12-13)
import skin_ui   # noqa: E402
import search_skin   # noqa: E402  the PARAM list search (user 2026-12-16)
FLASH_PASTE, FLASH_CLEAR = (0x8f, 0xd2, 0x1f), (0xd3, 0x11, 0x45)   # paste / clear feedback: kit lime, MPC red (user 2026-12-16)
from skin_ui import _entry, _label, _button, xypad, slot_xy, text_png   # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
SDK = os.path.dirname(os.path.dirname(PROJECT))
OUT = os.path.join(PROJECT, "skins")

# ---- geometry (src/dm_control.inc, src/dm_params.h) ----
QX, QY, QW, QH = 40, 48, 1200, 252          # envelope canvas (kEnvW / kEnvH)
ECOLS, ECOLW, ELEVELS, PTS, HANDLE, PADM = 150, 8, 80, 16, 28, 16
LPX, LPY, LCOLS, LCOLW, LPH, LLEVELS = 678, 350, 62, 9, 100, 41   # LFO picture (row 3, the two right slots)
AMBER, CYAN, GREYB, DARK, LIGHT = (0xd9, 0xa6, 0x4d), (0x4d, 0xc8, 0xd9), (0x3a, 0x3a, 0x3c), (0x1e, 0x1d, 0x1e), (0xe4, 0xe4, 0xe6)
LIME = (0x9c, 0xd9, 0x4d)   # the MSEGs (user 2026-12-13)
# MSEG page (user 2026-12-13, notes/mpc-plugins/driftmod-split-plan.md): 40 px header, the editor, two compact rows
MS_HDR_H, MS_Y, MS_H = 40, 64, 350            # MS_H as kMsEditorH in src/dm_control.inc
ROW_A, ROW_B, ROW_H, KNOB_C, TEXT_C = 440, 530, 85, 70, 30
A_X, A_W, A_STEP = 20, 203, 207                # row A: 6 cells
B_X, B_W, B_STEP = 20, 306, 310                # row B: 4 cells
GUARD = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
         "displayString '' name '' value 0")
FIXED_Y = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0.5 "
           "displayString '' name '' value 0.5")
P = {}
PICS = {}   # file -> (w, h, text, bg, fg, size)
SEARCH_PICS = {}   # the search keyboard's pictures (common/search_skin.py)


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


def name_label(nm, text, any_param, rect, px=34, colour="ffb8b8bc", vis=None):
    """A fixed text (Text labels do not draw on the G2: a Name label with WithName)."""
    return _label(nm, f"WithName[{text}]/{prm(any_param)}", "Name", rect, px, colour, "left verticallyCentred", vis)


def value_label(nm, param, rect, px=34, colour="ffffffff", just="left verticallyCentred", vis=None, handle=None):
    return _label(nm, handle or prm(param), "Value", rect, px, colour, just, vis)


def toggle(nm, param, text_on, text_off, rect, lit=AMBER, size=22):
    x, y, w, h = (int(v) for v in rect.split())
    on = pic(f"dm_{nm}_on.png", w, h, text_on, lit, DARK, size)
    off = pic(f"dm_{nm}_off.png", w, h, text_off, GREYB, (0x8a, 0x88, 0x85), size)
    return _button(nm, prm(param), on, off, 1, 1, rect)


def selector(tag, param, colour, x0, n=8, w=64, step=70, h=32, y=0):
    """Number buttons 1..n that pick the modulator shown (ENV, LFO: 4; MSEG: 8; user 2026-12-13)."""
    out = []
    for i in range(n):
        on = pic(f"dm_sel{tag}{i}_on.png", w, h, str(i + 1), colour, DARK, 24)
        off = pic(f"dm_sel{tag}{i}_off.png", w, h, str(i + 1), GREYB, LIGHT, 24)
        out.append(_button(f"sel{tag}{i}", prm(param), on, off, i, n, f"{x0 + i * step} {y} {w} {h}"))
    return out


BANDW = 160        # CENTRE fader bar width (src/dm_params.h kBandW)
MARKW, MARKH = 4, 26


def slot_field(tag, k, title, t0, assign, pg, n):
    """SLOT k field (row 4): name, ASSIGN button, a box with the target on one line ("1 driftLoop V4 Level") and the
    CENTRE fader of slot n (1 / 2) under it (user 2026-12-12): the reach band of the slot's AMOUNT in the dim page colour,
    the centre as a bright page-colour marker, the target's value text right of the bar. A touch jumps the centre to the
    finger. Hidden while the slot has no target."""
    x, y = slot_xy(k)
    P_ = pg.upper()
    box = pic("dm_field.png", 248, 52, "", (0x30, 0x30, 0x34), (0, 0, 0))
    btn_on = pic("dm_assign_on.png", 116, 38, "ASSIGN", AMBER, DARK, 22)
    on = [f"IndexedEnabling/1/2/{prm(f'{P_} Ctr On {n}')}"]
    bx, by = x + 23, y + 80
    lo, hi = prm(f"{P_} Band {n} Lo"), prm(f"{P_} Band {n} Hi")
    return [name_label(f"{tag}n", title, t0, f"{x + 15} {y + 4} 130 40"),
            _button(f"{tag}a", prm(assign), btn_on, btn_on, 1, 1, f"{x + 147} {y + 4} 116 38"),
            image(f"{tag}b", "0", f"{x + 15} {y + 50} 248 52", img=box),
            value_label(f"{tag}l1", None, f"{x + 23} {y + 51} 236 24", 18, handle=f"Parameter {P[t0]}"),
            image(f"{tag}ct", "ff141414", f"{bx} {by} {BANDW} 14", vis=on),
            strip(f"{tag}ch", f"dm_band_{pg}.png", BANDW + 1, hi, f"{bx} {by} {BANDW} 14", vis=on),
            strip(f"{tag}cl", "dm_bandmask.png", BANDW + 1, lo, f"{bx} {by} {BANDW} 14", vis=on),
            xypad(f"{tag}cm", prm(f"{P_} Centre {n}"), FIXED_Y, f"dm_ctr_{pg}.png",
                  f"{bx - MARKW // 2} {by - (MARKH - 14) // 2} {BANDW + MARKW} {MARKH}", on),
            value_label(f"{tag}cv", f"{P_} Centre {n}", f"{bx + BANDW + 6} {y + 75} {248 - BANDW - 14} 24", 18, vis=on)]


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


DEFS = {}


def entry_of(tab, param):
    for e in tab["componentDefinition"]["componentsData"]:
        for m in e.get("handle remapping", {}).get("map", []):
            if m["value"] == prm(param):
                return e
    raise KeyError(param)


def polar_value(tab, bip_param, tag):
    """VALUE follows the polarity (user 2026-12-13): the centre-zero knob while BIPOLAR, a copy with the unipolar
    knob (0 at the left end) while UNIPOLAR (bip_param: 1 = BIPOLAR)."""
    e = next(x for x in tab["componentDefinition"]["componentsData"]
             if any(m["value"].endswith(prm("Value")) for m in x.get("handle remapping", {}).get("map", [])))
    u = json.loads(json.dumps(e))
    u["componentData"]["name"] = f"{tag}valueUni"
    u["componentData"]["type"] = "knobUni"
    for x, step in ((e, 1), (u, 0)):
        x["bounds"]["version"] = 2
        x["bounds"]["additionalInvalidatingHandles"] = (x["bounds"].get("additionalInvalidatingHandles") or []) + [f"IndexedEnabling/{step}/2/{prm(bip_param)}"]
    cd = tab["componentDefinition"]["componentsData"]
    cd.insert(cd.index(e) + 1, u)


def rename(tab, param, text):
    """A generated control's name shown as text (the value is unchanged; ui-reference 7.2 WithName)."""
    e = entry_of(tab, param)
    for m in e["handle remapping"]["map"]:
        if m["value"] == prm(param):
            m["value"] = f"WithName[{text}]/{prm(param)}"


def dynamic_name(head, tab, param, text_param, comp="knobUni"):
    """A knob whose name line is another parameter's value text (SHAPE PARAM: PW, CHAOS ...)."""
    if comp + "NoName" not in DEFS:
        d = block(head, comp)
        d["componentsData"] = [e for e in d["componentsData"] if e["componentData"]["name"] != "name"]
        DEFS[comp + "NoName"] = d
    e = entry_of(tab, param)
    e["componentData"]["type"] = comp + "NoName"
    sx, sy = (float(v) for v in e["bounds"]["bounds"].split()[:2])
    return [value_label(f"dn{P[param]}", text_param, f"{sx + 110:g} {sy + 12:g} 156 36", 26, "ffb8b8bc")]


def knob_entry(nm, param, k, comp="knobUni", title=None, vis=None):
    x, y = slot_xy(k)
    v = f"WithName[{title}]/{prm(param)}" if title else prm(param)
    e = _entry(nm, comp, {"version": 1, "handleName": "Data"}, f"{x} {y} {skin_ui.SLOT_W} {skin_ui.SLOT_H}", vis)
    e["handle remapping"]["map"] = [{"key": "Data", "value": v}]
    e["bounds"]["acceptsHWFocus"] = "Yes"
    return e


def lfo_picture():
    bip = f"IndexedEnabling/1/2/{prm('Bipolar')}"
    c = [image("lpbg", "ff141414", f"{LPX} {LPY} {LCOLS * LCOLW} {LPH}"),
         image("lpmid", "ff3a3a3c", f"{LPX} {LPY + LPH // 2} {LCOLS * LCOLW} 1", vis=[bip])]
    for j in range(LCOLS):
        c.append(strip(f"lpc{j}", "dm_lfocol.png", 2 * LLEVELS, prm(f"LP {j}"), f"{LPX + j * LCOLW} {LPY} {LCOLW} {LPH}"))
    return c


def env_canvas():
    c = [image("ebg", "ff141414", f"{QX} {QY} {QW} {QH}")]
    for g in (1, 2, 3):
        c.append(image(f"egrid{g}", "ff2a2a2c", f"{QX} {QY + QH * g // 4} {QW} 1"))
    c.append(image("emid", "ff3a3a3c", f"{QX} {QY + QH // 2} {QW} 1", vis=[f"IndexedEnabling/1/2/{prm('E Bipolar')}"]))
    for j in range(ECOLS):
        c.append(strip(f"ec{j}", "dm_envcol.png", 2 * ELEVELS, prm(f"EC {j}"), f"{QX + j * ECOLW} {QY} {ECOLW} {QH}"))
    cnt = prm("Points")
    for q in range(PTS):
        vis = [] if q < 2 else [f"RangedEnabling/{q - 1}/14/15/{cnt}"]
        c.append(xypad(f"ept{q}", prm(f"X{q}"), prm(f"Y{q}"), "dm_handle.png",
                       f"{QX - HANDLE // 2} {QY - HANDLE // 2} {QW + HANDLE} {QH + HANDLE}", vis))
    # the sustain point (SUSTAIN mode): white and larger (user 2026-12-09)
    for q in range(1, PTS - 1):
        vis = [f"IndexedEnabling/{q - 1}/14/{prm('Sus Point')}", f"IndexedEnabling/1/3/{prm('Mode')}"]
        c.append(xypad(f"esus{q}", prm(f"X{q}"), prm(f"Y{q}"), "dm_handle_sus.png",
                       f"{QX - 20} {QY - 20} {QW + 40} {QH + 40}", vis))
    c.append(xypad("ehead", prm("Head"), FIXED_Y, "dm_head.png", f"{QX - 5} {QY + QH + 2} {QW + 10} 10"))
    c.append(xypad("eguard", GUARD, GUARD, "dm_none.png", f"0 {QY - 12} 1280 {QH + 24}"))
    c.append(xypad("etouch", f"ResetOnGestureEnd/{prm('Touch X')}", f"ResetOnGestureEnd/{prm('Touch Y')}", "dm_none.png",
                   f"{QX - PADM} {QY - PADM} {QW + 2 * PADM} {QH + 2 * PADM}"))
    return c


def panel(tag, head, lists):
    """The ASSIGN panel over the LFO / ENV page (approved E_assign.png), while Assign Open = On."""
    op = f"IndexedEnabling/1/2/{prm('Assign Open')}"
    bg = pic("dm_panel_bg.png", 1280, 628, "", (0x26, 0x26, 0x28), (0, 0, 0))
    xim = pic("dm_close.png", 44, 44, "X", GREYB, LIGHT, 24)
    lrn_on = pic("dm_plearn_on.png", 248, 56, "LEARN", AMBER, DARK, 28)
    lrn_off = pic("dm_plearn_off.png", 248, 56, "LEARN", GREYB, LIGHT, 28)
    pop_on = pic("dm_ppop_on.png", 248, 56, "POPULATE", AMBER, DARK, 28)
    pop = pic("dm_ppop.png", 248, 56, "POPULATE", GREYB, LIGHT, 28)
    none, bars = skin_ui.bar_pictures(OUT, "dm")
    kids = [_button(f"{tag}pbg", prm("Assign Open"), bg, bg, 1, 2, "0 0 1280 628"),
            value_label(f"{tag}ptitle", "Assign Title", "38 0 900 44", 34, "ffb4b2a9")]
    x0, y0 = slot_xy(0)
    kids.append(knob_entry(f"{tag}ptgt", "Target", 0, title="TARGET", vis=[f"IndexedEnabling/1/2/{prm('Target On')}"]))
    kids.append(_button(f"{tag}plrn", prm("As Learn"), lrn_on, lrn_off, 1, 1, f"{x0 + 15} {slot_xy(4)[1] + 30} 248 56"))
    kids.append(_button(f"{tag}ppop", prm("Populate"), pop_on, pop, 1, 1, f"{x0 + 15} {slot_xy(8)[1] + 30} 248 56"))
    tx, _ = slot_xy(1)
    px, _ = slot_xy(2)
    # TRACK: 4 rows; the LAYER knob under it (user 2026-12-16, mockup layer/B), shown while TARGET is a pad / keygroup
    tl, tu = skin_ui.finger_list(f"{tag}tr", "TRACK", P["Track Row 1"], P["Track Sel 1"], P["Track X"], P["TBar X0"],
                                 tx + 15, y0 + 4, y0 + 50, 240, 4, none, bars, [op], head_px=28)
    kids.append(knob_entry(f"{tag}play", "Layer", 13, title="LAYER", vis=[f"IndexedEnabling/1/2/{prm('Layer On')}"]))
    # CENTRE (the target's base value; it left the pages with the SLOT fields, user 2026-12-16: it stays in this panel)
    kids.append(knob_entry(f"{tag}pctr", "Centre", 12, title="CENTRE", vis=[f"IndexedEnabling/1/2/{prm('Centre On')}"]))
    pl, pu = skin_ui.finger_list(f"{tag}pr", "PARAM", P["Param Row 1"], P["Param Sel 1"], P["Param X"], P["PBar X0"],
                                 px + 15, y0 + 4, y0 + 50, 545, 9, none, bars, [op], head_px=28)
    for e in kids:
        b = e["bounds"]
        b.setdefault("additionalInvalidatingHandles", [])
        b["version"] = 2
        b["additionalInvalidatingHandles"] = [op] + [h for h in b["additionalInvalidatingHandles"] if h != op]
    # the PARAM list search (user 2026-12-16): the field and DONE right of the PARAM heading, the keyboard over the
    # left part; LEARN, POPULATE, TARGET and the TRACK list hide while the keyboard is open
    hx = px + 15
    srch, spics = search_skin.search_entries(f"{tag}s", P, (hx + 130, y0 + 4, 320, 40), (hx + 458, y0 + 4, 86, 40), none,
                                             img="dm")
    SEARCH_PICS.update(spics)
    nomatch = search_skin.no_match(f"{tag}s", P, f"{hx + 10} {y0 + 50 + 56} 520 52")
    closed = f"IndexedEnabling/0/2/{prm('Search Open')}"
    for e in tl + tu + kids[2:]:
        b = e["bounds"]
        b["version"] = 2
        b["additionalInvalidatingHandles"] = b.get("additionalInvalidatingHandles", []) + [closed]
    # the touch guard covers the page under the panel; the panel's controls go ABOVE it, else the guard takes their
    # touches (user report 2026-12-10: LEARN / POPULATE did not light; percSeq's panel, measured 2026-11-26)
    parts = kids[:2] + tu + pu + [xypad(f"{tag}pguard", GUARD, GUARD, "dm_none.png", "0 0 1280 628", [op])] + tl + pl + \
        [nomatch] + kids[2:] + srch + [_button(f"{tag}px", prm("Assign Open"), xim, xim, 0, 2, "1226 0 44 44", [op])]
    for e in [nomatch] + srch:
        b = e["bounds"]
        b["version"] = 2
        b["additionalInvalidatingHandles"] = [op] + [h for h in b.get("additionalInvalidatingHandles", []) if h != op]
    # one full-page layer that hides the page's Q-Link frame while it is shown (as percSeq's panel)
    return lists._container(f"dm_panel_{tag}", parts, "0 0 1280 628", [op], hide_qlink=True)


def seen():
    return [value_label("seen", "Seen", "1200 616 30 12", 12, "00000000")]


def pictures():
    for n, a in PICS.items():
        text_png(os.path.join(OUT, n), *a)
    search_skin.write_pictures(OUT, SEARCH_PICS, text_png)
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(OUT, "dm_none.png"))
    im = Image.new("RGBA", (HANDLE, HANDLE), (0, 0, 0, 0))
    ImageDraw.Draw(im).ellipse([2, 2, HANDLE - 3, HANDLE - 3], fill=DARK + (255,), outline=AMBER + (255,), width=4)
    im.save(os.path.join(OUT, "dm_handle.png"))
    im = Image.new("RGBA", (40, 40), (0, 0, 0, 0))
    ImageDraw.Draw(im).ellipse([2, 2, 37, 37], outline=(255, 255, 255, 255), width=4)
    im.save(os.path.join(OUT, "dm_handle_sus.png"))
    Image.new("RGBA", (10, 10), (255, 255, 255, 255)).save(os.path.join(OUT, "dm_head.png"))
    # envelope columns: frames 0..79 Unipolar (filled from the bottom), 80..159 Bipolar (from the centre line); amber
    st = Image.new("RGBA", (ECOLW, QH * ELEVELS * 2), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for bi in range(2):
        for k in range(ELEVELS):
            top = (bi * ELEVELS + k) * QH
            yv = top + QH - 2 - round(k / (ELEVELS - 1) * (QH - 3))
            base = top + (QH // 2 if bi else QH - 1)
            lo, hi = sorted((yv + 1, base))
            if hi > lo:
                d.rectangle([0, lo, ECOLW - 1, hi], fill=AMBER + (0x59,))
            d.rectangle([0, yv - 1, ECOLW - 1, yv + 1], fill=AMBER + (0xff,))
    st.save(os.path.join(OUT, "dm_envcol.png"))
    # LFO columns: frames 0..40 Bipolar (a bar from the centre line), 41..81 Unipolar (from the bottom); cyan
    st = Image.new("RGBA", (LCOLW, LPH * LLEVELS * 2), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for uni in range(2):
        base = LPH - 2 if uni else LPH // 2
        for lv in range(LLEVELS):
            top = (uni * LLEVELS + lv) * LPH
            yv = round((1.0 - lv / (LLEVELS - 1)) * (LPH - 4)) + 2
            y0, y1 = min(yv, base), max(yv, base)
            d.rectangle([1, top + y0, LCOLW - 3, top + y1], fill=CYAN + (255,))
    st.save(os.path.join(OUT, "dm_lfocol.png"))
    # CENTRE fader (user 2026-12-12): band strips (frame k = the first k pixels in the dim page colour), the mask strip
    # (frame k = the first k pixels in the bar colour, drawn over the band up to its low end) and the page-colour markers
    for pg, col in (("l", CYAN), ("e", AMBER), ("s", LIME)):
        st = Image.new("RGBA", (BANDW, 14 * (BANDW + 1)), (0, 0, 0, 0))
        d = ImageDraw.Draw(st)
        for k in range(1, BANDW + 1):
            d.rectangle([0, k * 14 + 2, k - 1, k * 14 + 11], fill=col + (0x66,))
        st.save(os.path.join(OUT, f"dm_band_{pg}.png"))
        Image.new("RGBA", (MARKW, MARKH), col + (255,)).save(os.path.join(OUT, f"dm_ctr_{pg}.png"))
    st = Image.new("RGBA", (BANDW, 14 * (BANDW + 1)), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for k in range(1, BANDW + 1):
        d.rectangle([0, k * 14, k - 1, k * 14 + 13], fill=(0x14, 0x14, 0x14, 255))
    st.save(os.path.join(OUT, "dm_bandmask.png"))


def compact_def(head, name):
    """A compact copy (ROW_H tall, the knob KNOB_C px, the texts TEXT_C px) of a generated knob (MSEG page)."""
    cname = name + "C"
    if cname in DEFS:
        return cname
    if f'"key": "{name}"' in head:
        d = json.loads(json.dumps(block(head, name)))
    else:   # knobBi: ui.json has no bipolar knob since the MATRIX (2026-12-17); the unipolar one with the bipolar strip
        d = json.loads(json.dumps(block(head, "knobUni")))
        for e in d["componentsData"]:
            if e["componentData"]["type"] == "Knob":
                e["componentData"]["data"]["filmStrip"] = "knob_bi.png"
    for e in d["componentsData"]:
        cd, b = e["componentData"], e["bounds"]
        if cd["type"] == "Focus":
            b["bounds"] = f"0 0 {A_W} {ROW_H}"
        elif cd["type"] == "Knob":
            cd["data"]["filmStrip"] = cd["data"]["filmStrip"].replace(".png", f"{KNOB_C}.png")
            b["bounds"] = f"6 8 {KNOB_C} {KNOB_C}"
        elif cd["type"] == "Label":
            cd["data"]["textStyle"]["font"]["height"] = float(TEXT_C)
            b["bounds"] = f"82 {4 if cd['name'] == 'name' else 42} {A_W - 84} 38"
    DEFS[cname] = d
    return cname


def knob_c(head, nm, param, title, x, y, comp="knobUni", vis=None):
    e = _entry(nm, compact_def(head, comp), {"version": 1, "handleName": "Data"}, f"{x} {y} {A_W} {ROW_H}", vis)
    e["handle remapping"]["map"] = [{"key": "Data", "value": f"WithName[{title}]/{prm(param)}"}]
    e["bounds"]["acceptsHWFocus"] = "Yes"
    return e


def seg(tag, param, words, title, x, y, w=A_W, vis=None, colour=LIME):
    """A title line and one button per choice (MSEG page cells)."""
    n = len(words)
    bw = (w - 12 - (n - 1) * 4) // n
    out = [name_label(f"{tag}t", title, param, f"{x + 6} {y + 2} {w - 12} 34", 26, vis=vis)]
    for i, wd in enumerate(words):
        on = pic(f"dm_seg_{tag}{i}_on.png", bw, 40, wd, colour, DARK, 20 if n > 3 else 22)
        off = pic(f"dm_seg_{tag}{i}_off.png", bw, 40, wd, GREYB, LIGHT, 20 if n > 3 else 22)
        out.append(_button(f"{tag}{i}", prm(param), on, off, i, n, f"{x + 6 + i * (bw + 4)} {y + 40} {bw} 40", vis))
    return out


def slot_field_c(tag, n, x, y):
    """A compact SLOT field of the MSEG page: SLOT n and ASSIGN on one line, the target, the CENTRE fader."""
    box = pic("dm_field_c.png", B_W - 12, 22, "", (0x30, 0x30, 0x34), (0, 0, 0))
    btn = pic("dm_assign_c.png", 116, 34, "ASSIGN", LIME, DARK, 22)
    on = [f"IndexedEnabling/1/2/{prm(f'M Ctr On {n}')}"]
    bx, by = x + 10, y + 64
    return [name_label(f"{tag}n", f"SLOT {n}", f"M Slot Text {2 * n - 1}", f"{x + 6} {y + 2} 120 34", 26),
            _button(f"{tag}a", prm(f"M Assign {n}"), btn, btn, 1, 1, f"{x + B_W - 122} {y + 2} 116 34"),
            image(f"{tag}b", "0", f"{x + 6} {y + 38} {B_W - 12} 22", img=box),
            value_label(f"{tag}l1", f"M Slot Text {2 * n - 1}", f"{x + 10} {y + 38} {B_W - 20} 22", 18),
            image(f"{tag}ct", "ff141414", f"{bx} {by} {BANDW} 14", vis=on),
            strip(f"{tag}ch", "dm_band_s.png", BANDW + 1, prm(f"M Band {n} Hi"), f"{bx} {by} {BANDW} 14", vis=on),
            strip(f"{tag}cl", "dm_bandmask.png", BANDW + 1, prm(f"M Band {n} Lo"), f"{bx} {by} {BANDW} 14", vis=on),
            xypad(f"{tag}cm", prm(f"M Centre {n}"), FIXED_Y, "dm_ctr_s.png",
                  f"{bx - MARKW // 2} {by - (MARKH - 14) // 2} {BANDW + MARKW} {MARKH}", on),
            value_label(f"{tag}cv", f"M Centre {n}", f"{bx + BANDW + 6} {by - 5} {B_W - BANDW - 26} 24", 18, vis=on)]


def mseg_page(head, t, lists):
    """The MSEG page (user 2026-12-13): header, editor, row A (settings, or with EDIT the mark controls), row B (slots)."""
    hb = MS_HDR_H
    off, on = f"IndexedEnabling/0/2/{prm('Ms Edit')}", f"IndexedEnabling/1/2/{prm('Ms Edit')}"
    mode = prm("M Mode")
    x = [value_label("mshdr", None, f"20 1 100 {hb}", 28, "ffb8b8bc", handle=f"WithPrefix[MSEG ]/{prm('MSEG Sel')}")]
    x += selector("m", "MSEG Sel", LIME, 125, n=8, w=52, step=56, h=hb, y=1)
    x += [_button("msbip", prm("M Bipolar"), pic("dm_msbip_on.png", 130, hb, "BIPOLAR", LIME, DARK, 22),
                  pic("dm_msbip_off.png", 130, hb, "UNIPOLAR", GREYB, (0x8a, 0x88, 0x85), 22), 1, 1, f"580 1 130 {hb}"),
          _button("msclr", prm("Ms Clear"), pic("dm_msclr.png", 100, hb, "CLEAR", GREYB, LIGHT, 22),
                  "dm_msclr.png", 1, 1, f"718 1 100 {hb}"),
          _button("msedit", prm("Ms Edit"), pic("dm_msedit_on.png", 90, hb, "EDIT", LIME, DARK, 22),
                  pic("dm_msedit_off.png", 90, hb, "EDIT", GREYB, (0x8a, 0x88, 0x85), 22), 1, 1, f"826 1 90 {hb}"),
          _button("msdel", prm("Ms Delete"), pic("dm_msdel.png", 100, hb, "DELETE", GREYB, LIGHT, 22),
                  "dm_msdel.png", 1, 1, f"924 1 100 {hb}")]
    snaps = ["OFF", "1/4", "1/8", "1/16", "1/32"]
    for n, w in enumerate(snaps):   # SNAP: a tap steps to the next value
        im = pic(f"dm_mssnap{n}.png", 120, hb, f"SNAP {w}", GREYB, LIGHT, 20)
        x.append(_button(f"mssnap{n}", prm("Snap"), im, im, (n + 1) % 5, 5, f"1032 1 120 {hb}", [f"IndexedEnabling/{n}/5/{prm('Snap')}"]))
    x += mseg_skin.editor("ms", P, bip_handle=prm("M Bipolar"), bip_step=1, y=MS_Y, h=MS_H)
    ax = [A_X + c * A_STEP for c in range(6)]
    # row A, EDIT off: TIME, MODE, SYNC, SUS (SUS) / GATE (LOOP), VEL, RUN (LOOP)
    x += [knob_c(head, "mstime", "M Time", "TIME", ax[0], ROW_A, vis=[off])]
    x += seg("msmode", "M Mode", ["1-SHOT", "SUS", "LOOP"], "MODE", ax[1], ROW_A, vis=[off])
    x += seg("mssync", "M Sync", ["OFF", "ON"], "SYNC", ax[2], ROW_A, vis=[off])
    x += [knob_c(head, "mssus", "M Sus", "SUS", ax[3], ROW_A, vis=[off, f"IndexedEnabling/1/3/{mode}"])]
    x += seg("msgate", "M Gate", ["PAD", "LATCH", "ALWAYS"], "GATE", ax[3], ROW_A, vis=[off, f"IndexedEnabling/2/3/{mode}"])
    x += seg("msvel", "M Vel", ["OFF", "ON"], "VEL", ax[4], ROW_A)
    x += seg("msrun", "M Run", ["FREE", "PLAY"], "RUN", ax[5], ROW_A, vis=[f"IndexedEnabling/2/3/{mode}"])
    # row A, EDIT on: VALUE (as the polarity: centre-zero while BIPOLAR), SHAPE, POSITION, MARK
    x += [knob_c(head, "msvalb", "Value", "VALUE", ax[0], ROW_A, comp="knobBi", vis=[on, f"IndexedEnabling/1/2/{prm('M Bipolar')}"]),
          knob_c(head, "msvalu", "Value", "VALUE", ax[0], ROW_A, vis=[on, f"IndexedEnabling/0/2/{prm('M Bipolar')}"])]
    x += seg("msshape", "Ms Shape", ["JUMP", "LIN", "EXP", "LOG"], "SHAPE", ax[1], ROW_A, vis=[on])
    x += [knob_c(head, "mspos", "Position", "POSITION", ax[2], ROW_A, vis=[on]),
          knob_c(head, "msmark", "Mark", "MARK", ax[3], ROW_A, vis=[on])]
    # row B: the MATRIX line (user 2026-12-17; the SLOT fields, AMOUNT 1 / 2 and the TARGET panel moved to MATRIX)
    x += matrix_line("ms", "mxlinem", LIME, ROW_B + 20) + seen()
    skin_ui.add_to_tab(t, x)
    g = 2   # frame margin: the cells are 4 px apart
    t["qlinkBoundsData"] = [f"{ax[0] - g} {ROW_A - g} {ax[3] + A_W + 2 * g - ax[0]} {ROW_H + 2 * g}",   # bank 1: cells 1-4 of row A
                            f"{ax[4] - g} {ROW_A - g} {ax[5] + A_W + 2 * g - ax[4]} {ROW_H + 2 * g}"]   # bank 2: VEL, RUN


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
    return f"Parameter {P['Mx Page'] + 1 + (int(r[2:]) - 1) * len(MX_FIELDS) + MX_FIELDS.index(f)}"


def mx_def(name, actions, children):
    DEFS[name] = {"version": 2, "actions": actions,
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
    acts = [act("Mouse Down", "Q-Link", mxp(row + "Source"))]
    if kind in MX_OPEN:
        acts += [act("Double Click", "Toggle Switch", mxp(row + MX_OPEN[kind])), act("Enter Pressed", "Toggle Switch", mxp(row + MX_OPEN[kind]))]
    elif kind == "dir":
        acts += [act("Mouse Down", "Toggle Switch", "Data")]
    else:
        acts += [act("Double Click", "Show Overlay", "Data", "knob overlay"), act("Enter Pressed", "Show Overlay", "Data", "knob overlay")]
    kids = [mx_focus(w, h)]
    if kind in ("src", "via", "shp", "min", "max"):
        kids.append(_label("value", "Data", "Value", f"0 0 {w} {h}", MX_VAL_PX, "ffffffff", "horizontallyCentred verticallyCentred"))
    elif kind == "tgt":   # two lines while the row has a target (white, user 2026-12-17), else "None" in the middle
        on, off = f"IndexedEnabling/1/2/{mxp(row + 'Tgt On')}", f"IndexedEnabling/0/2/{mxp(row + 'Tgt On')}"
        kids += [_label("l1", mxp(row + "Line 1"), "Value", f"4 12 {w - 8} 42", MX_L1_PX, "ffffffff", "horizontallyCentred verticallyCentred", [on]),
                 _label("l2", mxp(row + "Line 2"), "Value", f"4 54 {w - 8} 46", MX_L2_PX, "ffffffff", "horizontallyCentred verticallyCentred", [on]),
                 _label("l0", mxp(row + "Line 2"), "Value", f"0 0 {w} {h}", MX_VAL_PX, "ffffffff", "horizontallyCentred verticallyCentred", [off])]
    elif kind == "dir":
        for k, img in ((0, "dm_mxdir_uni.png"), (1, "dm_mxdir_bi.png")):
            kids.append(image(f"d{k}", "0", f"{(w - 64) // 2} {(h - 40) // 2} 64 40", vis=[f"IndexedEnabling/{k}/2/{data}"], img=img))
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


def matrix_page(head, t, lists):
    x = []
    # pages 1-8 (radio buttons on Mx Page): as the MPC (user 2026-12-17): the shown page lighter, white, a red underline
    xs = [round(8 + i * (1272 - 8 + 4) / 8) for i in range(9)]
    for i in range(8):
        w = xs[i + 1] - 4 - xs[i]
        on = pic(f"dm_mxpg{i}_on.png", w, MX_TAB_H, str(i + 1), (0x2e, 0x2e, 0x33), (0xff, 0xff, 0xff), 22)
        off = pic(f"dm_mxpg{i}_off.png", w, MX_TAB_H, str(i + 1), (0x23, 0x23, 0x26), (0xa9, 0xa9, 0xb2), 22)
        MX_UNDERLINE.append(on)
        x.append(_button(f"mxpg{i}", prm("Mx Page"), on, off, i, 8, f"{xs[i]} {MX_TAB_Y} {w} {MX_TAB_H}"))
    for k, (hd, x0, x1, _, kind) in enumerate(MX_COLS):
        x.append(_label(f"mxh{k}", f"WithName[{hd}]/{mxp('Mx1 ' + MX_PARAM[kind])}", "Name", f"{x0} 96 {x1 - x0 + 1} 44", MX_HDR_PX, "ffffffff",
                        "horizontallyCentred verticallyCentred"))
    for r in range(4):
        y = MX_ROW_Y + r * MX_ROW_P
        x.append(image(f"mxrow{r}", "0", f"8 {y} 1264 {MX_ROW_H}", img="dm_mxrow.png"))
        for _, x0, x1, box, kind in MX_COLS:
            if box is not None and kind != "src":
                cx0, cw = box - 1, x1 - box + 3
            elif box is not None:
                cx0, cw = x0, x1 - x0 + 2
            else:
                cx0, cw = x0 + 10, x1 - x0 - 19
            x.append(mx_cell(r, kind, cx0, y, min(cw, 1272 - cx0), MX_ROW_H))
    x += panel("x", head, lists) + picker(lists) + seen()
    skin_ui.add_to_tab(t, x)
    t["qlinkBoundsData"] = [f"5 {MX_ROW_Y + r * MX_ROW_P - 2} 1270 {MX_ROW_H + 4}" for r in range(4)]


MX_UNDERLINE = []   # the page-button pictures that get the red underline


def picker(lists):
    """The SOURCE / VIA SOURCE / SHAPER picker, as the MPC's left side panel (user 2026-12-17: 80 px rows): the page
    dimmed behind it (a tap there closes it), a title bar, the rows (the current one lighter with a tick, groups with an
    arrow), a back arrow inside a group. Shown while Pk Open is 1-3."""
    op = f"RangedEnabling/1/3/4/{prm('Pk Open')}"
    dim = "dm_mxdim.png"
    kids = [_button("pkdim", prm("Pk Open"), dim, dim, 0, 4, "0 0 1280 628"),
            image("pkbg", "ff171717", f"0 0 {MX_PK_W} 628"),
            image("pktitlebg", "ff2f2f34", f"0 0 {MX_PK_W} {MX_PK_TITLE}")]
    bon, boff = f"IndexedEnabling/1/2/{prm('Pk Back On')}", f"IndexedEnabling/0/2/{prm('Pk Back On')}"
    kids += [value_label("pktitle", "Pk Title", f"55 0 {MX_PK_W - 60} {MX_PK_TITLE}", MX_PKT_PX, vis=[boff]),
             value_label("pktitleb", "Pk Title", f"100 0 {MX_PK_W - 105} {MX_PK_TITLE}", MX_PKT_PX, vis=[bon])]
    y0 = MX_PK_TITLE
    for r in range(MX_PK_ROWS):
        y = y0 + r * MX_PK_PITCH
        kids += [image(f"pksel{r}", "ff6a6a6c", f"0 {y} {MX_PK_W - 12} {MX_PK_PITCH}", vis=[f"IndexedEnabling/1/2/{prm(f'Pk Sel {r + 1}')}"]),
                 value_label(f"pkrow{r}", f"Pk Row {r + 1}", f"50 {y} 300 {MX_PK_PITCH}", MX_PKR_PX),
                 image(f"pktick{r}", "0", f"356 {y + 20} 40 40", vis=[f"IndexedEnabling/1/2/{prm(f'Pk Tick {r + 1}')}"], img="dm_mxtick.png"),
                 image(f"pkarrow{r}", "0", f"356 {y + 20} 40 40", vis=[f"IndexedEnabling/1/2/{prm(f'Pk Arrow {r + 1}')}"], img="dm_mxarrow.png")]
    h = MX_PK_ROWS * MX_PK_PITCH - 4
    # the position bar pieces are XY pads too: they go UNDER the list's touch pad, else they take the drags (seen on
    # the MPC 2026-12-17; percSeq's lists do the same)
    _, bars = skin_ui.bar_pictures(OUT, "dm")
    bx = MX_PK_W - 10
    bar = [xypad(f"pkbar{k}", prm(f"PkBar X{k}"), prm(f"PkBar Y{k}"), bars[k], f"-30 {y0} {bx + 30 + 6} {h + (1 << k)}") for k in range(10)]
    kids[3:3] = bar   # over the panel background, under the rows and the touch pad
    kids.append(xypad("pktouch", f"ResetOnGestureEnd/{prm('Pk X')}", f"ResetOnGestureEnd/{prm('Pk Y')}", "dm_none.png",
                      f"0 {y0} {MX_PK_W - 12} {h + 16}"))
    kids.append(_button("pkback", prm("Pk Back"), "dm_mxback.png", "dm_mxback.png", 1, 1, f"0 0 100 {MX_PK_TITLE}", [bon]))
    for e in kids:
        b = e["bounds"]
        b["version"] = 2
        b["additionalInvalidatingHandles"] = [op] + b.get("additionalInvalidatingHandles", [])
    return lists._container("dm_mxpicker", kids, "0 0 1280 628", [op], hide_qlink=True)


def matrix_line(tag, which, colour, y):
    """The MATRIX line of a modulator page (user 2026-12-17): the heading in the page accent, then the rows this modulator
    feeds and their targets, white 28 px (read-only)."""
    hexc = "ff%02x%02x%02x" % colour
    return [name_label(f"{tag}mxh", "MATRIX", which, f"23 {y} 150 50", 28, hexc),
            value_label(f"{tag}mxl", which, f"180 {y} 1077 50", 28)]


def mx_pictures():
    """The MATRIX page's pictures: the row background, the knob strips, DIR, the picker's tick / arrow / back / dim."""
    row = Image.new("RGBA", (1264, MX_ROW_H), (0x23, 0x23, 0x26, 255))
    d = ImageDraw.Draw(row)
    for _, x0, x1, box, _k in MX_COLS:
        if box is not None:
            d.rectangle([box - 8, 0, x1 - 8, MX_ROW_H - 1], fill=(0x27, 0x27, 0x2b, 255))
    for gx in (169, 300, 853, 982, 1143):
        d.line([gx - 8, 0, gx - 8, MX_ROW_H - 1], fill=(0x17, 0x17, 0x17, 255))
    row.save(os.path.join(OUT, "dm_mxrow.png"))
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
        st.save(os.path.join(OUT, nm))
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
        im.resize((64, 40), Image.LANCZOS).save(os.path.join(OUT, nm))
    # the picker: tick, group arrow, back arrow (white), the dimmed page behind the panel (about 70 % black, measured)
    im = Image.new("RGBA", (40 * S, 40 * S), (0, 0, 0, 0))
    ImageDraw.Draw(im).line([(9 * S, 21 * S), (16 * S, 28 * S), (31 * S, 12 * S)], fill=(255, 255, 255, 255), width=3 * S, joint="curve")
    im.resize((40, 40), Image.LANCZOS).save(os.path.join(OUT, "dm_mxtick.png"))
    for nm, flip in (("dm_mxarrow.png", False), ("dm_mxback.png", True)):
        w, h = (40, 40) if not flip else (100, MX_PK_TITLE)
        im = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
        g = ImageDraw.Draw(im)
        cx, cy = w * S / 2, h * S / 2
        sgn = -1 if flip else 1
        g.line([cx - sgn * 12 * S, cy, cx + sgn * 8 * S, cy], fill=(255, 255, 255, 255), width=int(2.5 * S))
        g.polygon([(cx + sgn * 5 * S, cy - 6 * S), (cx + sgn * 14 * S, cy), (cx + sgn * 5 * S, cy + 6 * S)], fill=(255, 255, 255, 255))
        im.resize((w, h), Image.LANCZOS).save(os.path.join(OUT, nm))
    Image.new("RGBA", (1280, 628), (0, 0, 0, 0xb3)).save(os.path.join(OUT, "dm_mxdim.png"))
    for nm in MX_UNDERLINE:   # the shown page: a 4 px red line at the bottom
        im = Image.open(os.path.join(OUT, nm))
        ImageDraw.Draw(im).rectangle([1, im.height - 4, im.width - 1, im.height - 1], fill=MX_RED + (255,))
        im.save(os.path.join(OUT, nm))


def knob_pictures(size):
    """The UI kit's knob film strips at size px (frames resized; the MSEG page's compact knobs)."""
    for nm in ("knob_uni", "knob_bi"):
        src = Image.open(os.path.join(PROJECT, "build", "ui-kit-amber", f"{nm}.png")).convert("RGBA")
        fw = src.width
        n = src.height // fw
        dst = Image.new("RGBA", (size, size * n), (0, 0, 0, 0))
        for i in range(n):
            dst.paste(src.crop((0, i * fw, fw, (i + 1) * fw)).resize((size, size), Image.LANCZOS), (0, i * size))
        dst.save(os.path.join(OUT, f"{nm}{size}.png"))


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
        lists = skin_ui.Lists(OUT, "dm", P["List Open"], 2)
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        qmap = {m["Tab"]: m["Q-Links"] for m in ql["Screen Mode Q-Links"]["map"]}

        def q(tab_no, k, name):
            qmap[tab_no][f"Q-Link {skin_ui.qlink_of_slot(k)}"] = P[name]

        env, lfo, msp, ses, ov, setup = tabs
        offon = ["OFF", "ON"]
        # ---- ENV (function key 1) ----
        loop = f"IndexedEnabling/2/3/{prm('Mode')}"
        sus_only = f"IndexedEnabling/1/3/{prm('Mode')}"
        # SUS POINT only in SUS mode; its cell shows GATE in LOOP mode (user 2026-12-12)
        sb = entry_of(env, "Sus Point")["bounds"]
        sb["version"] = 2
        sb["additionalInvalidatingHandles"] = [sus_only]
        rename(env, "Sus Point", "SUS POINT")
        rename(env, "Time", "TIME")
        x = []
        x += [value_label("ehdr", None, "20 0 110 32", 28, "ffb8b8bc", handle=f"WithPrefix[ENV ]/{prm('ENV Sel')}")]
        x += selector("e", "ENV Sel", AMBER, 140, n=4)
        x += [toggle("ebip", "E Bipolar", "BIPOLAR", "UNIPOLAR", "730 0 150 32"),
              toggle("eclr", "Clear", "CLEAR", "CLEAR", "890 0 110 32"),
              toggle("evel", "E Vel", "VEL", "VEL", "1010 0 110 32"),
              # RUN FREE / PLAY, LOOP mode only (user 2026-12-12)
              _button("erun", prm("E Run"), pic("dm_erun_on.png", 140, 32, "RUN PLAY", AMBER, DARK, 22),
                      pic("dm_erun_off.png", 140, 32, "RUN FREE", GREYB, (0x8a, 0x88, 0x85), 22), 1, 1, "1130 0 140 32", [loop])]
        x += env_canvas()
        x += lists.pad_list("emode", P["Mode"], ["1-SHOT", "SUS", "LOOP"], 8, title="MODE")
        x += lists.pad_list("esync", P["E Sync"], offon, 10, title="SYNC")
        x += lists.pad_list("egate", P["E Gate"], ["PAD", "LATCH", "ALWAYS"], 11, title="GATE", visible_when=[loop])
        x += matrix_line("e", "mxlinee", AMBER, 510) + seen()   # the MATRIX line (user 2026-12-17)
        skin_ui.add_to_tab(env, x)
        q(1, 8, "Mode"); q(1, 10, "E Sync")
        # ---- LFO (function key 2) ----
        for nm, t in (("Rate", "RATE"), ("Phase", "PHASE"), ("Onset", "ONSET"), ("Release", "RELEASE")):
            rename(lfo, nm, t)
        x = [value_label("lhdr", None, "20 0 110 32", 28, "ffb8b8bc", handle=f"WithPrefix[LFO ]/{prm('LFO Sel')}")]
        x += selector("l", "LFO Sel", CYAN, 140, n=4)
        x += [toggle("lrun", "Run", "RUN PLAY", "RUN FREE", "800 0 140 32", lit=CYAN),   # user 2026-12-12
              toggle("lrst", "Reset", "RESET", "RESET", "950 0 140 32", lit=CYAN),
              toggle("lbip", "Bipolar", "BIPOLAR", "UNIPOLAR", "1110 0 150 32", lit=CYAN)]
        x += lists.popup_field("lshape", P["Shape"], 1, 1, title="SHAPE")
        x += dynamic_name(head, lfo, "Shape Param", "SP Name")
        x += lists.pad_list("lsync", P["Sync"], offon, 4, title="SYNC")
        x += lists.pad_list("lgate", P["Gate"], ["PAD", "LATCH", "ALWAYS"], 5, title="GATE")
        x += lists.pad_list("lrestart", P["Restart"], offon, 6, title="RESTART")
        x += lists.pad_list("lvel", P["Vel"], offon, 7, title="VEL")
        x += lfo_picture()
        x += matrix_line("l", "mxlinel", CYAN, 510)   # the MATRIX line (user 2026-12-17)
        x += lists.popup_panel("lshapep", P["Shape"], choices["Shape"], 1, "SHAPE") + seen()
        skin_ui.add_to_tab(lfo, x)
        q(2, 1, "Shape"); q(2, 4, "Sync"); q(2, 5, "Gate"); q(2, 6, "Restart"); q(2, 7, "Vel")
        qmap[2]["Q-Link 5"] = -1   # Q-Link 5 unassigned (it was LAYER with the panel; user 2026-12-17)
        # ---- SESSION (function key 3, user 2026-12-12): 32 buttons (4 x 8) as seqSwitch: the playing session amber, a
        # session waiting for the bar line blue, the others grey; header: SESSION n, COPY, PASTE, CLEAR (COPY one touch;
        # PASTE and CLEAR modes, lit while on: a bit button pastes into / clears its bit; user 2026-12-15); the knob on Q-Link 13 ----
        BLUE = (0x4D, 0xB6, 0xD9)
        x = [value_label("seshdr", None, "20 0 400 44", 34, "ffe4e4e6", handle=f"WithPrefix[BIT ]/{prm('Bit')}"),
             toggle("sescopy", "Ses Copy", "COPY", "COPY", "880 4 120 40", size=24),
             toggle("sespaste", "Ses Paste", "PASTE", "PASTE", "1010 4 120 40", size=24),
             toggle("sesclear", "Ses Clear", "CLEAR", "CLEAR", "1140 4 120 40", size=24)]
        sclear = pic("dm_ses_clear.png", 145, 125, "", None, DARK)
        for k in range(32):
            r, c = divmod(k, 8)
            rect = f"{20 + c * 155} {60 + r * 140} 145 125"
            x += [image(f"sesd{k}", "0", rect, img=pic(f"dm_ses{k + 1}.png", 145, 125, str(k + 1), GREYB, LIGHT, 40)),
                  image(f"sesw{k}", "0", rect, vis=[f"IndexedEnabling/{k + 1}/33/{prm('Ses Wait')}"],
                        img=pic(f"dm_ses{k + 1}_w.png", 145, 125, str(k + 1), BLUE, DARK, 40)),
                  image(f"sesc{k}", "0", rect, vis=[f"IndexedEnabling/{k}/32/{prm('Ses Cur')}"],
                        img=pic(f"dm_ses{k + 1}_c.png", 145, 125, str(k + 1), AMBER, DARK, 40)),
                  # paste / clear feedback (user 2026-12-16): lime / red for 1 s (Bit Flash 1-32 / 33-64)
                  image(f"sesp{k}", "0", rect, vis=[f"IndexedEnabling/{k + 1}/65/{prm('Bit Flash')}"],
                        img=pic(f"dm_ses{k + 1}_p.png", 145, 125, str(k + 1), FLASH_PASTE, DARK, 40)),
                  image(f"sesx{k}", "0", rect, vis=[f"IndexedEnabling/{k + 33}/65/{prm('Bit Flash')}"],
                        img=pic(f"dm_ses{k + 1}_x.png", 145, 125, str(k + 1), FLASH_CLEAR, DARK, 40)),
                  _button(f"sesb{k}", prm("Ses Pick"), sclear, sclear, k + 1, 33, rect)]
        x += seen()
        skin_ui.add_to_tab(ses, x)
        qmap[4] = {f"Q-Link {n}": -1 for n in range(1, 17)}
        qmap[4]["Q-Link 13"] = P["Bit"]
        ses["qlinkBoundsData"] = []
        # ---- MATRIX (function key 5, user 2026-12-16/17): where OVERVIEW was; the rows are Q-Link banks, top row first ----
        matrix_page(head, ov, lists)
        qmap[5] = {f"Q-Link {n}": -1 for n in range(1, 17)}
        for r in range(4):
            for c, f in enumerate(("Source", "Amt", "Target", "Via Amt")):   # SOURCE, AMT, TARGET, VIA AMT (as the MPC)
                qmap[5][f"Q-Link {13 - 4 * r + c}"] = int(mxp(f"Mx{r + 1} {f}").split()[1])
        # ---- SETUP (function key 5): LEARN and the paramBridge status in the header ----
        x0, _ = slot_xy(0)
        skin_ui.add_to_tab(setup, [toggle("learn", "Learn", "LEARN", "LEARN", f"{x0 - 3} 0 130 32", size=24),
                                   value_label("status", "Status", f"{x0 + 140} 0 600 32", 26, "ffb8b8bc")] + seen())
        # Q-Link frames: one full-width rectangle per bank row (the injected pads and SLOT fields are in the banks too)
        row = [f"13 {y - 10} 1258 127" for y in skin_ui.SLOT_Y]
        y2, y3 = skin_ui.SLOT_Y[2] - 10, skin_ui.SLOT_Y[3] - 10
        pic_r = f"13 {y2} {LPX + LCOLS * LCOLW + 10 - 13} 127"      # row 3 ends with the LFO picture
        slot_r = f"28 {y3} {1271 - 28} 127"                          # row 4 starts with the SLOT 1 field (x 38)
        lfo["qlinkBoundsData"] = row[:2] + [pic_r]
        env["qlinkBoundsData"] = [row[2]]
        for n, t in enumerate(tabs):   # ENV, LFO, MSEG, BITS, MATRIX, SETUP (user 2026-12-17)
            t["fnKeyIndex"], t["fnKeySubIndex"] = n, 0
        # ---- MSEG (function key 3, user 2026-12-13) ----
        mseg_page(head, msp, lists)
        qmap[3] = {f"Q-Link {n}": -1 for n in range(1, 17)}
        for c, nm in enumerate(("Time / Value", "Mode / Shape", "Sync / Position", "Sus / Mark")):   # bank 1 (follows EDIT)
            qmap[3][f"Q-Link {13 + c}"] = P[nm]
        qmap[3]["Q-Link 9"], qmap[3]["Q-Link 10"] = P["M Vel"], P["M Run"]                          # bank 2
        # replacement strings: discrete steps on the knobs / wheel
        rs = [{"key": prm("ENV Sel"), "value": [str(i) for i in range(1, 5)]},
              {"key": prm("LFO Sel"), "value": [str(i) for i in range(1, 5)]},
              {"key": prm("MSEG Sel"), "value": [str(i) for i in range(1, 9)]},
              {"key": prm("M Mode"), "value": ["1-SHOT", "SUS", "LOOP"]},
              {"key": prm("M Gate"), "value": ["PAD", "LATCH", "ALWAYS"]},
              {"key": prm("M Run"), "value": ["FREE", "PLAY"]},
              {"key": prm("Shape"), "value": choices["Shape"]},
              {"key": prm("Gate"), "value": ["PAD", "LATCH", "ALWAYS"]},
              {"key": prm("Mode"), "value": ["1-SHOT", "SUS", "LOOP"]},
              {"key": prm("E Gate"), "value": ["PAD", "LATCH", "ALWAYS"]},
              {"key": prm("Bit"), "value": [str(i) for i in range(1, 33)]},
              {"key": prm("Run"), "value": ["FREE", "PLAY"]},
              {"key": prm("E Run"), "value": ["FREE", "PLAY"]},
              {"key": prm("Ms Shape"), "value": ["JUMP", "LIN", "EXP", "LOG"]},
              {"key": prm("Snap"), "value": ["OFF", "1/4", "1/8", "1/16", "1/32"]},
              {"key": prm("Mark"), "value": [str(i) for i in range(1, 17)]}]
        # MATRIX (2026-12-17): one value per wheel detent, as the MPC's matrix (measured: without these the wheel moved
        # SOURCE one value in about 4 detents)
        srcs = ["None"] + [f"MSEG {i}" for i in range(1, 9)] + [f"ENV {i}" for i in range(1, 5)] + [f"LFO {i}" for i in range(1, 5)]
        shps = ["Linear", "Square", "Cubic", "Inv Square", "Inv Cubic", "Square Root", "Cube Root", "Sine", "Double Sine",
                "Quantize 0025", "Quantize 0050", "Quantize 0075", "Quantize 2550", "Quantize 5075"]
        rs.append({"key": prm("Mx Page"), "value": [str(i) for i in range(1, 9)]})
        for r in range(1, 5):
            rs += [{"key": mxp(f"Mx{r} Source"), "value": srcs}, {"key": mxp(f"Mx{r} Via"), "value": srcs},
                   {"key": mxp(f"Mx{r} Shaper"), "value": shps},
                   {"key": mxp(f"Mx{r} Amt"), "value": [str(i) for i in range(-100, 101)]}]
            rs += [{"key": mxp(f"Mx{r} {f}"), "value": [str(i) for i in range(0, 101)]} for f in ("Min", "Max", "Via Amt", "Shp Amt")]
        rs += [{"key": prm(n), "value": ["Off", "On"]} for n in ("Sync", "E Sync", "Restart", "Vel", "Reset", "Bipolar", "E Bipolar",
                                                                "E Vel", "Clear", "Learn", "As Learn", "Populate", "Assign Open",
                                                                "Ses Copy", "Ses Paste", "Ses Clear", "Ms Delete", "Ms Clear",
                                                                "M Sync", "M Vel", "M Bipolar", "Ms Edit")]
        key3 = '"replacementStrings": ['
        body = ",\n".join(json.dumps(r) for r in rs)
        if '"replacementStrings": []' in head:
            head = head.replace('"replacementStrings": []', '"replacementStrings": [\n' + body + "]", 1)
        elif key3 in head:
            head = head.replace(key3, key3 + "\n" + body + ",", 1)
        else:
            key = '"info": {'
            head = head.replace(key, '"replacementStrings": [' + ",\n".join(json.dumps(r) for r in rs) + "],\n" + key, 1)
        head = skin_ui.add_definitions(head, lists)
        key2 = '"localComponentDefinitions": ['
        head = head.replace(key2, key2 + "\n" + ",\n".join(json.dumps({"key": n, "value": d}) for n, d in DEFS.items()) + ",", 1)
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(head + "[\n" + ",\n".join(json.dumps(t, indent=1) for t in tabs) + "\n]" + tail)
        # ENV: the knob rows 3-4 are banks 1-2 (user 2026-12-10): row 3 -> Q-Links 13-16, row 4 -> 9-12
        e = qmap[1]
        qmap[1] = {f"Q-Link {n}": -1 for n in range(1, 17)}
        for c in range(4):
            qmap[1][f"Q-Link {13 + c}"] = e[f"Q-Link {5 + c}"]
            qmap[1][f"Q-Link {9 + c}"] = e[f"Q-Link {1 + c}"]
        for m in ql["Screen Mode Q-Links"]["map"]:
            m["Q-Links"] = qmap[m["Tab"]]
            if m["Tab"] == 5:
                m["Bank Direction"] = "RowTopDown"   # the MATRIX rows are the banks (as the MPC)
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        for n in os.listdir(tmp):
            if n.lower().endswith(".png"):
                shutil.copy(os.path.join(tmp, n), OUT)
        lists.write_images()
        pictures()
        mx_pictures()
        mseg_skin.pictures(OUT, "ms", LIME, h=MS_H)   # the MSEG page's editor (user 2026-12-13)
        knob_pictures(KNOB_C)
        print(f"skin written to {OUT}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
