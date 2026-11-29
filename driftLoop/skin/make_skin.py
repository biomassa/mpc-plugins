#!/usr/bin/env python3
"""Make the hand-written skin of driftLoop in skins/.

The VOICE and SETUP pages come from ui.json through the SDK generator (tools/gen_ui.py). This script puts the
PLAY page in front of them: header, waveform (film-strip columns), voice field, sample list panel.
Parameter indices are looked up by name in build/params.json. Geometry must match src/DriftLoop.cpp.

Run from the SDK root after a build (it needs build/params.json), then build again:

    python3 tools/build.py plugins/driftLoop
    python3 plugins/driftLoop/skin/make_skin.py
    python3 tools/build.py plugins/driftLoop
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "common"))
import skin_ui   # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
SDK = os.path.dirname(os.path.dirname(PROJECT))
OUT = os.path.join(PROJECT, "skins")

# ---- geometry (must match src/DriftLoop.cpp) ----------------------------------------------------
BG = "ff1e1d1e"
HX, HY, HH = 40, 2, 44                     # header
WX, WY, WW, WH = 40, 52, 1200, 160         # waveform
COLS, COLW, LEVELS = 240, 5, 40
FX, FY, FW, FH = 40, 232, 1200, 380        # field
MARK, RING = 64, 80
PADM = 16                                  # touch pads reach this far past the edges (kPadM)
LX, LY, LW = 300, 64, 680                  # list panel
LIST_ROWS, LPITCH, LROWH = 10, 46, 42
LROWS_Y = LY + 56
VOICE_C = [(0xd9, 0xa6, 0x4d), (0x4d, 0xc8, 0xd9), (0xd9, 0x4d, 0xb8), (0x9c, 0xd9, 0x4d)]   # amber, cyan, magenta, lime
GREY, WHITE = "ff8a8885", "ffffffff"
FIXED_MID = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0.5 "
             "displayString '' name '' value 0.5")
GUARD = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
         "displayString '' name '' value 0")

P = {}


def prm(name):
    return f"Parameter {P[name]}"


def hexa(c, a=0xff):
    return f"{a:02x}{c[0]:02x}{c[1]:02x}{c[2]:02x}"


def bounds(rect, vis=None):
    b = {"version": 2 if vis else 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show",
         "whenVisible": "Always", "boundsType": "Absolute", "bounds": rect}
    if vis:
        b["additionalInvalidatingHandles"] = list(vis)
    return b


def entry(name, wtype, data, rect, vis=None):
    return {"version": 2, "componentData": {"version": 1, "name": name, "type": wtype, "data": data},
            "handle remapping": {"version": 1, "map": []}, "bounds": bounds(rect, vis)}


def text_style(h, colour, just="left verticallyCentred", style="Regular"):
    return {"version": 1, "font": {"version": 1, "name": "Titillium Web", "style": style, "height": float(h)},
            "colour": colour, "justification": just, "case": "Original"}


def label(nm, kind, handle, rect, h, colour, just="left verticallyCentred", vis=None, style="Regular"):
    return entry(nm, "Label", {"version": 1, "textStyle": text_style(h, colour, just, style), "type": kind,
                               "handleName": handle}, rect, vis)


def image(nm, colour, rect, vis=None, img=""):
    return entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": img}, rect, vis)


def xypad(nm, xh, yh, img, rect, vis=None):
    return entry(nm, "XYPad", {"version": 1, "xPositionHandle": xh, "yPositionHandle": yh, "image": img}, rect, vis)


def button(nm, handle, on_img, off_img, bid, n, rect, vis=None):
    return entry(nm, "Button", {"version": 2, "onImage": on_img, "offImage": off_img, "buttonId": bid,
                                "numButtonsInGroup": n, "handleName": handle, "gestureBehaviour": "Instant"}, rect, vis)


def focus_is(v):
    return f"IndexedEnabling/{v}/4/{prm('Voice')}"


def list_panel(tag):
    """The sample list panel (finger scroll, tap = load, X = close), shown while List Open. PLAY and VOICE."""
    out = []
    lopen = f"IndexedEnabling/1/2/{prm('List Open')}"
    V = [lopen]
    out.append(image(f"lbg{tag}", "ff26262a", f"{LX} {LY} {LW} {LIST_ROWS * LPITCH + 80}", V))
    out.append(xypad(f"lguard{tag}", GUARD, GUARD, "dl_none.png", f"{LX} {LY} {LW} {LIST_ROWS * LPITCH + 80}", V))
    # the folder shown (or a short note: a file that cannot be loaded)
    out.append(label(f"ltitle{tag}", "Value", prm("List Title"), f"{LX + 16} {LY + 6} {LW - 96} 40", 28, GREY, vis=V))
    for r in range(LIST_ROWS):
        y = LROWS_Y + r * LPITCH
        sel = f"IndexedEnabling/1/2/{prm(f'Row Sel {r + 1}')}"
        out.append(image(f"lr{r}", "ff303034", f"{LX + 12} {y} {LW - 40} {LROWH}", V))
        out.append(label(f"lt{r}", "Value", prm(f"Row {r + 1}"), f"{LX + 24} {y} {LW - 60} {LROWH}", 28, WHITE, vis=V))
        out.append(image(f"lh{r}", "ffd9a64d", f"{LX + 12} {y} {LW - 40} {LROWH}", V + [sel]))
        out.append(label(f"ltd{r}", "Value", prm(f"Row {r + 1}"), f"{LX + 24} {y} {LW - 60} {LROWH}", 28, BG, vis=V + [sel]))
    lh = LIST_ROWS * LPITCH - 4
    out.append(xypad(f"lpos{tag}", FIXED_MID, f"Invert/{prm('List Pos')}", "dl_lbar.png", f"{LX + LW - 22} {LROWS_Y} 8 {lh}", V))
    out.append(xypad(f"ltouch{tag}", f"ResetOnGestureEnd/{prm('List X')}", f"ResetOnGestureEnd/{prm('List Y')}", "dl_none.png",
                   f"{LX + 12 - PADM} {LROWS_Y} {LW - 40 + PADM} {LIST_ROWS * LPITCH + 16}", V))
    out.append(button(f"lclose{tag}", prm("List Open"), "dl_x.png", "dl_x.png", 1, 1, f"{LX + LW - 64} {LY + 6} 52 44", V))
    # as the seqs' pop-up panels: one full-page container, version 4 with hideQLinkBounds (measured on the G2: no
    # Q-Link frame over it while it is shown); the parts keep their own visibility
    name = f"dlListPanel{tag}"
    DEFS[name] = {"version": 4, "actions": [],
                  "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": "0", "image": ""},
                                     "unfocussed": {"version": 1, "colour": "0", "image": ""}},
                  "ignoreMousePresses": False, "disableCoarseDataWheel": True, "repeats": 1, "hideQLinkBounds": True,
                  "componentsData": out}
    e = entry(name, name, {"version": 1, "handleName": "Data"}, "0 0 1280 628", V)
    e["bounds"]["acceptsHWFocus"] = "Children"
    return [e]


DEFS = {}


# PLAY header reset buttons (user 2026-11-29): VARI "1x" right of the speed text; STRETCH "P 1x" left of the pitch / time
# text and "T 1x" right of it. Dark grey like FWD / REV / PING; lit in the voice's colour while the value is at 1x / 0 c.
RST_W = 64
RST_X = (HX + 520 - RST_W - 6, 900 - RST_W - 10)          # left of the text, right of the text (before FWD)
RESETS = (("1x", "Reset Speed", "At 1x Speed", 0, 1), ("P 1x", "Reset Pitch", "At 1x Pitch", 1, 0), ("T 1x", "Reset Time", "At 1x Time", 1, 1))


def reset_buttons():
    out = []
    for text, trig, at1, mode, side in RESETS:
        tag = text.replace(" ", "")
        x = RST_X[side]
        rect = f"{x} {HY + 2} {RST_W} 40"
        inmode = f"IndexedEnabling/{mode}/2/{prm('Stretch')}"
        out.append(image(f"r{tag}off", "0", rect, vis=[inmode, f"IndexedEnabling/0/2/{prm(at1)}"], img=f"dl_rst{tag}_off.png"))
        for v in range(4):
            out.append(image(f"r{tag}on{v}", "0", rect, vis=[inmode, f"IndexedEnabling/1/2/{prm(at1)}", focus_is(v)], img=f"dl_rst{tag}_on{v}.png"))
        out.append(button(f"r{tag}tap", prm(trig), "dl_none.png", "dl_none.png", 1, 1, rect, vis=[inmode]))
    return out


def play_tab():
    c = []
    lopen = f"IndexedEnabling/1/2/{prm('List Open')}"
    # ---- header: V#, sample name (tap = list), speed (drag), direction buttons; in the focused voice's colour
    for v in range(4):
        col = hexa(VOICE_C[v])
        c.append(label(f"hv{v}", "Name", f"WithName[V{v + 1}]/{prm('Voice')}", f"{HX} {HY} 70 {HH}", 34, col,
                       vis=[focus_is(v)], style="SemiBold"))
        c.append(label(f"hs{v}", "Value", prm("Sample"), f"{HX + 80} {HY} 420 {HH}", 30, col, vis=[focus_is(v)]))
        # speed text (user 2026-11-29): VARI "+386.3c x1.250", STRETCH "+386.3c  T 0.50x" (own display parameter)
        c.append(label(f"hp{v}", "Value", prm("Header Speed"), f"{HX + 520} {HY} 330 {HH}", 30, col, vis=[focus_is(v)]))
    # ---- waveform
    c.append(image("wbg", "ff141414", f"{WX} {WY} {WW} {WH}"))
    for k in range(COLS):
        c.append(entry(f"w{k}", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "dl_wave.png",
                                          "numFrames": 4 * LEVELS, "handleName": prm(f"W{k}")},
                       f"{WX + k * COLW} {WY} {COLW} {WH}"))
    # out-of-loop shade: a 1200 px picture whose right (left) edge sits on the start (end) marker
    c.append(xypad("shadel", prm("Mark Start"), FIXED_MID, "dl_shade.png", f"{WX - WW} {WY} {2 * WW} {WH}"))
    c.append(xypad("shader", prm("Mark End"), FIXED_MID, "dl_shade.png", f"{WX} {WY} {2 * WW} {WH}"))
    c.append(image("wmaskl", BG, f"0 {WY} {WX} {WH}"))
    c.append(image("wmaskr", BG, f"{WX + WW} {WY} {1280 - WX - WW} {WH}"))
    # start / end lines (3 px: pad width WW + 3 puts the left edge at value * WW) and the playhead (2 px)
    c.append(xypad("mks", prm("Mark Start"), FIXED_MID, "dl_mark.png", f"{WX - 1} {WY} {WW + 3} {WH}"))
    c.append(xypad("mke", prm("Mark End"), FIXED_MID, "dl_mark.png", f"{WX - 2} {WY} {WW + 3} {WH}"))
    # playhead of the focused voice (user 2026-11-29): a line under the waveform that grows from the left edge
    # (measured: a playhead over the waveform made the MPC redraw its 240 film strips, 40 % of a core)
    c += head_bars("p", prm("Playhead"), WX, WY + WH + 4, WW)
    # ---- field
    c.append(image("fbg", "ff242426", f"{FX} {FY} {FW} {FH}"))
    c.append(image("fcentre", "ff2e2e30", f"{FX + FW // 2} {FY} 1 {FH}"))
    c.append(label("fl", "Name", f"WithName[L]/{prm('Voice')}", f"{FX + 6} {FY + FH - 30} 30 28", 22, GREY))
    c.append(label("fr", "Name", f"WithName[R]/{prm('Voice')}", f"{FX + FW - 30} {FY + FH - 30} 30 28", 22, GREY))
    for v in range(4):
        x, y = prm(f"V{v + 1} Pan"), prm(f"V{v + 1} Level")
        c.append(xypad(f"ring{v}", x, y, f"dl_ring{v}.png", f"{FX - 8} {FY - 8} {FW + 16} {FH + 16}", vis=[focus_is(v)]))
        c.append(xypad(f"dim{v}", x, y, f"dl_dim{v}.png", f"{FX} {FY} {FW} {FH}", vis=[f"IndexedEnabling/0/2/{prm(f'On {v + 1}')}"]))
        c.append(xypad(f"lit{v}", x, y, f"dl_lit{v}.png", f"{FX} {FY} {FW} {FH}", vis=[f"IndexedEnabling/1/2/{prm(f'On {v + 1}')}"]))
        # gesture recorder (user 2026-11-29): red ring while its pad records, dashed ring while the gesture plays
        gs = prm(f"G{v + 1} State")
        c.append(xypad(f"grec{v}", x, y, "dl_grec.png", f"{FX - 16} {FY - 16} {FW + 32} {FH + 32}", vis=[f"IndexedEnabling/1/3/{gs}"]))
        c.append(xypad(f"gply{v}", x, y, "dl_gplay.png", f"{FX - 16} {FY - 16} {FW + 32} {FH + 32}", vis=[f"IndexedEnabling/2/3/{gs}"]))
    # ---- touch: a guard over the page, then the touch surfaces (values back to 0 when the finger lifts)
    c.append(xypad("guard", GUARD, GUARD, "dl_none.png", "0 0 1280 628"))
    c.append(xypad("tfield", f"ResetOnGestureEnd/{prm('Field X')}", f"ResetOnGestureEnd/{prm('Field Y')}", "dl_none.png",
                   f"{FX - PADM} {FY - PADM} {FW + 2 * PADM} {FH + 2 * PADM}"))
    c.append(xypad("twave", f"ResetOnGestureEnd/{prm('Wave X')}", f"ResetOnGestureEnd/{prm('Wave Y')}", "dl_none.png",
                   f"{WX - PADM} {WY - 4} {WW + 2 * PADM} {WH + 4 + PADM}"))
    # header controls on top: sample name opens the list, speed drags, direction buttons
    c.append(button("hsopen", prm("List Open"), "dl_none.png", "dl_none.png", 1, 1, f"{HX + 80} {HY} 420 {HH}"))
    c.append(entry("hpdrag", "Knob", {"version": 3, "knobType": "FilmStrip", "filmStrip": "dl_none2.png", "numFrames": 2,
                                      "invert": False, "dragOrientation": "Horizontal", "handleName": prm("Speed")},
                   f"{HX + 520} {HY} {RST_X[1] - HX - 520 - 6} {HH}"))
    c += reset_buttons()
    for k, t in enumerate(("FWD", "REV", "PING")):
        c.append(button(f"dir{k}", prm("Direction"), f"dl_dir{k}_on.png", f"dl_dir{k}_off.png", k, 3,
                        f"{900 + k * 114} {HY + 2} 108 40"))
    c += list_panel("")
    root = {"version": 2, "actions": [],
            "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": BG, "image": ""},
                               "unfocussed": {"version": 1, "colour": BG, "image": ""}},
            "ignoreMousePresses": False, "disableCoarseDataWheel": False, "componentsData": c}
    return {"version": 1, "tabName": "PLAY", "fnKeyIndex": 0, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": []}


EX, EY, EW, EH = 40, 64, 1200, 320        # envelope canvas (kEnvW / kEnvH)
ECOLS, ECOLW, ELEVELS, EPTS, HANDLE = 150, 8, 80, 16, 28
RATES = ("1/8", "1/4", "1/2", "1", "2", "4", "8")


def slot(nm, ctype, handle, x, y, vis=None):
    """A generated kit control (faderUni, knobUni ...) as a selectable slot: touch selects it and banks its Q-Link,
    the data wheel edits it, double tap opens the overlay (user 2026-11-29)."""
    e = {"version": 2, "componentData": {"version": 1, "name": nm, "type": ctype, "data": {"version": 1, "handleName": "Data"}},
         "handle remapping": {"version": 1, "map": [{"key": "Data", "value": handle}]},
         "bounds": {"version": 2 if vis else 1, "acceptsHWFocus": "Yes", "showWhenDataModelInvalid": "Hide", "whenVisible": "Always",
                    "boundsType": "Absolute", "bounds": f"{x} {y} 278 107"}}
    if vis:
        e["bounds"]["additionalInvalidatingHandles"] = list(vis)
    return e


def voice_buttons(tag, y=8, x0=None):
    """User 2026-11-29: V1-V4 buttons (100 x 32) at the top left (AMP ENV, PAN ENV, VOICE); a tap focuses that voice. The text
    is in the pictures (labels on top of buttons take the touches on the G2, measured 2026-11-29). FX pages: top right
    (x0 = 700, user 2026-11-29), because the On/Off buttons sit above the blocks there."""
    x0 = EX if x0 is None else x0
    return [button(f"vb{tag}{v}", prm("Voice"), f"dl_vb{v}_on.png", f"dl_vb{v}_off.png", v, 4, f"{x0 + v * 108} {y} 100 32")
            for v in range(4)]


# FX pages (user 2026-11-29): On/Off touch buttons above their blocks (text in the picture; On = filled amber, dark text;
# Off = dark grey, grey text), 100 x 32 at y 1. Blocks in Q-Link columns 1-2.
FX_BUTTONS = {"FX 1": [("FILTER", "Filter On", 0, 0), ("DRIVE", "Drive On", 1, 0)],
              "FX 2": [("CRUSH", "Crush On", 0, 0), ("SRR", "SRR On", 0, 1), ("AM", "AM On", 1, 0)],
              "FX 3": [("DELAY", "Delay On", 0, 0)]}


SEG_PICS = []   # (file, width, height, text, on) made by pictures()


def segments_with_text(head, tab):
    """User 2026-11-29: the generator's segment captions are Text labels, which the G2 does not draw. Each segment switch
    gets its own copy of the radio component with the words in the button pictures (On = filled amber + dark text, Off =
    dark grey + grey text, as the ON/OFF buttons); the Text captions are removed."""
    cd = tab["componentDefinition"]["componentsData"]
    caps = {}
    for e in cd:
        d = e["componentData"]
        if d["type"] == "Label" and d["data"].get("type") == "Text" and " seg " in d["name"]:
            nm, k = d["name"].rsplit(" seg ", 1)
            caps.setdefault(nm, {})[int(k)] = d["data"]["text"]
    for e in cd:
        d = e["componentData"]
        if d["type"] not in ("radio2", "radio3") or d["name"] not in caps:
            continue
        idx = int(e["handle remapping"]["map"][0]["value"].split()[-1])
        rd = json.loads(json.dumps(component_def(head, d["type"])))
        bw = next(int(float(b["bounds"]["bounds"].split()[2])) for b in rd["componentsData"] if b["componentData"]["type"] == "Button")
        size = 20 if bw < 100 else 22   # one size per switch: the largest at which every word fits (6 px margin each side)
        while size > 12 and any(skin_ui._text_w(t.upper(), size) > bw - 12 for t in caps[d["name"]].values()):
            size -= 1
        for b in rd["componentsData"]:
            if b["componentData"]["type"] != "Button":
                continue
            k = b["componentData"]["data"]["buttonId"]
            w, h = (int(float(v)) for v in b["bounds"]["bounds"].split()[2:])
            text = caps[d["name"]][k].upper()
            for on in (True, False):
                f = f"dl_seg{idx}_{k}_{'on' if on else 'off'}.png"
                SEG_PICS.append((f, w, h, text, on, size))
                b["componentData"]["data"]["onImage" if on else "offImage"] = f
        DEFS[f"seg{idx}"] = rd
        d["type"] = f"seg{idx}"
    tab["componentDefinition"]["componentsData"] = [
        e for e in cd if not (e["componentData"]["type"] == "Label" and e["componentData"]["data"].get("type") == "Text"
                              and " seg " in e["componentData"]["name"])]


def fx_buttons(page):
    out = []
    for text, param, col, k in FX_BUTTONS[page]:
        x, _ = skin_ui.slot_xy(col)
        out.append(button(f"fxon{text}", prm(param), f"dl_on_{text}.png", f"dl_off_{text}.png", 1, 1, f"{x + 15 + k * 108} 1 100 32"))
    return out


def head_bars(tag, handle, x, y, w):
    """User 2026-11-29: the playhead as an 8 x 8 px square that moves along its own strip under the waveform / the
    envelope: pure white while the focused voice plays, grey while it is off (the position still moves, as Ghost).
    The XYPad is w + 8 px wide, so the square's centre sits at x + value * w. The page's touch guard (later in the
    paint order) keeps touches off it. (Measured: a playhead over the film-strip area made the MPC redraw it.)"""
    rect = f"{x - 4} {y} {w + 8} 8"
    return [xypad(f"hbr{tag}", handle, FIXED_MID, "dl_hsq_r.png", rect, vis=[f"IndexedEnabling/1/2/{prm('Focus On')}"]),
            xypad(f"hbg{tag}", handle, FIXED_MID, "dl_hsq_g.png", rect, vis=[f"IndexedEnabling/0/2/{prm('Focus On')}"])]


def env_page(kind, fn):
    """User 2026-11-29: AMP ENV (kind 0) and PAN ENV (kind 1) show the focused voice (mirror parameters "AE ..." /
    "PE ..."), in its colour; V1-V4 buttons change the focus. Editing as before: tap = add, drag = move, double tap =
    remove. The playhead is a line under the canvas."""
    c = []
    e = "AE " if kind == 0 else "PE "
    t = f"m{kind}"
    c += voice_buttons(t)
    c.append(image(f"ebg{t}", "ff141414", f"{EX} {EY} {EW} {EH}"))
    for k in (1, 2, 3):
        c.append(image(f"egrid{t}{k}", "ff3a3a3c" if (kind and k == 2) else "ff2a2a2c", f"{EX} {EY + EH * k // 4} {EW} 1"))
    strip = "dl_envm.png" if kind == 0 else "dl_panm.png"
    for k in range(ECOLS):
        c.append(entry(f"ec{t}_{k}", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": strip,
                                               "numFrames": 4 * ELEVELS, "handleName": prm(f"{e}C{k}")},
                       f"{EX + k * ECOLW} {EY} {ECOLW} {EH}"))
    cnt = prm(e + "Points")
    for v in range(4):
        for k in range(EPTS):
            vis = [focus_is(v)] + ([] if k < 2 else [f"RangedEnabling/{k - 1}/14/15/{cnt}"])
            c.append(xypad(f"ept{t}_{v}_{k}", prm(f"{e}X{k}"), prm(f"{e}Y{k}"), f"dl_handle{v}.png",
                           f"{EX - HANDLE // 2} {EY - HANDLE // 2} {EW + HANDLE} {EH + HANDLE}", vis))
    if kind == 1:   # stereo sample: dimmed, with a note (still editable)
        st = [f"IndexedEnabling/1/2/{prm('PE Stereo')}"]
        c.append(image(f"est{t}", "b01e1d1e", f"{EX} {EY} {EW} {EH}", st))
        c.append(label(f"estl{t}", "Name", f"WithName[STEREO SAMPLE: PAN ENV OFF]/{prm('PE Stereo')}",
                       f"{EX} {EY + EH // 2 - 30} {EW} 60", 34, WHITE, "horizontallyCentred verticallyCentred", vis=st))
    c += head_bars(t, prm(e + "Head"), EX, EY + EH + 2, EW)   # y 386-394 (the buttons start at 396)
    c.append(xypad(f"eguard{t}", GUARD, GUARD, "dl_none.png", f"0 {EY - 12} 1280 {628 - EY + 12}"))
    c.append(xypad(f"etouch{t}", f"ResetOnGestureEnd/{prm(e + 'Touch X')}", f"ResetOnGestureEnd/{prm(e + 'Touch Y')}", "dl_none.png",
                   f"{EX - PADM} {EY - PADM} {EW + 2 * PADM} {EH + 2 * PADM}"))
    by = EY + EH + 12
    sync = prm(e + "Sync")
    loop_v, free_v = [f"IndexedEnabling/0/2/{sync}"], [f"IndexedEnabling/1/2/{sync}"]
    for k in range(2):
        c.append(button(f"esync{t}_{k}", sync, f"dl_sync{k}_on.png", f"dl_sync{k}_off.png", k, 2, f"{EX + k * 128} {by} 120 56"))
    for k in range(len(RATES)):
        c.append(button(f"erate{t}_{k}", prm(e + "Rate"), f"dl_rate{k}_on.png", f"dl_rate{k}_off.png", k, 7,
                        f"{EX + 290 + k * 108} {by} 100 56", loop_v))
    sy = by + 64
    rt = prm(e + "Rate/Time")
    c.append(slot(f"srate{t}", "knobUni", f"WithName[RATE]/{rt}", skin_ui.SLOT_X[0], sy, loop_v))
    c.append(slot(f"stime{t}", "faderUni", f"WithName[TIME]/{rt}", skin_ui.SLOT_X[0], sy, free_v))
    if kind == 0:
        c.append(slot(f"satt{t}", "faderUni", f"WithName[PAD ATTACK]/{prm('Pad Att')}", skin_ui.SLOT_X[1], sy))
        c.append(slot(f"srel{t}", "faderUni", f"WithName[PAD RELEASE]/{prm('Pad Rel')}", skin_ui.SLOT_X[2], sy))
    c.append(button(f"eclr{t}", prm(f"{e}Clear"), "dl_clear.png", "dl_clear.png", 1, 1, f"{skin_ui.SLOT_X[3] + 15} {sy + 24} 248 60"))
    root = {"version": 2, "actions": [],
            "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": BG, "image": ""},
                               "unfocussed": {"version": 1, "colour": BG, "image": ""}},
            "ignoreMousePresses": False, "disableCoarseDataWheel": False, "componentsData": c}
    return {"version": 1, "tabName": "AMP ENV" if kind == 0 else "PAN ENV", "fnKeyIndex": fn, "fnKeySubIndex": 0,
            "componentDefinition": root, "qlinkBoundsData": []}


def pictures():
    # waveform columns: frame = colour * LEVELS + height; bar 4 px wide, centred, height from the peak
    strip = Image.new("RGBA", (COLW, WH * 4 * LEVELS), (0, 0, 0, 0))
    d = ImageDraw.Draw(strip)
    for v in range(4):
        for h in range(LEVELS):
            top = (v * LEVELS + h) * WH
            half = max(1, round(h / (LEVELS - 1) * (WH / 2 - 4)))
            d.rectangle([0, top + WH // 2 - half, COLW - 2, top + WH // 2 + half - 1], fill=VOICE_C[v] + (255,))
    strip.save(os.path.join(OUT, "dl_wave.png"))
    Image.new("RGBA", (WW, WH), (0x1e, 0x1d, 0x1e, 0xb0)).save(os.path.join(OUT, "dl_shade.png"))
    Image.new("RGBA", (3, WH), (0xff, 0xff, 0xff, 0xff)).save(os.path.join(OUT, "dl_mark.png"))
    for v in range(4):
        full = VOICE_C[v]
        lit = tuple(min(255, int(x * 0.5 + 255 * 0.5)) for x in full)   # light tint of the voice colour on the bars
        Image.new("RGBA", (3, WH), lit + (0xff,)).save(os.path.join(OUT, f"dl_phl{v}.png"))
        Image.new("RGBA", (3, WH), (0x8a, 0x88, 0x85, 0x90)).save(os.path.join(OUT, f"dl_phd{v}.png"))
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(OUT, "dl_none.png"))
    Image.new("RGBA", (2, 4), (0, 0, 0, 0)).save(os.path.join(OUT, "dl_none2.png"))
    Image.new("RGBA", (8, 40), (0x8a, 0x88, 0x85, 0xff)).save(os.path.join(OUT, "dl_lbar.png"))
    skin_ui.text_png(os.path.join(OUT, "dl_x.png"), 52, 44, "X", (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 30)
    for k, t in enumerate(("FWD", "REV", "PING")):
        skin_ui.text_png(os.path.join(OUT, f"dl_dir{k}_on.png"), 108, 40, t, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 24)
        skin_ui.text_png(os.path.join(OUT, f"dl_dir{k}_off.png"), 108, 40, t, (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 24)
    # envelope columns: frame k = filled to k / (ELEVELS - 1) of the height, voice colour at 35 % with a 3 px line on top
    for v in range(4):
        st = Image.new("RGBA", (ECOLW, EH * ELEVELS), (0, 0, 0, 0))
        d = ImageDraw.Draw(st)
        for k in range(ELEVELS):
            top = k * EH
            hpx = round(k / (ELEVELS - 1) * (EH - 3))
            y0 = top + EH - 3 - hpx
            if y0 + 3 <= top + EH - 1:
                d.rectangle([0, y0 + 3, ECOLW - 1, top + EH - 1], fill=VOICE_C[v] + (0x59,))
            d.rectangle([0, y0, ECOLW - 1, y0 + 2], fill=VOICE_C[v] + (0xff,))
        st.save(os.path.join(OUT, f"dl_env{v}.png"))
        im = Image.new("RGBA", (HANDLE, HANDLE), (0, 0, 0, 0))
        ImageDraw.Draw(im).ellipse([2, 2, HANDLE - 3, HANDLE - 3], fill=(0x1e, 0x1d, 0x1e, 0xff), outline=VOICE_C[v] + (0xff,), width=4)
        im.save(os.path.join(OUT, f"dl_handle{v}.png"))
    # pan envelope columns (user 2026-11-29: through the centre, bipolar): fill between the centre and the value
    for v in range(4):
        st = Image.new("RGBA", (ECOLW, EH * ELEVELS), (0, 0, 0, 0))
        d = ImageDraw.Draw(st)
        mid = EH // 2
        for k in range(ELEVELS):
            top = k * EH
            yv = top + EH - 2 - round(k / (ELEVELS - 1) * (EH - 3))   # line top
            ym = top + mid
            lo, hi = sorted((yv + 1, ym))
            if hi > lo:
                d.rectangle([0, lo, ECOLW - 1, hi], fill=VOICE_C[v] + (0x59,))
            d.rectangle([0, yv - 1, ECOLW - 1, yv + 1], fill=VOICE_C[v] + (0xff,))
        st.save(os.path.join(OUT, f"dl_pan{v}.png"))
    Image.new("RGBA", (3, EH), (0xe8, 0xe6, 0xdf, 0xc0)).save(os.path.join(OUT, "dl_ehead.png"))
    # playhead squares (user 2026-11-29): 8 x 8, pure white (as bright as possible) while playing, grey while off
    Image.new("RGBA", (8, 8), (0xff, 0xff, 0xff, 0xff)).save(os.path.join(OUT, "dl_hsq_r.png"))
    Image.new("RGBA", (8, 8), (0x8a, 0x88, 0x85, 0xff)).save(os.path.join(OUT, "dl_hsq_g.png"))
    # AMP ENV / PAN ENV columns: the 4 voice strips one under the other (frame = voice x levels + level)
    for name in ("env", "pan"):
        parts = [Image.open(os.path.join(OUT, f"dl_{name}{v}.png")) for v in range(4)]
        m = Image.new("RGBA", (parts[0].width, sum(pp.height for pp in parts)), (0, 0, 0, 0))
        for v, pp in enumerate(parts):
            m.paste(pp, (0, v * parts[0].height))
        m.save(os.path.join(OUT, f"dl_{name}m.png"))
    # V1-V4 buttons (user 2026-11-29): the focused voice filled with its colour, dark text; the others dark grey,
    # text in their own colour
    for v in range(4):
        skin_ui.text_png(os.path.join(OUT, f"dl_vb{v}_on.png"), 100, 32, f"V{v + 1}", VOICE_C[v], (0x1e, 0x1d, 0x1e), 26)
        skin_ui.text_png(os.path.join(OUT, f"dl_vb{v}_off.png"), 100, 32, f"V{v + 1}", (0x3a, 0x3a, 0x3c), VOICE_C[v], 26)
    for f, w, h, text, on, size in SEG_PICS:   # segment switches with their words (user 2026-11-29)
        if on:
            skin_ui.text_png(os.path.join(OUT, f), w, h, text, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), size)
        else:
            skin_ui.text_png(os.path.join(OUT, f), w, h, text, (0x3a, 0x3a, 0x3c), (0x8a, 0x88, 0x85), size)
    for text, _, _, _, _ in RESETS:   # PLAY header reset buttons (user 2026-11-29)
        tag = text.replace(" ", "")
        skin_ui.text_png(os.path.join(OUT, f"dl_rst{tag}_off.png"), RST_W, 40, text, (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 24)
        for v in range(4):
            skin_ui.text_png(os.path.join(OUT, f"dl_rst{tag}_on{v}.png"), RST_W, 40, text, VOICE_C[v], (0x1e, 0x1d, 0x1e), 24)
    for text in ("RESO",):   # resonator on/off (user 2026-11-29)
        skin_ui.text_png(os.path.join(OUT, f"dl_on_{text}.png"), 100, 32, text, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
        skin_ui.text_png(os.path.join(OUT, f"dl_off_{text}.png"), 100, 32, text, (0x3a, 0x3a, 0x3c), (0x8a, 0x88, 0x85), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_rout_stereo.png"), 100, 32, "STEREO", (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_rout_mono.png"), 100, 32, "MONO", (0x3a, 0x3a, 0x3c), (0x8a, 0x88, 0x85), 22)
    for v in range(4):   # small V1-V4 on FX 1
        skin_ui.text_png(os.path.join(OUT, f"dl_vbs{v}_on.png"), 56, 32, f"V{v + 1}", VOICE_C[v], (0x1e, 0x1d, 0x1e), 24)
        skin_ui.text_png(os.path.join(OUT, f"dl_vbs{v}_off.png"), 56, 32, f"V{v + 1}", (0x3a, 0x3a, 0x3c), VOICE_C[v], 24)
    for page in FX_BUTTONS.values():   # FX On/Off buttons (user 2026-11-29)
        for text, _, _, _ in page:
            skin_ui.text_png(os.path.join(OUT, f"dl_on_{text}.png"), 100, 32, text, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
            skin_ui.text_png(os.path.join(OUT, f"dl_off_{text}.png"), 100, 32, text, (0x3a, 0x3a, 0x3c), (0x8a, 0x88, 0x85), 22)
    for k, t in enumerate(("LOOP", "FREE")):
        skin_ui.text_png(os.path.join(OUT, f"dl_sync{k}_on.png"), 120, 56, t, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 26)
        skin_ui.text_png(os.path.join(OUT, f"dl_sync{k}_off.png"), 120, 56, t, (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 26)
    for k, t in enumerate(RATES):
        skin_ui.text_png(os.path.join(OUT, f"dl_rate{k}_on.png"), 100, 56, t, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 28)
        skin_ui.text_png(os.path.join(OUT, f"dl_rate{k}_off.png"), 100, 56, t, (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 28)
    skin_ui.text_png(os.path.join(OUT, "dl_field.png"), 248, 50, "", (0x30, 0x30, 0x34), (0xff, 0xff, 0xff), 20)
    skin_ui.text_png(os.path.join(OUT, "dl_clear.png"), 248, 60, "CLEAR", (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 28)
    font = skin_ui._font(30)
    for v in range(4):
        cfull = VOICE_C[v]
        cdim = tuple(int(x * 0.35 + 0x24 * 0.65) for x in cfull)
        for nm, fill, txt in (("lit", cfull, (0x1e, 0x1d, 0x1e)), ("dim", cdim, (0xb4, 0xb2, 0xa9))):
            im = Image.new("RGBA", (MARK, MARK), (0, 0, 0, 0))
            dd = ImageDraw.Draw(im)
            dd.ellipse([2, 2, MARK - 3, MARK - 3], fill=fill + (255,))
            b = dd.textbbox((0, 0), str(v + 1), font=font)
            dd.text(((MARK - (b[2] - b[0])) / 2 - b[0], (MARK - (b[3] - b[1])) / 2 - b[1]), str(v + 1), font=font, fill=txt + (255,))
            im.save(os.path.join(OUT, f"dl_{nm}{v}.png"))
        im = Image.new("RGBA", (RING, RING), (0, 0, 0, 0))
        ImageDraw.Draw(im).ellipse([1, 1, RING - 2, RING - 2], outline=(0xff, 0xff, 0xff, 0xff), width=4)
        im.save(os.path.join(OUT, f"dl_ring{v}.png"))
    GR = RING + 16   # gesture rings sit outside the focus ring
    im = Image.new("RGBA", (GR, GR), (0, 0, 0, 0))
    ImageDraw.Draw(im).ellipse([1, 1, GR - 2, GR - 2], outline=(0xe8, 0x3a, 0x3a, 0xff), width=6)
    im.save(os.path.join(OUT, "dl_grec.png"))
    im = Image.new("RGBA", (GR, GR), (0, 0, 0, 0))
    dd = ImageDraw.Draw(im)
    for k in range(12):   # 12 dashes
        dd.arc([1, 1, GR - 2, GR - 2], k * 30, k * 30 + 18, fill=(0xff, 0xff, 0xff, 0xff), width=5)
    im.save(os.path.join(OUT, "dl_gplay.png"))


def component_def(head, name):
    """A generated custom component definition (JSON text in the head) as a dict."""
    i = head.index(f'"key": "{name}"')
    j = head.index("{", head.index('"value"', i))
    depth = 0
    for k in range(j, len(head)):
        depth += {"{": 1, "}": -1}.get(head[k], 0)
        if depth == 0:
            return json.loads(head[j:k + 1])
    raise ValueError(name)


def name_switch(head, tab, comp, param, words, mode_param, tag):
    """A slot whose name changes with a mode (user 2026-11-29): a copy of the generator's component without its name
    label, and one Name label per mode on top, shown by the mode parameter (no display update needed)."""
    base = component_def(head, comp)
    name = next(e for e in base["componentsData"] if e["componentData"]["name"] == "name")
    noname = comp + "NoName"
    if noname not in DEFS:
        d = json.loads(json.dumps(base))
        d["componentsData"] = [e for e in d["componentsData"] if e["componentData"]["name"] != "name"]
        DEFS[noname] = d
    cd = tab["componentDefinition"]["componentsData"]
    slot = next(e for e in cd if e["componentData"]["type"] == comp and {"key": "Data", "value": prm(param)} in e["handle remapping"]["map"])
    slot["componentData"]["type"] = noname
    sx, sy = (float(v) for v in slot["bounds"]["bounds"].split()[:2])
    nx, ny, nw, nh = (float(v) for v in name["bounds"]["bounds"].split())
    rect = f"{sx + nx:g} {sy + ny:g} {nw:g} {nh:g}"
    for idx, word in enumerate(words):
        lab = json.loads(json.dumps(name))
        lab["componentData"]["name"] = f"{tag}{idx}"
        lab["componentData"]["data"]["handleName"] = f"WithName[{word}]/{prm(param)}"
        lab["bounds"] = bounds(rect, [f"IndexedEnabling/{idx}/{len(words)}/{prm(mode_param)}"])
        cd.append(lab)


def fx1_header():
    """FX 1 (user 2026-11-29): RESO on/off above col 3 (x 706), a STEREO / MONO button above col 4 (reads STEREO amber in
    stereo, MONO grey in mono), and V1-V4 as 56 x 32 buttons between the DRIVE and RESO headers (x 464-700)."""
    x4, _ = skin_ui.slot_xy(3)
    out = [button("fxonRESO", prm("Reso On"), "dl_on_RESO.png", "dl_off_RESO.png", 1, 1, "706 1 100 32"),
           button("resout", prm("Reso Out"), "dl_rout_mono.png", "dl_rout_stereo.png", 1, 1, f"{x4 + 15} 1 100 32")]
    out += [button(f"vbs{v}", prm("Voice"), f"dl_vbs{v}_on.png", f"dl_vbs{v}_off.png", v, 4, f"{464 + v * 60} 1 56 32") for v in range(4)]
    return out


def speed_pitch_label(head, voice):
    """User 2026-11-29: the Speed slot is called PITCH while the focused voice is in STRETCH. The slot uses a copy of
    the bipolar fader without its name label; two Name labels on top switch with the Stretch mirror (no display
    update needed)."""
    fb = component_def(head, "faderBi")
    name = next(e for e in fb["componentsData"] if e["componentData"]["name"] == "name")
    fb["componentsData"] = [e for e in fb["componentsData"] if e["componentData"]["name"] != "name"]
    DEFS["faderBiNoName"] = fb
    k = next(i for i, e in enumerate(voice["componentDefinition"]["componentsData"])
             if e["componentData"]["type"] == "faderBi"
             and {"key": "Data", "value": prm("Speed")} in e["handle remapping"]["map"])
    slot = voice["componentDefinition"]["componentsData"][k]
    slot["componentData"]["type"] = "faderBiNoName"
    sx, sy = (float(v) for v in slot["bounds"]["bounds"].split()[:2])
    nx, ny, nw, nh = (float(v) for v in name["bounds"]["bounds"].split())
    rect = f"{sx + nx:g} {sy + ny:g} {nw:g} {nh:g}"
    for idx, word in enumerate(("Speed", "Pitch")):
        lab = json.loads(json.dumps(name))
        lab["componentData"]["name"] = f"spn{idx}"
        lab["componentData"]["data"]["handleName"] = f"WithName[{word}]/{prm('Speed')}"
        lab["bounds"] = bounds(rect, [f"IndexedEnabling/{idx}/2/{prm('Stretch')}"])
        voice["componentDefinition"]["componentsData"].append(lab)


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
        tui = open(os.path.join(tmp, "TUI.json")).read()
        key = '"tabs": ['
        assert tui.count(key) == 1
        if os.path.isdir(OUT):
            shutil.rmtree(OUT)
        os.makedirs(OUT)
        head, gtabs, tail = skin_ui.split_tabs(tui)
        # function keys: PLAY 0, VOICE 1, AMP ENV 2, PAN ENV 3, EFFECTS 4 (sub-pages FX 1-3, user 2026-11-29), SETUP 5
        keys = {"VOICE": (1, 0), "FX 1": (4, 0), "FX 2": (4, 1), "FX 3": (4, 2), "SETUP": (5, 0)}
        for t in gtabs:
            t["fnKeyIndex"], t["fnKeySubIndex"] = keys[t["tabName"]]
            segments_with_text(head, t)
            if t["tabName"] == "FX 1":
                name_switch(head, t, "faderUni", "Reso Width", ("Reso Width", "Reso Bal"), "Reso Out", "rwn")
                skin_ui.add_to_tab(t, fx_buttons(t["tabName"]) + fx1_header())
            elif t["tabName"] in FX_BUTTONS:
                skin_ui.add_to_tab(t, fx_buttons(t["tabName"]) + voice_buttons("x" + t["tabName"][-1], 1, 700))
        voice = next(t for t in gtabs if t["tabName"] == "VOICE")
        speed_pitch_label(head, voice)
        skin_ui.add_to_tab(voice, voice_buttons("v", 1))   # above the Q-Link frames (y 35)
        x, y = skin_ui.slot_xy(6)
        skin_ui.add_to_tab(voice, [
            label("vsname", "Name", f"WithName[SAMPLE]/{prm('Sample')}", f"{x + 15} {y + 4} 248 44", 34, GREY),
            image("vsbg", "ff303034", f"{x + 15} {y + 52} 248 50"),
            label("vsval", "Value", prm("Sample"), f"{x + 25} {y + 52} 230 50", 30, WHITE),
            button("vsopen", prm("List Open"), "dl_none.png", "dl_none.png", 1, 1, f"{x + 15} {y + 4} 248 98"),
        ] + list_panel("v"))
        tabs = [play_tab(), env_page(0, 2), env_page(1, 3)]
        key3 = '"replacementStrings": ['
        assert head.count(key3) == 1
        rs = [{"key": prm(f"{x}E Sync"), "value": ["Loop", "Free"]} for x in "AP"]
        rs.append({"key": prm("Voice"), "value": ["1", "2", "3", "4"]})
        rs += [{"key": prm(n), "value": ["Off", "On"]} for n in ("Filter On", "Drive On", "Crush On", "SRR On", "AM On", "Delay On", "Reso On")]
        rs.append({"key": prm("Reso Out"), "value": ["Stereo", "Mono"]})
        head = head.replace(key3, key3 + "\n" + ",\n".join(json.dumps(r) for r in rs) + ",", 1)
        key2 = '"localComponentDefinitions": ['
        assert head.count(key2) == 1
        head = head.replace(key2, key2 + "\n" + ",\n".join(json.dumps({"key": n, "value": d}) for n, d in DEFS.items()) + ",", 1)
        tui = head + "[\n" + ",\n".join(json.dumps(t, indent=1) for t in tabs + gtabs) + "\n]" + tail
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(tui)
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        for m in ql["Screen Mode Q-Links"]["map"]:
            # generated tabs 1 VOICE, 2-4 FX 1-3, 5 SETUP -> VOICE 2, EFFECTS 5 / sub-tabs 1-3, SETUP 6
            m["Tab"], m["SubTab"] = {1: (2, 1), 2: (5, 1), 3: (5, 2), 4: (5, 3), 5: (6, 1)}[m["Tab"]]
            if m["Tab"] == 2:
                m["Q-Links"][f"Q-Link {skin_ui.qlink_of_slot(6)}"] = P["Sample List"]
        # PLAY Q-Links (user numbering: knob k = column (k-1)//4, position (k-1)%4 from the top)
        # user 2026-11-29 (proposal B): page 1 Start, Length, Level, Pan; page 2 Speed, Snap, Direction, Zoom;
        # page 3 Rand Pos, Sample, Pad, Re-entry; page 4 Master, Crossfade
        # Stretch (user 2026-11-29): page 2 Speed/Pitch, Time, Snap, Stretch; Direction and Zoom to 15 and 16
        user = {1: "Start", 2: "Length", 3: "Level", 4: "Pan", 5: "Speed", 6: "Time", 7: "Snap", 8: "Stretch",
                9: "Rand Pos", 10: "Sample List", 11: "Pad", 12: "Re-entry", 13: "Master", 14: "Crossfade",
                15: "Direction", 16: "Zoom"}
        q = {f"Q-Link {n}": -1 for n in range(1, 17)}
        for k, nm in user.items():
            col, pos = (k - 1) // 4, (k - 1) % 4
            q[f"Q-Link {13 + col - 4 * pos}"] = P[nm]
        ql["Screen Mode Q-Links"]["map"].insert(0, {"Tab": 1, "SubTab": 1, "Bank Direction": "Column", "Q-Links": q})
        ql["Program Mode Q-Links"] = dict(q)
        for kind, x in ((0, "AE"), (1, "PE")):   # AMP ENV / PAN ENV (user 2026-11-29): 1 Rate/Time, 2 Pad Att, 3 Pad Rel, 4 Loop/Free
            qe = {f"Q-Link {n}": -1 for n in range(1, 17)}
            qe["Q-Link 13"] = P[f"{x} Rate/Time"]
            if kind == 0:
                qe["Q-Link 9"] = P["Pad Att"]
                qe["Q-Link 5"] = P["Pad Rel"]
            qe["Q-Link 1"] = P[f"{x} Sync"]
            ql["Screen Mode Q-Links"]["map"].insert(1 + kind, {"Tab": 3 + kind, "SubTab": 1, "Bank Direction": "Column", "Q-Links": qe})
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        for n in os.listdir(tmp):
            if n.lower().endswith(".png"):
                shutil.copy(os.path.join(tmp, n), OUT)
        pictures()
        print(f"skin written to {OUT}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
