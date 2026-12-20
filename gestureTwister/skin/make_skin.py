#!/usr/bin/env python3
"""Make the hand-written skin of gestureTwister in skins/.

The two tabs (KNOBS, SETUP) come from ui.json through the SDK generator (tools/gen_ui.py); this script fills them:
the 4 x 4 grid of knob cells with the bank header and selector, the knob panel (MODE, DIVISION + its pop-up list,
CLEAR LOOP, TARGET, LEARN, POPULATE, TRACK and PARAM lists) and SETUP. Layouts as approved by the user
(notes/mpc-plugins/mockups/gesturetwister). Parameter indices come from build/params.json; geometry must match
src/GestureTwister.cpp and src/gt_params.h.

Run from the SDK root after a build, then build again:

    python3 tools/build.py plugins/gestureTwister
    python3 plugins/gestureTwister/skin/make_skin.py
    python3 tools/build.py plugins/gestureTwister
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
import search_skin   # noqa: E402  (user 2026-12-16: the PARAM list search)
from skin_ui import _entry, _label, _button, xypad, text_png   # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
SDK = os.path.dirname(os.path.dirname(PROJECT))
OUT = os.path.join(PROJECT, "skins")

AMBER, GREYB, DARK, LIGHT, FIELD = (0xd9, 0xa6, 0x4d), (0x3a, 0x3a, 0x3c), (0x1e, 0x1d, 0x1e), (0xe4, 0xe4, 0xe6), (0x2e, 0x2d, 0x33)
BG = (0x1e, 0x1d, 0x1e)
# the Twister colours of the cell states (Classic palette, notes/.../gesturetwister-decisions.md): REC 85, PLAY 53,
# idle bank 1-4 19 / 112 / 63 / 35
STATE_RGB = [(255, 0, 0), (6, 255, 0), (0, 186, 255), (133, 0, 255), (196, 255, 0), (0, 255, 93)]
CW, CH, X0, Y0, GX, GY = 305, 128, 14, 66, 10, 10   # cells (mockup A_knobs.png)
GUARD = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
         "displayString '' name '' value 0")
DIVS = ["1/64", "1/32T", "1/32", "1/16T", "1/16", "1/8T", "1/16D", "1/8", "1/4T", "1/8D", "1/4", "1/2T", "1/4D", "1/2",
        "1/2D", "1/1", "2/1"]
P = {}
PICS = {}   # file -> (w, h, text, bg, fg, size, border)


def prm(name):
    return f"Parameter {P[name]}"


def pic(name, w, h, text, bg, fg, size=24, border=None):
    PICS[name] = (w, h, text, bg, fg, size, border)
    return name


def image(nm, colour, rect, vis=None, img=""):
    return _entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": (img or "Invalid")}, rect, vis)


def name_label(nm, text, any_param, rect, px=24, colour="ffffffff", vis=None, just="left verticallyCentred"):
    """A fixed text (Text labels do not draw on the G2: a Name label with WithName)."""
    return _label(nm, f"WithName[{text}]/{prm(any_param)}", "Name", rect, px, colour, just, vis)


def value_label(nm, handle, rect, px=24, colour="ffffffff", just="left verticallyCentred", vis=None):
    return _label(nm, handle, "Value", rect, px, colour, just, vis)


def toggle(nm, param, text, rect, size=26):
    x, y, w, h = (int(v) for v in rect.split())
    on = pic(f"gt_{nm}_on.png", w, h, text, AMBER, DARK, size)
    off = pic(f"gt_{nm}_off.png", w, h, text, GREYB, LIGHT, size)
    return _button(nm, prm(param), on, off, 1, 1, rect)


def cell_box(k):
    """Cell background of state k: the colour at 28 % over the page, a 3 px border in the colour (mockup)."""
    name = f"gt_cell{k}.png"
    PICS[name] = ("cell", k)
    return name


def cells():
    out = []
    for c in range(16):
        r, col = divmod(c, 4)
        x, y = X0 + col * (CW + GX), Y0 + r * (CH + GY)
        colp = P["Cell Col 1"] + c
        for k in range(6):
            out.append(image(f"cbg{c}_{k}", "0", f"{x} {y} {CW} {CH}", vis=[f"IndexedEnabling/{k}/6/Parameter {colp}"], img=cell_box(k)))
        out.append(name_label(f"cn{c}", str(c + 1), "Seen", f"{x + 12} {y + 6} 60 30", 22, "ffffffff"))
        out.append(value_label(f"ctop{c}", f"Parameter {P['Cell Top 1'] + c}", f"{x + 80} {y + 6} {CW - 92} 30", 22, "ffffffff",
                               "right verticallyCentred"))
        # track line bright amber 40 px, parameter white 38 px (user 2026-12-11, second look on the MPC)
        out.append(value_label(f"cl1{c}", f"Parameter {P['Cell Track 1'] + c}", f"{x + 12} {y + 36} {CW - 24} 44", 40, "ffffb84d"))
        out.append(value_label(f"cl2{c}", f"Parameter {P['Cell Param 1'] + c}", f"{x + 12} {y + 80} {CW - 24} 44", 38, "ffffffff"))
        out.append(name_label(f"cnt{c}", "no target", "Seen", f"{x + 12} {y + 56} {CW - 24} 36", 24, "ffffffff",
                              vis=[f"IndexedEnabling/0/2/Parameter {P['Cell Tgt 1'] + c}"]))
        # the tap: a clear button ABOVE the labels (labels over buttons took the touches on the G2, driftMod 2026-11-29)
        clear = pic("gt_clear_cell.png", CW, CH, "", None, DARK)
        out.append(_button(f"cpick{c}", prm("Pick"), clear, clear, c + 1, 17, f"{x} {y} {CW} {CH}"))
    return out


def header():
    out = [value_label("bank", f"WithPrefix[BANK ]/{prm('Bank')}", f"{X0} 10 130 44", 34, "ffffffff"),
           name_label("follows", "follows the Twister", "Seen", f"{X0 + 130} 10 300 44", 22, "ffffffff")]
    for i in range(4):
        on = pic(f"gt_view{i}_on.png", 66, 44, str(i + 1), AMBER, DARK, 26)
        off = pic(f"gt_view{i}_off.png", 66, 44, str(i + 1), GREYB, LIGHT, 26)
        out.append(_button(f"view{i}", prm("Bank"), on, off, i, 4, f"{1280 - 14 - 4 * 74 + i * 74} 10 66 44"))
    return out


def panel(lists):
    """The knob panel over the grid (approved B_panel.png), while Panel Open = On."""
    op = f"IndexedEnabling/1/2/{prm('Panel Open')}"
    quant = f"IndexedEnabling/1/2/{prm('Mode')}"
    px0, py0, px1, py1 = 30, 6, 1250, 624
    box = pic("gt_panel_box.png", px1 - px0, py1 - py0, "", (0x24, 0x23, 0x26), DARK, border=AMBER)
    xim = pic("gt_close.png", 56, 44, "X", GREYB, LIGHT, 28)
    none, bars = skin_ui.bar_pictures(OUT, "gt")
    lx = px0 + 20
    # review GT-18: the full-page tap catcher is transparent: the 2 x 2 transparent picture (was a 1280 x 628 one)
    kids = [_button("pfull", prm("Panel Open"), none, none, 1, 2, "0 0 1280 628"),
            image("pbox", "0", f"{px0} {py0} {px1 - px0} {py1 - py0}", img=box),
            value_label("ptitle", prm("Panel Title"), f"{lx} {py0 + 10} 900 44", 34)]
    top = [name_label("pmode", "MODE", "Mode", f"{lx} 66 290 30"),
           _button("pfree", prm("Mode"), pic("gt_free_on.png", 140, 50, "FREE", AMBER, DARK, 26),
                   pic("gt_free_off.png", 140, 50, "FREE", GREYB, LIGHT, 26), 0, 2, f"{lx} 98 140 50"),
           _button("pquant", prm("Mode"), pic("gt_quant_on.png", 140, 50, "QUANT", AMBER, DARK, 26),
                   pic("gt_quant_off.png", 140, 50, "QUANT", GREYB, LIGHT, 26), 1, 2, f"{lx + 150} 98 140 50"),
           name_label("pdivn", "DIVISION", "Division", f"{lx} 160 290 30", vis=[quant]),
           image("pdivb", "0", f"{lx} 192 290 50", vis=[quant], img=pic("gt_field.png", 290, 50, "", FIELD, DARK)),
           value_label("pdivv", prm("Division"), f"{lx} 192 290 50", 30, just="horizontallyCentred verticallyCentred", vis=[quant]),
           _button("pdivo", prm("List Open"), pic("gt_clear_field.png", 290, 50, "", None, DARK),
                   pic("gt_clear_field.png", 290, 50, "", None, DARK), 1, 2, f"{lx} 192 290 50", [quant]),
           _button("pclr", prm("Clear Loop"), pic("gt_clr_on.png", 290, 54, "CLEAR LOOP", AMBER, DARK, 26),
                   pic("gt_clr_off.png", 290, 54, "CLEAR LOOP", GREYB, LIGHT, 26), 1, 1, f"{lx} 262 290 54"),
           name_label("ptgtn", "TARGET", "Target Track", f"{lx} 336 290 30"),
           image("ptgtb", "0", f"{lx} 368 290 74", img=pic("gt_tgt.png", 290, 74, "", FIELD, DARK)),
           value_label("ptgt1", prm("Target Track"), f"{lx + 12} 372 270 30", 22, "ffffffff"),
           value_label("ptgt2", prm("Target Param"), f"{lx + 12} 402 270 36", 28),
           _button("plrn", prm("Panel Learn"), pic("gt_plrn_on.png", 140, 54, "LEARN", AMBER, DARK, 26),
                   pic("gt_plrn_off.png", 140, 54, "LEARN", GREYB, LIGHT, 26), 1, 1, f"{lx} 460 140 54"),
           _button("ppop", prm("Populate"), pic("gt_ppop_on.png", 140, 54, "POPULATE", AMBER, DARK, 24),
                   pic("gt_ppop_off.png", 140, 54, "POPULATE", GREYB, LIGHT, 24), 1, 1, f"{lx + 150} 460 140 54")]
    # user 2026-12-16 (mockups/search_all/3): TRACK 4 rows, PAD / KG and LAYER under it
    tl, tu = skin_ui.finger_list("tr", "TRACK", P["Track Row 1"], P["Track Sel 1"], P["Track X"], P["TBar X0"],
                                 370, 66, 106, 380, 4, none, bars, [op], head_px=24)
    tgt_on, lay_on = f"IndexedEnabling/1/2/{prm('Target On')}", f"IndexedEnabling/1/2/{prm('Layer On')}"
    knobs = [knob("ptgtk", "Pad KG", "PAD / KG", f"360 336 {skin_ui.SLOT_W} {skin_ui.SLOT_H}", [tgt_on]),
             knob("playk", "Layer", "LAYER", f"360 456 {skin_ui.SLOT_W} {skin_ui.SLOT_H}", [lay_on])]
    srch, spics = search_skin.search_entries("sr", P, (860, 62, 250, 40), (1118, 62, 102, 40), "gt_none.png", img="gt")
    SEARCH_PICS.update(spics)
    srch.append(search_skin.no_match("sr", P, "790 162 426 52"))
    pl, pu = skin_ui.finger_list("pr", "PARAM", P["Param Row 1"], P["Param Sel 1"], P["Param X"], P["PBar X0"],
                                 780, 66, 106, 440, 9, none, bars, [op], head_px=24)
    xb = _button("px", prm("Panel Open"), xim, xim, 0, 2, f"{px1 - 70} {py0 + 10} 56 44")
    parts = kids + tu + pu + [xypad("pguard", GUARD, GUARD, "gt_none.png", "0 0 1280 628")] + tl + pl + top + knobs
    # user 2026-12-16: what the open keyboard covers hides while it is open (not the panel frame, PARAM, the guard)
    closed = f"IndexedEnabling/0/2/{prm('Search Open')}"
    for e in parts:
        nm = e["componentData"]["name"]
        if nm in ("pfull", "pbox", "pguard") or nm.startswith("pr_"):
            continue
        x, y, w, h = (float(v) for v in e["bounds"]["bounds"].split())
        if x < 636 and x + w > 20 and y < 418 and y + h > 52:
            b = e["bounds"]
            b["version"] = 2
            b["additionalInvalidatingHandles"] = list(b.get("additionalInvalidatingHandles", [])) + [closed]
    parts += srch + [xb]
    for e in parts:
        b = e["bounds"]
        b["version"] = 2
        b["additionalInvalidatingHandles"] = [op] + [h for h in b.get("additionalInvalidatingHandles", []) if h != op]
    out = lists._container("gt_panel", parts, "0 0 1280 628", [op], hide_qlink=True)
    out += lists.popup_panel("pdivlist", P["Division"], DIVS, 1, "DIVISION")
    return out


SEARCH_PICS = {}   # user 2026-12-16: the search keyboard's pictures (common/search_skin.py)


def knob(nm, param, title, rect, vis):
    """A kit knob (the knobUni definition comes from knob_definition(): no generated page uses a knob)."""
    e = _entry(nm, "knobUni", {"version": 1, "handleName": "Data"}, rect, vis)
    e["handle remapping"]["map"] = [{"key": "Data", "value": f"WithName[{title}]/{prm(param)}"}]
    e["bounds"]["acceptsHWFocus"] = "Yes"
    return e


def knob_definition(params, tmp):
    """The kit's knobUni definition and picture from a one-knob page (as gestureSeq)."""
    ui = {"kit": "mpc-red", "qlinkGroups": "rows", "style": {"muted": "ffffffff"}, "pages": [{"name": "K", "controls": [{"param": "Pad KG", "widget": "knob"}] + ["empty"] * 15}]}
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


def setup():
    lit = f"IndexedEnabling/1/2/{prm('Clear Lit')}"
    out = [toggle("learn", "Learn", "LEARN", "23 45 278 80", 32),
           image("clrg", "0", "23 145 278 80", img=pic("gt_clrall_off.png", 278, 80, "CLEAR ALL LOOPS", GREYB, LIGHT, 28)),
           image("clra", "0", "23 145 278 80", vis=[lit], img=pic("gt_clrall_on.png", 278, 80, "CLEAR ALL LOOPS", AMBER, DARK, 28)),
           xypad("clrt", f"ResetOnGestureEnd/{prm('Clear X')}", f"ResetOnGestureEnd/{prm('Clear Y')}", "gt_none.png", "23 145 278 80"),
           _button("resync", prm("Resync"), pic("gt_resync_on.png", 278, 80, "RESYNC RINGS", AMBER, DARK, 28),
                   pic("gt_resync_off.png", 278, 80, "RESYNC RINGS", GREYB, LIGHT, 28), 1, 1, "23 245 278 80")]
    for k, (title, param) in enumerate((("Twister", "Twister"), ("paramBridge", "paramBridge"), ("LEARN", "Learn State"))):
        y = 60 + 100 * k
        out.append(name_label(f"st{k}n", title, param, f"343 {y - 10} 600 30", 24, "ffffffff"))
        out.append(value_label(f"st{k}v", prm(param), f"343 {y + 20} 900 40", 32))
    return out


def seen():
    return [value_label("seen", prm("Seen"), "1200 616 30 12", 12, "00000000")]


def pictures():
    for n, a in PICS.items():
        if a[0] == "cell":
            k = a[1]
            c = STATE_RGB[k]
            fill = tuple(int(BG[i] * 0.72 + c[i] * 0.28) for i in range(3))
            im = Image.new("RGBA", (CW, CH), fill + (255,))
            ImageDraw.Draw(im).rectangle([1, 1, CW - 2, CH - 2], outline=c + (255,), width=3)
            im.save(os.path.join(OUT, n))
        else:
            text_png(os.path.join(OUT, n), *a)
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(OUT, "gt_none.png"))


def main():
    params = os.path.join(PROJECT, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("build/params.json is missing: build the plugin first")
    for p in json.load(open(params))["params"]:
        P[p["name"]] = p["index"]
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
        lists = skin_ui.Lists(OUT, "gt", P["List Open"], 2)
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        knobs, setup_tab = tabs
        skin_ui.add_to_tab(knobs, header() + cells() + panel(lists) + seen())
        skin_ui.add_to_tab(setup_tab, setup() + seen())
        for n, t in enumerate(tabs):
            t["fnKeyIndex"], t["fnKeySubIndex"] = n, 0
            t["qlinkBoundsData"] = []
        rs = [{"key": prm("Bank"), "value": ["1", "2", "3", "4"]},
              {"key": prm("Mode"), "value": ["FREE", "QUANT"]},
              {"key": prm("Division"), "value": DIVS}]
        rs += [{"key": prm(n), "value": ["Off", "On"]} for n in ("Learn", "Panel Learn", "Populate", "Panel Open", "Clear Loop",
                                                                 "Resync")]
        body = ",\n".join(json.dumps(r) for r in rs)
        if '"replacementStrings": []' in head:
            head = head.replace('"replacementStrings": []', '"replacementStrings": [\n' + body + "]", 1)
        else:
            head = head.replace('"info": {', '"replacementStrings": [' + body + "],\n" + '"info": {', 1)
        if '"key": "knobUni"' not in head:   # user 2026-12-16: PAD / KG and LAYER knobs
            key = '"localComponentDefinitions": ['
            assert head.count(key) == 1
            head = head.replace(key, key + "\n" + knob_definition(params, tmp) + ",", 1)
        head = skin_ui.add_definitions(head, lists)
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(head + "[\n" + ",\n".join(json.dumps(t, indent=1) for t in tabs) + "\n]" + tail)
        # Q-Links: none on the grid (decision); the panel's four, top to bottom MODE, DIVISION, PARAM PAGE, PARAM (one bank, the
        # top row of the 4 x 4 map = the G2's 4 knobs with RowTopDown); they act only while the panel is open (plugin)
        for m in ql["Screen Mode Q-Links"]["map"]:
            m["Q-Links"] = {f"Q-Link {n}": -1 for n in range(1, 17)}
            m["Bank Direction"] = "RowTopDown"
            if m["Tab"] == 1:
                for k, name in enumerate(("Mode", "Division", "Param Page", "Param")):   # knob 3: TRACK -> PARAM PAGE (user 2026-12-11)
                    m["Q-Links"][f"Q-Link {13 + k}"] = P[name]
                m["Q-Links"]["Q-Link 9"] = P["Pad KG"]   # user 2026-12-16: bank 2, knob 1
                m["Q-Links"]["Q-Link 10"] = P["Layer"]   # bank 2, knob 2
        ql["Program Mode Q-Links"] = {f"Q-Link {n}": -1 for n in range(1, 17)}
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        lists.write_images()
        pictures()
        search_skin.write_pictures(OUT, SEARCH_PICS, text_png)   # user 2026-12-16
        print(f"skin written to {OUT}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
    skin_ui.touch_pass(OUT)   # 48 px touch areas (user 2026-12-19, review DM-9 / GT-19)
