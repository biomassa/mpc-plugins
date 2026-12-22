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
import mseg_skin   # noqa: E402  the MSEG editor (user 2026-12-13)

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
MR = RING + 32                              # MOD ring (outside the focus ring and the gesture rings)
PADM = 16                                  # touch pads reach this far past the edges (kPadM)
LX, LY, LW = 300, 64, 680                  # list panel
LIST_ROWS, LPITCH, LROWH = 10, 46, 42
LROWS_Y = LY + 56
VOICE_C = [(0xd9, 0xa6, 0x4d), (0x4d, 0xc8, 0xd9), (0xd9, 0x4d, 0xb8), (0x9c, 0xd9, 0x4d)]   # amber, cyan, magenta, lime
WHITE = "ffffffff"   # (light grey labels are white: user 2026-12-19)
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
    return entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": (img or "Invalid")}, rect, vis)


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
    out.append(label(f"ltitle{tag}", "Value", prm("List Title"), f"{LX + 16} {LY + 6} {LW - 96} 40", 28, WHITE, vis=V))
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


# PLAY header reset buttons: VARI "1x" right of the speed text; STRETCH "P 1x" left of the pitch / time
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


def wave_parts(tag, wy=WY):
    """the waveform of the focused voice (PLAY and REC): film-strip columns, the out-of-loop shade, the start / end lines
    (hidden while the focused voice is ROLLING: they would move all the time over the film strips) and the playhead."""
    c = [image(f"wbg{tag}", "ff141414", f"{WX} {wy} {WW} {WH}")]
    for k in range(COLS):
        c.append(entry(f"w{tag}{k}", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "dl_wave.png",
                                               "numFrames": 4 * LEVELS, "handleName": prm(f"W{k}")},
                       f"{WX + k * COLW} {wy} {COLW} {WH}"))
    loop = [f"IndexedEnabling/0/2/{prm('Rec Mode')}"]
    # out-of-loop shade: a 1200 px picture whose right (left) edge sits on the start (end) marker
    c.append(xypad(f"shadel{tag}", prm("Mark Start"), FIXED_MID, "dl_shade.png", f"{WX - WW} {wy} {2 * WW} {WH}", loop))
    c.append(xypad(f"shader{tag}", prm("Mark End"), FIXED_MID, "dl_shade.png", f"{WX} {wy} {2 * WW} {WH}", loop))
    c.append(image(f"wmaskl{tag}", BG, f"0 {wy} {WX} {WH}"))
    c.append(image(f"wmaskr{tag}", BG, f"{WX + WW} {wy} {1280 - WX - WW} {WH}"))
    # start / end lines (3 px: pad width WW + 3 puts the left edge at value * WW)
    c.append(xypad(f"mks{tag}", prm("Mark Start"), FIXED_MID, "dl_mark.png", f"{WX - 1} {wy} {WW + 3} {WH}", loop))
    c.append(xypad(f"mke{tag}", prm("Mark End"), FIXED_MID, "dl_mark.png", f"{WX - 2} {wy} {WW + 3} {WH}", loop))
    # playhead of the focused voice: a square under the waveform
    # (measured: a playhead over the waveform made the MPC redraw its 240 film strips, 40 % of a core)
    c += head_bars("p" + tag, prm("Playhead"), WX, wy + WH + 4, WW)
    return c


# REC page: header 0-40, waveform from RWY (the PLAY film strips at their own height), the playhead squares, the write head
# strip (8 px), the ROLLING region bar (6 px), then three rows of controls (Q-Link banks, top row first)
RWY = 44
RY = RWY + WH + 14
RGY = RY + 10
REC_ROW_Y = (236, 346, 497)


def rec_tab_extras():
    """REC page (PLAY key, second page): header (file name, NO INPUT, CLEAR, V1-V4), the PLAY waveform with the red write
    head square and the ROLLING region bar under it, and the REC button (row 3, column 1). The kit controls come from
    ui.json."""
    c = []
    for v in range(4):
        c.append(label(f"rhs{v}", "Value", prm("Sample"), f"{HX} 0 330 40", 30, hexa(VOICE_C[v]), vis=[focus_is(v)]))
    c.append(label("rnoin", "Name", f"WithName[NO INPUT]/{prm('No Input')}", f"{HX + 336} 0 140 40", 30, "ffe83a3a",
                   vis=[f"IndexedEnabling/1/2/{prm('No Input')}"], style="SemiBold"))
    # RELOAD: the voice's original file again (grey text when there is none)
    c.append(image("rrldoff", "0", "522 4 140 32", vis=[f"IndexedEnabling/0/2/{prm('Has Original')}"], img="dl_rreload_dim.png"))
    c.append(image("rrldon", "0", "522 4 140 32", vis=[f"IndexedEnabling/1/2/{prm('Has Original')}"], img="dl_rreload.png"))
    c.append(button("rrld", prm("Reload"), "dl_none.png", "dl_none.png", 1, 1, "522 4 140 32"))
    c.append(button("rclr", prm("Rec Clear"), "dl_rclear.png", "dl_rclear.png", 1, 1, "668 4 140 32"))
    c += voice_buttons("r", 4, 816)
    c += wave_parts("r", RWY)
    # the write head: a red square on its own strip (shown while the focused voice records)
    c.append(xypad("rwh", prm("Write Head"), FIXED_MID, "dl_wsq.png", f"{WX - 4} {RY} {WW + 8} 8",
                   vis=[f"IndexedEnabling/1/2/{prm('Write Shown')}"]))
    # ROLLING region bar: not wrapped = a full bar with the outside masked; wrapped = the two parts from the edges
    rs = f"IndexedEnabling/1/2/{prm('Region Shown')}"
    plain, wrap = [rs, f"IndexedEnabling/0/2/{prm('Region Wrap')}"], [rs, f"IndexedEnabling/1/2/{prm('Region Wrap')}"]
    for v in range(4):
        c.append(image(f"rgf{v}", "0", f"{WX} {RGY} {WW} 6", vis=plain + [focus_is(v)], img=f"dl_rg{v}.png"))
        c.append(xypad(f"rgwa{v}", prm("Region A"), FIXED_MID, f"dl_rg{v}.png", f"{WX} {RGY} {2 * WW} 6", vis=wrap + [focus_is(v)]))
        c.append(xypad(f"rgwb{v}", prm("Region B"), FIXED_MID, f"dl_rg{v}.png", f"{WX - WW} {RGY} {2 * WW} 6", vis=wrap + [focus_is(v)]))
    c.append(xypad("rgml", prm("Region A"), FIXED_MID, "dl_rgbg.png", f"{WX - WW} {RGY} {2 * WW} 6", vis=plain))
    c.append(xypad("rgmr", prm("Region B"), FIXED_MID, "dl_rgbg.png", f"{WX} {RGY} {2 * WW} 6", vis=plain))
    c.append(image("rgcl", BG, f"0 {RGY} {WX} 6"))
    c.append(image("rgcr", BG, f"{WX + WW} {RGY} {1280 - WX - WW} 6"))
    # touch: the waveform as on PLAY (a guard keeps touches off the bars)
    c.append(xypad("rguard", GUARD, GUARD, "dl_none.png", f"0 {RWY} 1280 {RGY + 6 - RWY}"))
    c.append(xypad("rtwave", f"ResetOnGestureEnd/{prm('Wave X')}", f"ResetOnGestureEnd/{prm('Wave Y')}", "dl_none.png",
                   f"{WX - PADM} {RWY - 4} {WW + 2 * PADM} {WH + 4 + PADM}"))
    # REC button: grey, red while recording (blinks while SYNC waits for the bar); a tap sets REC of the focused voice
    x, y = skin_ui.SLOT_X[0] + 15, REC_ROW_Y[1] + 8
    c.append(image("rbtoff", "0", f"{x} {y} 248 92", vis=[f"IndexedEnabling/0/2/{prm('Rec Lamp')}"], img="dl_rec_off.png"))
    c.append(image("rbton", "0", f"{x} {y} 248 92", vis=[f"IndexedEnabling/1/2/{prm('Rec Lamp')}"], img="dl_rec_on.png"))
    c.append(button("rbt", prm("Rec"), "dl_none.png", "dl_none.png", 1, 1, f"{x} {y} 248 92"))
    # BUF LEN and INPUT do not change while REC is on: dimmed
    for col in (2, 0):
        c.append(image(f"rdim{col}", "b01e1d1e", f"{skin_ui.SLOT_X[col]} {REC_ROW_Y[2]} {skin_ui.SLOT_W} {skin_ui.SLOT_H}",
                       vis=[f"IndexedEnabling/1/2/{prm('Rec')}"]))
    return c


REC_WORDS = {"Monitor": "MONITOR", "Mon Level": "MON LEVEL", "Rec Mode": "MODE", "Rec Sync": "SYNC", "Rec Feedback": "FEEDBACK", "Rec Input": "INPUT", "Length": "LENGTH",
             "Buf Len": "BUF LEN", "Rec Fade": "FADE"}


def rec_labels(tab):
    """REC page: the control names in capitals (MODE, FEEDBACK ...) instead of the parameter names."""
    for e in tab["componentDefinition"]["componentsData"]:
        for m in e.get("handle remapping", {}).get("map", []):
            v = m["value"]
            if v.startswith("Parameter ") and PNAME.get(int(v.split()[-1]), "") in REC_WORDS:
                m["value"] = f"WithName[{REC_WORDS[PNAME[int(v.split()[-1])]]}]/{v}"


def play_tab():
    c = []
    lopen = f"IndexedEnabling/1/2/{prm('List Open')}"
    # ---- header: V#, sample name (tap = list), speed (drag), direction buttons; in the focused voice's colour
    for v in range(4):
        col = hexa(VOICE_C[v])
        c.append(label(f"hv{v}", "Name", f"WithName[V{v + 1}]/{prm('Voice')}", f"{HX} {HY} 70 {HH}", 34, col,
                       vis=[focus_is(v)], style="SemiBold"))
        c.append(label(f"hs{v}", "Value", prm("Sample"), f"{HX + 80} {HY} 420 {HH}", 30, col, vis=[focus_is(v)]))
        # speed text: VARI "+386.3c x1.250", STRETCH "+386.3c  T 0.50x" (own display parameter)
        c.append(label(f"hp{v}", "Value", prm("Header Speed"), f"{HX + 520} {HY} 330 {HH}", 30, col, vis=[focus_is(v)]))
    # ---- waveform
    c += wave_parts("")
    # ---- field
    c.append(image("fbg", "ff242426", f"{FX} {FY} {FW} {FH}"))
    c.append(image("fcentre", "ff2e2e30", f"{FX + FW // 2} {FY} 1 {FH}"))
    c.append(label("fl", "Name", f"WithName[L]/{prm('Voice')}", f"{FX + 6} {FY + FH - 30} 30 28", 22, WHITE))
    c.append(label("fr", "Name", f"WithName[R]/{prm('Voice')}", f"{FX + FW - 30} {FY + FH - 30} 30 28", 22, WHITE))
    for v in range(4):
        x, y = prm(f"Field Pan {v + 1}"), prm(f"Field Level {v + 1}")   # with the modulation (the knob values move with MOD)
        c.append(xypad(f"ring{v}", x, y, f"dl_ring{v}.png", f"{FX - 8} {FY - 8} {FW + 16} {FH + 16}", vis=[focus_is(v)]))
        c.append(xypad(f"dim{v}", x, y, f"dl_dim{v}.png", f"{FX} {FY} {FW} {FH}", vis=[f"IndexedEnabling/0/2/{prm(f'On {v + 1}')}"]))
        c.append(xypad(f"lit{v}", x, y, f"dl_lit{v}.png", f"{FX} {FY} {FW} {FH}", vis=[f"IndexedEnabling/1/2/{prm(f'On {v + 1}')}"]))
        # gesture recorder: red ring while its pad records, dashed ring while the gesture plays
        gs = prm(f"G{v + 1} State")
        c.append(xypad(f"grec{v}", x, y, "dl_grec.png", f"{FX - 16} {FY - 16} {FW + 32} {FH + 32}", vis=[f"IndexedEnabling/1/3/{gs}"]))
        c.append(xypad(f"gply{v}", x, y, "dl_gplay.png", f"{FX - 16} {FY - 16} {FW + 32} {FH + 32}", vis=[f"IndexedEnabling/2/3/{gs}"]))
        c.append(xypad(f"mmark{v}", x, y, "dl_modring.png", f"{FX - 24} {FY - 24} {FW + 48} {FH + 48}", vis=[f"IndexedEnabling/1/2/{prm(f'Mod Mark {v + 1}')}"]))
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
    the data wheel edits it, double tap opens the overlay."""
    e = {"version": 2, "componentData": {"version": 1, "name": nm, "type": ctype, "data": {"version": 1, "handleName": "Data"}},
         "handle remapping": {"version": 1, "map": [{"key": "Data", "value": handle}]},
         "bounds": {"version": 2 if vis else 1, "acceptsHWFocus": "Yes", "showWhenDataModelInvalid": "Hide", "whenVisible": "Always",
                    "boundsType": "Absolute", "bounds": f"{x} {y} 278 107"}}
    if vis:
        e["bounds"]["additionalInvalidatingHandles"] = list(vis)
    return e


def voice_buttons(tag, y=8, x0=None):
    """V1-V4 buttons (100 x 32) at the top left (AMP ENV, PAN ENV, VOICE); a tap focuses that voice. The text
    is in the pictures (labels on top of buttons take the touches on the G2, measured 2026-11-29). FX pages: top right
    (x0 = 700), because the On/Off buttons sit above the blocks there."""
    x0 = EX if x0 is None else x0
    return [button(f"vb{tag}{v}", prm("Voice"), f"dl_vb{v}_on.png", f"dl_vb{v}_off.png", v, 4, f"{x0 + v * 108} {y} 100 32")
            for v in range(4)]


# FX pages: On/Off touch buttons above their blocks (text in the picture; On = filled amber, dark text;
# Off = dark grey, grey text), 100 x 32 at y 1. Blocks in Q-Link columns 1-2.
FX_BUTTONS = {"FX 1": [("FILTER", "Filter On", 0, 0), ("DRIVE", "Drive On", 1, 0)],
              "FX 2": [("CRUSH", "Crush On", 0, 0), ("SRR", "SRR On", 0, 1), ("AM", "AM On", 1, 0)],
              "FX 3": [("DELAY", "Delay On", 0, 0)],
              "FX 4": [("BEADS", "Beads On", 0, 0)],
              "LFO 1": [("LFO 1", "L1 On", 0, 0)], "LFO 2": [("LFO 2", "L2 On", 0, 0)],
              "ENV 1": [("ENV 1", "ME1 On", 0, 0)], "ENV 2": [("ENV 2", "ME2 On", 0, 0)],
              "MSEG 1": [("MSEG 1", "MS1 On", 0, 0)], "MSEG 2": [("MSEG 2", "MS2 On", 0, 0)]}
# segment words that differ from the choice names (the full names do not fit 58 px segments)
SEG_WORDS = {"Media": ["DIGI", "VINT", "CLEAN", "DIRTY"]}


SEG_PICS = []   # (file, width, height, text, on) made by pictures()


def segments_with_text(head, tab):
    """the generator's segment captions are Text labels, which the G2 does not draw. Each segment switch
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
        if d["type"] not in ("radio2", "radio3", "radio4") or d["name"] not in caps:
            continue
        for k, w in enumerate(SEG_WORDS.get(d["name"], [])):
            caps[d["name"]][k] = w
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
        t = text.replace(" ", "")
        out.append(button(f"fxon{t}", prm(param), f"dl_on_{t}.png", f"dl_off_{t}.png", 1, 1, f"{x + 15 + k * 108} 1 100 32"))
    return out


def head_bars(tag, handle, x, y, w):
    """the playhead as an 8 x 8 px square that moves along its own strip under the waveform / the
    envelope: pure white while the focused voice plays, grey while it is off (the position still moves, as Ghost).
    The XYPad is w + 8 px wide, so the square's centre sits at x + value * w. The page's touch guard (later in the
    paint order) keeps touches off it. (Measured: a playhead over the film-strip area made the MPC redraw it.)"""
    rect = f"{x - 4} {y} {w + 8} 8"
    return [xypad(f"hbr{tag}", handle, FIXED_MID, "dl_hsq_r.png", rect, vis=[f"IndexedEnabling/1/2/{prm('Focus On')}"]),
            xypad(f"hbg{tag}", handle, FIXED_MID, "dl_hsq_g.png", rect, vis=[f"IndexedEnabling/0/2/{prm('Focus On')}"])]


def env_page(kind, fn):
    """AMP ENV (kind 0) and PAN ENV (kind 1) show the focused voice (mirror parameters "AE ..." /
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
                       f"{EX + k * ECOLW} {EY} {ECOLW} {EH}", [f"IndexedEnabling/0/2/{prm('E Drag')}"]))   # review C-2 audit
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
    return {"version": 1, "tabName": "AMP ENV" if kind == 0 else "PAN ENV", "fnKeyIndex": fn, "fnKeySubIndex": kind,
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
    # pan envelope columns (through the centre, bipolar): fill between the centre and the value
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
    # playhead squares: 8 x 8, pure white (as bright as possible) while playing, grey while off
    Image.new("RGBA", (8, 8), (0xff, 0xff, 0xff, 0xff)).save(os.path.join(OUT, "dl_hsq_r.png"))
    Image.new("RGBA", (8, 8), (0x8a, 0x88, 0x85, 0xff)).save(os.path.join(OUT, "dl_hsq_g.png"))
    # AMP ENV / PAN ENV columns: the 4 voice strips one under the other (frame = voice x levels + level)
    for name in ("env", "pan"):
        parts = [Image.open(os.path.join(OUT, f"dl_{name}{v}.png")) for v in range(4)]
        m = Image.new("RGBA", (parts[0].width, sum(pp.height for pp in parts)), (0, 0, 0, 0))
        for v, pp in enumerate(parts):
            m.paste(pp, (0, v * parts[0].height))
        m.save(os.path.join(OUT, f"dl_{name}m.png"))
    # MOD ENV columns: the same look at the MOD ENV canvas height (QH), so the MPC need not scale the strip (a scaled strip
    # is the suspect for the hiccup when an ENV 1 / ENV 2 page opens the first time)
    m = Image.new("RGBA", (ECOLW, QH * ELEVELS * 4), (0, 0, 0, 0))
    d = ImageDraw.Draw(m)
    for v in range(4):
        for k in range(ELEVELS):
            top = (v * ELEVELS + k) * QH
            hpx = round(k / (ELEVELS - 1) * (QH - 3))
            y0 = top + QH - 3 - hpx
            if y0 + 3 <= top + QH - 1:
                d.rectangle([0, y0 + 3, ECOLW - 1, top + QH - 1], fill=VOICE_C[v] + (0x59,))
            d.rectangle([0, y0, ECOLW - 1, y0 + 2], fill=VOICE_C[v] + (0xff,))
    # (the Unipolar part alone, dl_envq.png, is no longer shipped)
    # MOD ENV canvas with the Bipolar frames after the Unipolar ones (filled from the centre line, as PAN ENV)
    mb = Image.new("RGBA", (ECOLW, QH * ELEVELS * 8), (0, 0, 0, 0))
    mb.paste(m, (0, 0))
    d = ImageDraw.Draw(mb)
    mid = QH // 2
    for v in range(4):
        for k in range(ELEVELS):
            top = ((4 + v) * ELEVELS + k) * QH
            yv = top + QH - 2 - round(k / (ELEVELS - 1) * (QH - 3))
            ym = top + mid
            lo, hi = sorted((yv + 1, ym))
            if hi > lo:
                d.rectangle([0, lo, ECOLW - 1, hi], fill=VOICE_C[v] + (0x59,))
            d.rectangle([0, yv - 1, ECOLW - 1, yv + 1], fill=VOICE_C[v] + (0xff,))
    mb.save(os.path.join(OUT, "dl_envqb.png"))
    # V1-V4 buttons: the focused voice filled with its colour, dark text; the others dark grey,
    # text in their own colour
    for v in range(4):
        skin_ui.text_png(os.path.join(OUT, f"dl_vb{v}_on.png"), 100, 32, f"V{v + 1}", VOICE_C[v], (0x1e, 0x1d, 0x1e), 26)
        skin_ui.text_png(os.path.join(OUT, f"dl_vb{v}_off.png"), 100, 32, f"V{v + 1}", (0x3a, 0x3a, 0x3c), VOICE_C[v], 26)
    for f, w, h, text, on, size in SEG_PICS:   # segment switches with their words
        if on:
            skin_ui.text_png(os.path.join(OUT, f), w, h, text, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), size)
        else:
            skin_ui.text_png(os.path.join(OUT, f), w, h, text, (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), size)
    for text, _, _, _, _ in RESETS:   # PLAY header reset buttons
        tag = text.replace(" ", "")
        skin_ui.text_png(os.path.join(OUT, f"dl_rst{tag}_off.png"), RST_W, 40, text, (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 24)
        for v in range(4):
            skin_ui.text_png(os.path.join(OUT, f"dl_rst{tag}_on{v}.png"), RST_W, 40, text, VOICE_C[v], (0x1e, 0x1d, 0x1e), 24)
    for text in ("RESO", "LEARN"):   # resonator on/off
        skin_ui.text_png(os.path.join(OUT, f"dl_on_{text}.png"), 100, 32, text, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
        skin_ui.text_png(os.path.join(OUT, f"dl_off_{text}.png"), 100, 32, text, (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_rout_stereo.png"), 100, 32, "STEREO", (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_rout_mono.png"), 100, 32, "MONO", (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 22)
    for v in range(4):   # small V1-V4 on FX 1
        skin_ui.text_png(os.path.join(OUT, f"dl_vbs{v}_on.png"), 56, 32, f"V{v + 1}", VOICE_C[v], (0x1e, 0x1d, 0x1e), 24)
        skin_ui.text_png(os.path.join(OUT, f"dl_vbs{v}_off.png"), 56, 32, f"V{v + 1}", (0x3a, 0x3a, 0x3c), VOICE_C[v], 24)
    # MSEG header (user 2026-12-13): CLEAR, EDIT, DELETE, SNAP n
    skin_ui.text_png(os.path.join(OUT, "dl_msclr.png"), 100, 32, "CLEAR", (0x3a, 0x3a, 0x3c), (0xe4, 0xe4, 0xe6), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_msdel.png"), 100, 32, "DELETE", (0x3a, 0x3a, 0x3c), (0xe4, 0xe4, 0xe6), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_msedit_on.png"), 90, 32, "EDIT", (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_msedit_off.png"), 90, 32, "EDIT", (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 22)
    for n, w in enumerate(SNAPS):
        skin_ui.text_png(os.path.join(OUT, f"dl_mssnap{n}.png"), 98, 32, f"SNAP {w}", (0x3a, 0x3a, 0x3c), (0xe4, 0xe4, 0xe6), 20)
    # the line in the focused voice's colour (user 2026-12-13); one set for both editors (review DL-19: they were
    # identical files, each decoded on its own by the MPC)
    mseg_skin.pictures(OUT, "ms1e", VOICE_C[0], h=MS_H, colours=VOICE_C)
    # MSEG header buttons, 40 px tall (user 2026-12-13): the same words and colours as the 32 px ones
    hb, on_c, off_c, dark, grey, light = MS_HDR_H, (0xd9, 0xa6, 0x4d), (0x3a, 0x3a, 0x3c), (0x1e, 0x1d, 0x1e), (0xff, 0xff, 0xff), (0xe4, 0xe4, 0xe6)
    for k in (1, 2):
        skin_ui.text_png(os.path.join(OUT, f"dl_m40_on_MSEG{k}.png"), 100, hb, f"MSEG {k}", on_c, dark, 22)
        skin_ui.text_png(os.path.join(OUT, f"dl_m40_off_MSEG{k}.png"), 100, hb, f"MSEG {k}", off_c, grey, 22)
    for v in range(4):
        skin_ui.text_png(os.path.join(OUT, f"dl_m40_vb{v}_on.png"), 100, hb, f"V{v + 1}", VOICE_C[v], dark, 26)
        skin_ui.text_png(os.path.join(OUT, f"dl_m40_vb{v}_off.png"), 100, hb, f"V{v + 1}", off_c, VOICE_C[v], 26)
    skin_ui.text_png(os.path.join(OUT, "dl_m40_pol_bi.png"), 130, hb, "BIPOLAR", on_c, dark, 22)
    skin_ui.text_png(os.path.join(OUT, "dl_m40_pol_uni.png"), 130, hb, "UNIPOLAR", off_c, grey, 22)
    skin_ui.text_png(os.path.join(OUT, "dl_m40_clr.png"), 100, hb, "CLEAR", off_c, light, 22)
    skin_ui.text_png(os.path.join(OUT, "dl_m40_del.png"), 100, hb, "DELETE", off_c, light, 22)
    skin_ui.text_png(os.path.join(OUT, "dl_m40_edit_on.png"), 90, hb, "EDIT", on_c, dark, 22)
    skin_ui.text_png(os.path.join(OUT, "dl_m40_edit_off.png"), 90, hb, "EDIT", off_c, grey, 22)
    for n, w in enumerate(SNAPS):
        skin_ui.text_png(os.path.join(OUT, f"dl_m40_snap{n}.png"), 98, hb, f"SNAP {w}", off_c, light, 20)
    knob_pictures(OUT, MS_KNOB)
    bits_pictures()
    for h, pre in ((32, "dl_run"), (MS_HDR_H, "dl_m40_run")):   # RUN FREE / PLAY (user 2026-12-13): PLAY amber, FREE grey
        skin_ui.text_png(os.path.join(OUT, f"{pre}_play.png"), 140, h, "RUN PLAY", on_c, dark, 22)
        skin_ui.text_png(os.path.join(OUT, f"{pre}_free.png"), 140, h, "RUN FREE", off_c, grey, 22)
    for page in FX_BUTTONS.values():   # FX On/Off buttons
        for text, _, _, _ in page:
            t = text.replace(" ", "")
            skin_ui.text_png(os.path.join(OUT, f"dl_on_{t}.png"), 100, 32, text, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
            skin_ui.text_png(os.path.join(OUT, f"dl_off_{t}.png"), 100, 32, text, (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 22)
    # LFO picture columns: frame = (Unipolar x 4 + voice colour) x levels + level; Bipolar: a bar from the centre line to
    # the level, Unipolar: from the bottom
    strip = Image.new("RGBA", (4, LPH * 8 * LLEVELS), (0, 0, 0, 0))
    d = ImageDraw.Draw(strip)
    for uni in range(2):
        base = LPH - 2 if uni else LPH // 2
        for v in range(4):
            for lv in range(LLEVELS):
                top = ((uni * 4 + v) * LLEVELS + lv) * LPH
                yv = round((1.0 - lv / (LLEVELS - 1)) * (LPH - 4)) + 2
                y0, y1 = min(yv, base), max(yv, base)
                d.rectangle([0, top + y0, 2, top + y1], fill=VOICE_C[v] + (255,))
    strip.save(os.path.join(OUT, "dl_lfo.png"))
    # Polarity button: BIPOLAR (the default) amber, UNIPOLAR grey, as the resonator's STEREO / MONO button
    skin_ui.text_png(os.path.join(OUT, "dl_pol_bi.png"), 130, 32, "BIPOLAR", (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_pol_uni.png"), 130, 32, "UNIPOLAR", (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 22)
    for k in range(1, 5):   # MOD ENV pages: an empty Amount slot's name line
        skin_ui.text_png(os.path.join(OUT, f"dl_dest{k}_none.png"), 156, 36, f"DEST {k} -", None, (0xff, 0xff, 0xff), 26)
    for k, t in enumerate(("LOOP", "FREE")):
        skin_ui.text_png(os.path.join(OUT, f"dl_sync{k}_on.png"), 120, 56, t, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 26)
        skin_ui.text_png(os.path.join(OUT, f"dl_sync{k}_off.png"), 120, 56, t, (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 26)
    for k, t in enumerate(RATES):
        skin_ui.text_png(os.path.join(OUT, f"dl_rate{k}_on.png"), 100, 56, t, (0xd9, 0xa6, 0x4d), (0x1e, 0x1d, 0x1e), 28)
        skin_ui.text_png(os.path.join(OUT, f"dl_rate{k}_off.png"), 100, 56, t, (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 28)
    skin_ui.text_png(os.path.join(OUT, "dl_field.png"), 248, 50, "", (0x30, 0x30, 0x34), (0xff, 0xff, 0xff), 20)
    skin_ui.text_png(os.path.join(OUT, "dl_clear.png"), 248, 60, "CLEAR", (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 28)
    # REC page: the REC button (grey / red), CLEAR in the header, the write head square, the ROLLING region bar
    skin_ui.text_png(os.path.join(OUT, "dl_rec_off.png"), 248, 92, "REC", (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 40)
    skin_ui.text_png(os.path.join(OUT, "dl_rec_on.png"), 248, 92, "REC", (0xe8, 0x3a, 0x3a), (0xff, 0xff, 0xff), 40)
    skin_ui.text_png(os.path.join(OUT, "dl_rclear.png"), 140, 32, "CLEAR", (0x3a, 0x3a, 0x3c), (0xb4, 0xb2, 0xa9), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_rreload.png"), 140, 32, "RELOAD", (0x3a, 0x3a, 0x3c), (0xff, 0xff, 0xff), 22)
    skin_ui.text_png(os.path.join(OUT, "dl_rreload_dim.png"), 140, 32, "RELOAD", (0x2a, 0x2a, 0x2c), (0x5a, 0x5a, 0x5c), 22)
    Image.new("RGBA", (8, 8), (0xe8, 0x3a, 0x3a, 0xff)).save(os.path.join(OUT, "dl_wsq.png"))
    for v in range(4):
        Image.new("RGBA", (WW, 6), VOICE_C[v] + (0xff,)).save(os.path.join(OUT, f"dl_rg{v}.png"))
    Image.new("RGBA", (WW, 6), (0x1e, 0x1d, 0x1e, 0xff)).save(os.path.join(OUT, "dl_rgbg.png"))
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
    im = Image.new("RGBA", (MR, MR), (0, 0, 0, 0))   # MOD on Level / Pan: a thin violet ring outside the gesture rings
    ImageDraw.Draw(im).ellipse([1, 1, MR - 2, MR - 2], outline=(0xb3, 0x88, 0xff, 0xff), width=3)
    im.save(os.path.join(OUT, "dl_modring.png"))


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
    """A slot whose name changes with a mode: a copy of the generator's component without its name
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


KIT = ("knobUni", "knobBi", "faderUni", "faderBi", "radio2", "radio3", "radio4", "toggle")


def bigger_labels(head):
    """all pages except PLAY: the kit controls' names 34 px bright white, their values 4 px larger (the user checks the
    fit on the MPC; font sizes differ there)."""
    for comp in KIT:
        key = f'"key": "{comp}"'
        if key not in head:
            continue
        d = component_def(head, comp)
        for e in d["componentsData"]:
            cd = e["componentData"]
            if cd["type"] != "Label":
                continue
            ts = cd["data"]["textStyle"]
            if cd["data"]["type"] == "Name":
                ts["font"]["height"] = 34.0
                ts["colour"] = "ffffffff"
            elif cd["data"]["type"] == "Value":
                ts["font"]["height"] = float(ts["font"]["height"]) + 4.0
        i = head.index(key)
        j = head.index("{", head.index('"value"', i))
        depth = 0
        for k in range(j, len(head)):
            depth += {"{": 1, "}": -1}.get(head[k], 0)
            if depth == 0:
                head = head[:j] + json.dumps(d) + head[k + 1:]
                break
    return head


MOD_WORDS = {"Rate": "RATE", "Sync": "SYNC", "Shape": "SHAPE", "Reset": "RESET", "PW": "SHAPE PRM", "Phase": "PHASE",
             "Time": "TIME", "Mode": "MODE", "Pad Trig": "PAD TRIG"}
for _j in range(1, 5):
    MOD_WORDS[f"Amt {_j}"] = f"AMOUNT {_j}"
PNAME = {}   # parameter index -> name
SHAPES = []  # the LFO SHAPE choices (from build/params.json)


def mod_labels(tab):
    """MOD pages: plain labels (RATE, AMOUNT 1 ...) instead of the parameter names (L1 Rate ...)."""
    for e in tab["componentDefinition"]["componentsData"]:
        for m in e.get("handle remapping", {}).get("map", []):
            v = m["value"]
            if v.startswith("Parameter "):
                nm = PNAME.get(int(v.split()[-1]), "")
                short = nm.split(" ", 1)[1] if " " in nm else nm
                if short in MOD_WORDS:
                    m["value"] = f"WithName[{MOD_WORDS[short]}]/{v}"


def dest_fields(k):
    """LFO k page, column 3: DEST 1-4 fields like VOICE's SAMPLE field; a tap opens the destination list (Pick Slot)."""
    out = []
    for r in range(4):
        x, y = skin_ui.SLOT_X[2], skin_ui.SLOT_Y[r]
        d = prm(f"L{k} Dest {r + 1}")
        out += [label(f"dn{k}{r}", "Name", f"WithName[DEST {r + 1}]/{d}", f"{x + 15} {y + 4} 248 44", 34, WHITE),
                image(f"db{k}{r}", "ff303034", f"{x + 15} {y + 52} 248 50"),
                label(f"dv{k}{r}", "Value", d, f"{x + 25} {y + 52} 230 50", 34, WHITE),
                button(f"dp{k}{r}", prm("Pick Slot"), "dl_none.png", "dl_none.png", (k - 1) * 4 + r + 1, PICKS, f"{x + 15} {y + 4} 248 98")]
    return out


QX, QY, QW, QH = 40, 48, 1200, 256          # MOD ENV canvas (kEnvW / kQEnvH)
LPX, LPY, LPH, LCOLS, LLEVELS = 358, 358, 232, 62, 41   # LFO picture (column 2, rows 3-4): 62 columns of 4 px


def sp_name(head, tab, k):
    """LFO k page, the PW fader (0.5.0): its name line is the text of 'L{k} SP Name' (PW, ROUGH, CHAOS ... or '-'), in the
    style of the fader's own name line; the knob overlay keeps the fixed title SHAPE PRM (mod_labels)."""
    cd = tab["componentDefinition"]["componentsData"]
    pw = prm(f"L{k} PW")
    slot = next(e for e in cd if e["componentData"]["type"] in ("faderUni", "faderBi")
                and any(m["key"] == "Data" and m["value"].endswith("/" + pw) for m in e["handle remapping"]["map"]))
    comp = slot["componentData"]["type"]
    base = component_def(head, comp)
    name = next(e for e in base["componentsData"] if e["componentData"]["name"] == "name")
    if comp + "NoName" not in DEFS:
        d = json.loads(json.dumps(base))
        d["componentsData"] = [e for e in d["componentsData"] if e["componentData"]["name"] != "name"]
        DEFS[comp + "NoName"] = d
    slot["componentData"]["type"] = comp + "NoName"
    sx, sy = (float(v) for v in slot["bounds"]["bounds"].split()[:2])
    nx, ny, nw, nh = (float(v) for v in name["bounds"]["bounds"].split())
    lab = json.loads(json.dumps(name))
    lab["componentData"]["name"] = f"spname{k}"
    lab["componentData"]["data"]["type"] = "Value"
    lab["componentData"]["data"]["handleName"] = prm(f"L{k} SP Name")
    lab["bounds"] = bounds(f"{sx + nx:g} {sy + ny:g} {nw:g} {nh:g}")
    cd.append(lab)


def shape_field(tab, k, lists):
    """LFO k page, column 1 row 2 (0.5.0): the SHAPE field (as driftMod: a box with the shape; a tap opens the pop-up of
    the 19 shapes). The generated knob there goes; its Q-Link stays in Q-Links.json."""
    cd = tab["componentDefinition"]["componentsData"]
    sh = prm(f"L{k} Shape")
    knob = next(e for e in cd if any(m["key"] == "Data" and m["value"].endswith("/" + sh) for m in e["handle remapping"]["map"]))
    cd.remove(knob)
    return lists.popup_field(f"lshape{k}", P[f"L{k} Shape"], 1, 4, title="SHAPE")


def lfo_picture(k):
    """LFO k page, column 2 rows 3-4: the shape over 2 s (Sync: 1 bar) in the focused voice's colour, filled from the
    centre line (Bipolar) or from the bottom (Unipolar); the BIPOLAR / UNIPOLAR button above it."""
    pol = prm(f"L{k} Polarity")
    c = [image(f"lpbg{k}", "ff141414", f"{LPX} {LPY} {LCOLS * 4} {LPH}"),
         image(f"lpmid{k}", "ff3a3a3c", f"{LPX} {LPY + LPH // 2} {LCOLS * 4} 1", vis=[f"IndexedEnabling/0/2/{pol}"])]
    for j in range(LCOLS):
        c.append(entry(f"lpc{k}_{j}", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "dl_lfo.png",
                                                "numFrames": 8 * LLEVELS, "handleName": prm(f"L{k} P{j}")},
                       f"{LPX + j * 4} {LPY} 4 {LPH}"))
    c.append(button(f"lpol{k}", pol, "dl_pol_uni.png", "dl_pol_bi.png", 1, 1, f"{LPX} {LPY - 42} 130 32"))
    return c


def mod_env_canvas(k):
    """ENV k page, top half: the focused voice's MOD envelope k (as AMP ENV: tap = add, drag = move, double tap = remove)."""
    c = []
    e = f"ME{k} "
    t = f"q{k}"
    c.append(image(f"ebg{t}", "ff141414", f"{QX} {QY} {QW} {QH}"))
    for g in (1, 2, 3):
        c.append(image(f"egrid{t}{g}", "ff2a2a2c", f"{QX} {QY + QH * g // 4} {QW} 1"))
    pol = prm(f"ME{k} Polarity")
    # Bipolar: a brighter centre line (no change), as on PAN ENV
    c.append(image(f"emid{t}", "ff3a3a3c", f"{QX} {QY + QH // 2} {QW} 1", vis=[f"IndexedEnabling/0/2/{pol}"]))
    for j in range(ECOLS):   # frames: Unipolar (filled from the bottom), then Bipolar (filled from the centre)
        c.append(entry(f"ec{t}_{j}", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "dl_envqb.png",
                                               "numFrames": 8 * ELEVELS, "handleName": prm(f"{e}C{j}")},
                       f"{QX + j * ECOLW} {QY} {ECOLW} {QH}", [f"IndexedEnabling/0/2/{prm('E Drag')}"]))   # review C-2 audit
    cnt = prm(e + "Points")
    for v in range(4):
        for q in range(EPTS):
            vis = [focus_is(v)] + ([] if q < 2 else [f"RangedEnabling/{q - 1}/14/15/{cnt}"])
            c.append(xypad(f"ept{t}_{v}_{q}", prm(f"{e}X{q}"), prm(f"{e}Y{q}"), f"dl_handle{v}.png",
                           f"{QX - HANDLE // 2} {QY - HANDLE // 2} {QW + HANDLE} {QH + HANDLE}", vis))
    c += head_bars(t, prm(e + "Head"), QX, QY + QH + 2, QW)
    c.append(xypad(f"eguard{t}", GUARD, GUARD, "dl_none.png", f"0 {QY - 12} 1280 {QH + 24}"))
    c.append(xypad(f"etouch{t}", f"ResetOnGestureEnd/{prm(e + 'Touch X')}", f"ResetOnGestureEnd/{prm(e + 'Touch Y')}", "dl_none.png",
                   f"{QX - PADM} {QY - PADM} {QW + 2 * PADM} {QH + 2 * PADM}"))
    return c


PICKS = 25   # Pick Slot steps: none + 6 sources x 4 slots (MSEG 1-2: user 2026-12-13)
DESTS = 81   # the destination list (src/DriftMod.h kDests)


def env_amount_names(head, tab, k, pre="ME", src=None):
    """ENV k page (pre "ME") or MSEG k page (pre "MS"), row 4: each Amount knob's name line shows its destination
    ('DEST 2 -' when empty); a tap there opens the destination list. src: the source index 0-5 (default: ENV k)."""
    src = k + 1 if src is None else src
    base = component_def(head, "knobBi")
    name = next(e for e in base["componentsData"] if e["componentData"]["name"] == "name")
    if "knobBiNoName" not in DEFS:
        d = json.loads(json.dumps(base))
        d["componentsData"] = [e for e in d["componentsData"] if e["componentData"]["name"] != "name"]
        DEFS["knobBiNoName"] = d
    cd = tab["componentDefinition"]["componentsData"]
    nx, ny, nw, nh = (float(v) for v in name["bounds"]["bounds"].split())
    for j in range(4):
        amt = P[f"{pre}{k} Amt {j + 1}"]
        slot = next(e for e in cd if e["componentData"]["type"] == "knobBi"
                    and any(m["value"].endswith(f"Parameter {amt}") for m in e["handle remapping"]["map"]))
        slot["componentData"]["type"] = "knobBiNoName"
        sx, sy = (float(v) for v in slot["bounds"]["bounds"].split()[:2])
        rect = f"{sx + nx:g} {sy + ny:g} {nw:g} {nh:g}"
        d = prm(f"{pre}{k} Dest {j + 1}")
        lab = json.loads(json.dumps(name))
        lab["componentData"]["name"] = f"edn{pre}{k}{j}"
        lab["componentData"]["data"]["type"] = "Value"
        lab["componentData"]["data"]["handleName"] = d
        lab["bounds"] = bounds(rect, [f"RangedEnabling/1/{DESTS - 1}/{DESTS}/{d}"])
        cd.append(lab)
        cd.append(image(f"ede{pre}{k}{j}", "0", rect, vis=[f"IndexedEnabling/0/{DESTS}/{d}"], img=f"dl_dest{j + 1}_none.png"))
        cd.append(button(f"edp{pre}{k}{j}", prm("Pick Slot"), "dl_none.png", "dl_none.png", src * 4 + j + 1, PICKS, rect))


SNAPS = ["OFF", "1/4", "1/8", "1/16", "1/32"]
# MSEG page geometry (user 2026-12-13): header buttons 40 px; the editor below them (its touch parts start under the
# header), 350 px tall; two compact knob rows of 85 px (knob 70 px, text 30 px) instead of slot rows 3-4
MS_HDR_H, MS_Y, MS_H = 40, 64, 350          # MS_H as kMsEditorH in src/DriftLoop.cpp
MS_ROW_Y, MS_ROW_H, MS_KNOB, MS_TEXT = (440, 530), 85, 70, 30
# a segment switch (MODE ONCE / LOOP) in a compact row: its name 24 px at the top, the buttons 52 px tall under it, so
# they do not cover the name (user 2026-12-21)
MS_SEG_NAME, MS_SEG_Y, MS_SEG_H = 24, 30, 52


HEAD = [None]   # the generated head (component definitions), set in main()
LISTS = [None]  # the pad lists (their own definitions), set in main()
COMPACTED = set()


def compact_def(name):
    """A compact copy (MS_ROW_H tall) of a generated slot widget: the knob picture MS_KNOB px, the texts MS_TEXT px;
    buttons keep their pictures (the MPC draws pictures at their own size)."""
    own = next((d for n, d in LISTS[0].defs if n == name), None)   # a pad list: only on the MSEG page, changed in place
    cname = name if own else name + "C"
    if cname in DEFS or (own and name in COMPACTED):
        return cname
    d = own if own else json.loads(json.dumps(DEFS[name] if name in DEFS else component_def(HEAD[0], name)))
    is_seg = not own and (name.startswith("seg") or name.startswith("radio"))
    for e in d["componentsData"]:
        cdt, b = e["componentData"], e["bounds"]
        x, y, w, h = (float(v) for v in b["bounds"].split())
        ty, nm = cdt["type"], cdt["name"]
        if ty == "Focus":
            b["bounds"] = f"0 0 {skin_ui.SLOT_W} {MS_ROW_H}"
            continue
        if ty == "Knob":
            cdt["data"]["filmStrip"] = cdt["data"]["filmStrip"].replace(".png", f"{MS_KNOB}.png")
            b["bounds"] = f"8 8 {MS_KNOB} {MS_KNOB}"
            continue
        if ty == "Label" and is_seg:
            cdt["data"]["textStyle"]["font"]["height"] = float(MS_SEG_NAME)
            b["bounds"] = f"{x:g} 0 {w:g} {MS_SEG_Y - 2}"
            continue
        if ty == "Button" and is_seg:
            dd = cdt["data"]
            for key in ("onImage", "offImage"):
                src = dd[key]
                pic = next((q for q in SEG_PICS if q[0] == src), None)
                if pic:   # the same words at the new height
                    nf = src.replace(".png", f"_h{MS_SEG_H}.png")
                    if not any(q[0] == nf for q in SEG_PICS):
                        SEG_PICS.append((nf, pic[1], MS_SEG_H) + pic[3:])
                    dd[key] = nf
            b["bounds"] = f"{x:g} {MS_SEG_Y} {w:g} {MS_SEG_H}"
            continue
        if ty == "Label":
            cdt["data"]["textStyle"]["font"]["height"] = float(MS_TEXT)
            knobbed = x >= 100   # a label right of a knob moves left with the smaller knob
            nx = x - 20 if knobbed else x
            if nm == "name" or cdt["data"].get("type") == "Name" and y < 30:
                b["bounds"] = f"{nx:g} 4 {w + (20 if knobbed else 0):g} 36"
            else:
                b["bounds"] = f"{nx:g} 42 {w + (20 if knobbed else 0):g} 38"
            continue
        if ty == "Button":   # segment / pad buttons: under the name line; the big toggle: centred
            b["bounds"] = f"{x:g} {MS_ROW_H - h - 3 if h < 60 else (MS_ROW_H - h) / 2:g} {w:g} {h:g}"
    if own:
        COMPACTED.add(name)
    else:
        DEFS[cname] = d
    return cname


def knob_pictures(out, size):
    """The UI kit's knob film strips at size px (frames resized)."""
    for nm in ("knob_uni", "knob_bi"):
        src = Image.open(os.path.join(PROJECT, "build", "ui-kit-amber", f"{nm}.png")).convert("RGBA")
        n = src.height // src.width
        fw = src.width
        dst = Image.new("RGBA", (size, size * n), (0, 0, 0, 0))
        for i in range(n):
            dst.paste(src.crop((0, i * fw, fw, (i + 1) * fw)).resize((size, size), Image.LANCZOS), (0, i * size))
        dst.save(os.path.join(out, f"{nm}{size}.png"))


def run_button(tag, src_name, h, loop_param=None):
    """RUN FREE / PLAY (user 2026-12-13): a header button right of V1-V4 (amber = PLAY); envelopes and MSEGs: LOOP only."""
    vis = [f"IndexedEnabling/1/2/{prm(loop_param)}"] if loop_param else None
    on, off = ("dl_m40_run_play.png", "dl_m40_run_free.png") if h == MS_HDR_H else ("dl_run_play.png", "dl_run_free.png")
    return [button(f"run{tag}", prm(f"{src_name} Run"), on, off, 1, 1, f"1132 1 140 {h}", vis)]


def mseg_compact(t, k):
    """The MSEG page's slot rows 3-4 as two compact rows (MS_ROW_Y); VALUE follows the polarity (BIPOLAR: centre-zero
    knob, UNIPOLAR: from the left end); POSITION's name; the Q-Link frames around the compact rows."""
    pol = prm(f"MS{k} Polarity")   # 0 = BIPOLAR
    cd = t["componentDefinition"]["componentsData"]
    rows = {skin_ui.SLOT_Y[2]: MS_ROW_Y[0], skin_ui.SLOT_Y[3]: MS_ROW_Y[1]}
    out = []
    for e in cd:
        b = e["bounds"].get("bounds", "").split()
        if len(b) != 4:
            out.append(e)
            continue
        x, y, w, h = (float(v) for v in b)
        base = next((r for r in rows if r <= y < r + skin_ui.SLOT_H), None)
        nm = e["componentData"]["name"]
        slot = h == skin_ui.SLOT_H and y == base
        if base is None or not (slot or nm[:3] in ("edn", "ede", "edp")):   # only the slots and their DEST lines
            out.append(e)
            continue
        ny = rows[base] + (y - base)
        if slot:   # a slot widget
            e["componentData"]["type"] = compact_def(e["componentData"]["type"])
            e["bounds"]["bounds"] = f"{x:g} {ny:g} {w:g} {MS_ROW_H}"
        else:   # a DEST name line over an AMOUNT knob (name label offsets as compact_def)
            e["bounds"]["bounds"] = f"{x - 20:g} {rows[base] + 4:g} {w + 20:g} 36"
            if e["componentData"]["type"] == "Label":
                e["componentData"]["data"]["textStyle"]["font"]["height"] = float(MS_TEXT)
        out.append(e)
        if e["componentData"]["name"] == f"ms{k}Value":   # VALUE: BIPOLAR knob, plus a UNIPOLAR copy
            u = json.loads(json.dumps(e))
            u["componentData"]["name"] = f"ms{k}ValueUni"
            u["componentData"]["type"] = compact_def("knobUni")
            for z, step in ((e, 0), (u, 1)):
                z["bounds"]["additionalInvalidatingHandles"] = z["bounds"]["additionalInvalidatingHandles"] + [f"IndexedEnabling/{step}/2/{pol}"]
            out.append(u)
        for m in e.get("handle remapping", {}).get("map", []):   # names on the editor knobs
            for p, word in (("Ms Position", "POSITION"),):
                if m["value"] == prm(p):
                    m["value"] = f"WithName[{word}]/{prm(p)}"
    cd[:] = out
    top = MS_ROW_Y[0] - 8   # down to the rows' end: the probe labels sit at y 616
    t["qlinkBoundsData"] = [f"{x - 10} {top} {skin_ui.SLOT_W + 20} {MS_ROW_Y[1] + MS_ROW_H - top}" for x in skin_ui.SLOT_X]



def mseg_page(head, t, k, edit_tab, lists):
    """MSEG k page (user 2026-12-13): header ON, polarity, CLEAR, EDIT, DELETE, SNAP, V1-V4; rows 1-2 the editor
    (common/mseg_skin.py, shared by both pages); row 3 TIME / MODE / SYNC / PAD TRIG, or with EDIT on VALUE / SHAPE /
    POSITION / MARK (the knobs come from the helper page MSEG EDIT); row 4 AMOUNT 1-4 with their DEST lines."""
    mod_labels(t)
    env_amount_names(head, t, k, "MS", 3 + k)
    edit = prm("Ms Edit")
    off, on = f"IndexedEnabling/0/2/{edit}", f"IndexedEnabling/1/2/{edit}"
    cd = t["componentDefinition"]["componentsData"]
    row3 = skin_ui.SLOT_Y[2]
    for e in cd:   # row 3 (TIME, MODE, SYNC, PAD TRIG): only with EDIT off
        b = e["bounds"]["bounds"].split()
        if len(b) == 4 and int(float(b[1])) == row3:
            e["bounds"]["version"] = 2
            e["bounds"]["additionalInvalidatingHandles"] = (e["bounds"].get("additionalInvalidatingHandles") or []) + [off]
    for e in edit_tab["componentDefinition"]["componentsData"]:   # VALUE, POSITION, MARK knobs: only with EDIT on
        b = e["bounds"]["bounds"].split()
        if len(b) == 4 and int(float(b[1])) == row3:
            ne = json.loads(json.dumps(e))
            ne["componentData"]["name"] = f"ms{k}{ne['componentData']['name']}"
            ne["bounds"]["version"] = 2
            ne["bounds"]["additionalInvalidatingHandles"] = (ne["bounds"].get("additionalInvalidatingHandles") or []) + [on]
            cd.append(ne)
    x1 = skin_ui.SLOT_X[0] + 15
    hb = MS_HDR_H   # the header buttons: 40 px tall (user 2026-12-13), pictures "dl_m40_*"
    extra = [button(f"fxonMSEG{k}", prm(f"MS{k} On"), f"dl_m40_on_MSEG{k}.png", f"dl_m40_off_MSEG{k}.png", 1, 1, f"{x1} 1 100 {hb}")]
    extra += [button(f"vbms{k}{v}", prm("Voice"), f"dl_m40_vb{v}_on.png", f"dl_m40_vb{v}_off.png", v, 4, f"{700 + v * 108} 1 100 {hb}")
              for v in range(4)]
    extra += [button(f"mspol{k}", prm(f"MS{k} Polarity"), "dl_m40_pol_uni.png", "dl_m40_pol_bi.png", 1, 1, f"{x1 + 108} 1 130 {hb}"),
              button(f"msclr{k}", prm("Ms Clear"), "dl_m40_clr.png", "dl_m40_clr.png", 1, 1, f"{x1 + 246} 1 100 {hb}"),
              button(f"msedit{k}", prm("Ms Edit"), "dl_m40_edit_on.png", "dl_m40_edit_off.png", 1, 1, f"{x1 + 354} 1 90 {hb}"),
              button(f"msdel{k}", prm("Ms Delete"), "dl_m40_del.png", "dl_m40_del.png", 1, 1, f"{x1 + 452} 1 100 {hb}")]
    for n in range(len(SNAPS)):   # SNAP: a tap steps to the next value (one button per value, shown by Snap MS)
        extra.append(button(f"mssnap{k}{n}", prm("Snap MS"), f"dl_m40_snap{n}.png", f"dl_m40_snap{n}.png", (n + 1) % len(SNAPS),
                            len(SNAPS), f"{x1 + 560} 1 98 {hb}", [f"IndexedEnabling/{n}/{len(SNAPS)}/{prm('Snap MS')}"]))
    extra += run_button(f"ms{k}", f"MS{k}", MS_HDR_H, f"MS{k} Mode")
    extra += mseg_skin.editor(f"ms{k}e", P, bip_handle=prm(f"MS{k} Polarity"), bip_step=0, y=MS_Y, h=MS_H, colours=4, pics="ms1e")
    extra += lists.pad_list(f"msshape{k}", P["Ms Shape"], ["JUMP", "LIN", "EXP", "LOG"], 9, title="SHAPE", visible_when=[on])
    extra += [label(f"msprobe{k}", "Value", prm(f"Ms Probe {k}"), "1240 616 30 12", 12, "00000000")]
    extra += list_panel(f"ms{k}")   # the DEST list (a tap on a DEST line opens it), as on the MOD ENV pages
    skin_ui.add_to_tab(t, extra)
    mseg_compact(t, k)


def bits_page(t):
    """BITS (user 2026-12-14, as driftMod's BITS page): the header BIT n, COPY (one touch), PASTE and CLEAR
    (modes, lit while on: a bit button pastes into / clears its bit without switching; user 2026-12-15); 32 buttons in 4 rows of 8: the playing bit amber, a bit that waits for the bar line blue, the others
    grey. BIT on Q-Link 13."""
    x = [label("bithdr", "Value", f"WithPrefix[BIT ]/{prm('Bit')}", "20 0 400 44", 34, "ffe4e4e6"),
         button("bitcopy", prm("Bit Copy"), "dl_bitcopy_on.png", "dl_bitcopy_off.png", 1, 1, "880 4 120 40"),
         button("bitpaste", prm("Bit Paste"), "dl_bitpaste_on.png", "dl_bitpaste_off.png", 1, 1, "1010 4 120 40"),
         button("bitclear", prm("Bit Clear"), "dl_bitclear_on.png", "dl_bitclear_off.png", 1, 1, "1140 4 120 40")]
    for k in range(32):
        r, c = divmod(k, 8)
        rect = f"{20 + c * 155} {60 + r * 140} 145 125"
        x += [image(f"bitd{k}", "0", rect, img=f"dl_bit{k + 1}.png"),
              image(f"bitw{k}", "0", rect, vis=[f"IndexedEnabling/{k + 1}/33/{prm('Bit Wait')}"], img=f"dl_bit{k + 1}_w.png"),
              image(f"bitc{k}", "0", rect, vis=[f"IndexedEnabling/{k}/32/{prm('Bit Cur')}"], img=f"dl_bit{k + 1}_c.png"),
              # paste / clear feedback (user 2026-12-16): lime / red for 1 s (Bit Flash 1-32 / 33-64)
              image(f"bitp{k}", "0", rect, vis=[f"IndexedEnabling/{k + 1}/65/{prm('Bit Flash')}"], img=f"dl_bit{k + 1}_p.png"),
              image(f"bitx{k}", "0", rect, vis=[f"IndexedEnabling/{k + 33}/65/{prm('Bit Flash')}"], img=f"dl_bit{k + 1}_x.png"),
              button(f"bitb{k}", prm("Bit Pick"), "dl_bit_clear.png", "dl_bit_clear.png", k + 1, 33, rect)]
    skin_ui.add_to_tab(t, x)
    t["qlinkBoundsData"] = []


def bits_pictures():
    amber, blue, grey, dark, dim, light = (0xd9, 0xa6, 0x4d), (0x4D, 0xB6, 0xD9), (0x3a, 0x3a, 0x3c), (0x1e, 0x1d, 0x1e), (0xff, 0xff, 0xff), (0xe4, 0xe4, 0xe6)
    for nm, word in (("copy", "COPY"), ("paste", "PASTE"), ("clear", "CLEAR")):
        skin_ui.text_png(os.path.join(OUT, f"dl_bit{nm}_on.png"), 120, 40, word, amber, dark, 24)
        skin_ui.text_png(os.path.join(OUT, f"dl_bit{nm}_off.png"), 120, 40, word, grey, dim, 24)
    for k in range(1, 33):
        skin_ui.text_png(os.path.join(OUT, f"dl_bit{k}.png"), 145, 125, str(k), grey, light, 40)
        skin_ui.text_png(os.path.join(OUT, f"dl_bit{k}_w.png"), 145, 125, str(k), blue, dark, 40)
        skin_ui.text_png(os.path.join(OUT, f"dl_bit{k}_c.png"), 145, 125, str(k), amber, dark, 40)
        skin_ui.text_png(os.path.join(OUT, f"dl_bit{k}_p.png"), 145, 125, str(k), (0x8f, 0xd2, 0x1f), dark, 40)   # paste: kit lime
        skin_ui.text_png(os.path.join(OUT, f"dl_bit{k}_x.png"), 145, 125, str(k), (0xd3, 0x11, 0x45), dark, 40)   # clear: MPC red
    skin_ui.text_png(os.path.join(OUT, "dl_bit_clear.png"), 145, 125, "", None, dark, 40)


def fx1_header():
    """FX 1: RESO on/off above col 3 (x 706), a STEREO / MONO button above col 4 (reads STEREO amber in
    stereo, MONO grey in mono), and V1-V4 as 56 x 32 buttons between the DRIVE and RESO headers (x 464-700)."""
    x4, _ = skin_ui.slot_xy(3)
    out = [button("fxonRESO", prm("Reso On"), "dl_on_RESO.png", "dl_off_RESO.png", 1, 1, "706 1 100 32"),
           button("resout", prm("Reso Out"), "dl_rout_mono.png", "dl_rout_stereo.png", 1, 1, f"{x4 + 15} 1 100 32")]
    out += [button(f"vbs{v}", prm("Voice"), f"dl_vbs{v}_on.png", f"dl_vbs{v}_off.png", v, 4, f"{464 + v * 60} 1 56 32") for v in range(4)]
    return out


def speed_pitch_label(head, voice):
    """the Speed slot is called PITCH while the focused voice is in STRETCH. The slot uses a copy of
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


def tuning_setup(head, tab, none, bars):
    """SETUP (0.4.0, user 2026-12-06): the Tuning cell shows the tuning's name (the knob itself is the list entry 1-64,
    fixed steps in replacementStrings), and the TUNING list (9 rows, common finger_list) fills column 3."""
    base = component_def(head, "knobUni")
    if "knobUniRead" not in DEFS:
        d = json.loads(json.dumps(base))
        # user 2026-12-06: a double-tap or Enter on this cell does nothing (no overlay: the list is the picker)
        d["actions"] = [a for a in d["actions"] if a["handler"] != "Show Overlay"]
        for e in d["componentsData"]:
            if e["componentData"]["name"] == "value":
                e["componentData"]["data"]["handleName"] = "Read"
        DEFS["knobUniRead"] = d
    cd = tab["componentDefinition"]["componentsData"]
    slot = next(e for e in cd if e["componentData"]["type"] == "knobUni" and {"key": "Data", "value": prm("Tuning")} in e["handle remapping"]["map"])
    slot["componentData"]["type"] = "knobUniRead"
    slot["handle remapping"]["map"].append({"key": "Read", "value": prm("Tuning Name")})
    top, under = skin_ui.finger_list("tn", "TUNING", P["Tuning Row 1"], P["Tuning Sel 1"], P["Tuning Touch X"],
                                     P["Tuning Bar X0"], skin_ui.SLOT_X[2], 0, 44, 262, 9, none, bars, head_px=34, head_colour=WHITE)
    cd[:0] = under
    cd.extend(top)


def main():
    params = os.path.join(PROJECT, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("build/params.json is missing: build the plugin first")
    for p in json.load(open(params))["params"]:
        P[p["name"]] = p["index"]
        PNAME[p["index"]] = p["name"]
        if p["name"] == "L1 Shape":
            SHAPES[:] = p["choices"]   # the 19 LFO shapes (0.5.0), as the plugin names them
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
        head = bigger_labels(head)
        HEAD[0] = head
        lists = skin_ui.Lists(OUT, "dls", P["Shape List"], 2)
        LISTS[0] = lists   # own prefix: "dl" made dl_clear.png clash with the ENV CLEAR picture   # the SHAPE pop-up of the LFO pages (0.5.0)
        tn_none, tn_bars = skin_ui.bar_pictures(OUT, "tn")
        # function keys (max 6 top-level): PLAY 0, VOICE 1, ENV 2 (AMP ENV / PAN ENV), MOD 3 (LFO 1, LFO 2, ENV 1, ENV 2),
        # EFFECTS 4 (FX 1-4), SETUP 5 (SETUP / LEARN)
        keys = {"VOICE": (1, 0), "LFO 1": (3, 0), "LFO 2": (3, 1), "ENV 1": (3, 2), "ENV 2": (3, 3), "MSEG 1": (3, 4), "MSEG 2": (3, 5),
                "MSEG EDIT": (9, 9),
                "FX 1": (4, 0), "FX 2": (4, 1), "FX 3": (4, 2), "FX 4": (4, 3), "SETUP": (5, 0), "LEARN": (5, 1), "REC": (0, 1), "BITS": (0, 2)}
        edit_tab = next(t for t in gtabs if t["tabName"] == "MSEG EDIT")
        for t in gtabs:
            t["fnKeyIndex"], t["fnKeySubIndex"] = keys[t["tabName"]]
            segments_with_text(head, t)
            if t["tabName"] in ("MSEG 1", "MSEG 2"):
                mseg_page(head, t, int(t["tabName"][-1]), edit_tab, lists)
            elif t["tabName"] == "FX 1":
                name_switch(head, t, "faderUni", "Reso Width", ("Reso Width", "Reso Bal"), "Reso Out", "rwn")
                skin_ui.add_to_tab(t, fx_buttons(t["tabName"]) + fx1_header())
            elif t["tabName"] == "SETUP":
                tuning_setup(head, t, tn_none, tn_bars)
            elif t["tabName"] == "LEARN":   # LEARN on/off as a header button (text in the picture)
                x, _ = skin_ui.slot_xy(0)
                skin_ui.add_to_tab(t, [button("learnbtn", prm("Learn"), "dl_on_LEARN.png", "dl_off_LEARN.png", 1, 1, f"{x + 15} 1 100 32")])
            elif t["tabName"][:3] in ("LFO", "ENV"):   # MOD sub-pages
                k = int(t["tabName"][-1])
                mod_labels(t)
                extra = fx_buttons(t["tabName"]) + voice_buttons(t["tabName"][0].lower() + str(k), 1, 700)
                extra += run_button(t["tabName"][0].lower() + str(k), f"L{k}" if t["tabName"].startswith("LFO") else f"ME{k}", 32,
                                    None if t["tabName"].startswith("LFO") else f"ME{k} Mode")
                if t["tabName"].startswith("LFO"):
                    sp_name(head, t, k)
                    extra += shape_field(t, k, lists)
                    extra += lfo_picture(k) + dest_fields(k) + list_panel(f"l{k}")
                    extra += lists.popup_panel(f"lshapep{k}", P[f"L{k} Shape"], SHAPES, 1, "SHAPE")
                    t["qlinkBoundsData"] = sorted(set(t["qlinkBoundsData"]) | {"653 35 298 579"}, key=lambda r: int(r.split()[0]))   # DEST column
                else:
                    env_amount_names(head, t, k)
                    x1, _ = skin_ui.slot_xy(0)   # top bar: BIPOLAR / UNIPOLAR and CLEAR right of the ENV on/off button
                    extra += [button(f"epol{k}", prm(f"ME{k} Polarity"), "dl_pol_uni.png", "dl_pol_bi.png", 1, 1, f"{x1 + 15 + 108} 1 130 32"),
                              button(f"eclr{k}", prm(f"ME{k} Clear"), "dl_rclear.png", "dl_rclear.png", 1, 1, f"{x1 + 15 + 108 + 138} 1 140 32")]
                    extra += mod_env_canvas(k) + list_panel(f"e{k}")
                skin_ui.add_to_tab(t, extra)
            elif t["tabName"] == "BITS":   # PLAY key, third page (user 2026-12-14)
                bits_page(t)
            elif t["tabName"] == "REC":   # PLAY key, second page
                rec_labels(t)
                # the three rows of controls go under the waveform (slot rows 1-3 of ui.json -> REC_ROW_Y); Q-Link groups
                # are rows here (banks top row first), with one rectangle per row as the SDK generator makes for rows
                for e in t["componentDefinition"]["componentsData"]:
                    b = e["bounds"]["bounds"].split()
                    if len(b) == 4 and b[2:] == [str(skin_ui.SLOT_W), str(skin_ui.SLOT_H)] and int(b[1]) in skin_ui.SLOT_Y[:3]:
                        e["bounds"]["bounds"] = f"{b[0]} {REC_ROW_Y[skin_ui.SLOT_Y.index(int(b[1]))]} {b[2]} {b[3]}"
                x0 = skin_ui.SLOT_X[0] - 2
                t["qlinkBoundsData"] = [f"{x0} {REC_ROW_Y[0] - 2} {skin_ui.SLOT_X[1] + skin_ui.SLOT_W + 2 - x0} {skin_ui.SLOT_H + 4}"] + \
                    [f"{x1} {y - 2} {skin_ui.SLOT_X[3] + skin_ui.SLOT_W + 2 - x1} {skin_ui.SLOT_H + 4}"
                     for x1, y in ((skin_ui.SLOT_X[0] + 13, REC_ROW_Y[1]), (x0, REC_ROW_Y[2]))]   # row 2 starts at the REC button
                skin_ui.add_to_tab(t, rec_tab_extras())
            elif t["tabName"] in FX_BUTTONS:
                skin_ui.add_to_tab(t, fx_buttons(t["tabName"]) + voice_buttons("x" + t["tabName"][-1], 1, 700))
        gtabs = [t for t in gtabs if t["tabName"] != "MSEG EDIT"]   # only a source of the EDIT knobs
        voice = next(t for t in gtabs if t["tabName"] == "VOICE")
        speed_pitch_label(head, voice)
        skin_ui.add_to_tab(voice, voice_buttons("v", 1))   # above the Q-Link frames (y 35)
        x, y = skin_ui.slot_xy(6)
        skin_ui.add_to_tab(voice, [
            label("vsname", "Name", f"WithName[SAMPLE]/{prm('Sample')}", f"{x + 15} {y + 4} 248 44", 34, WHITE),
            image("vsbg", "ff303034", f"{x + 15} {y + 52} 248 50"),
            label("vsval", "Value", prm("Sample"), f"{x + 25} {y + 52} 230 50", 34, WHITE),
            button("vsopen", prm("List Open"), "dl_none.png", "dl_none.png", 1, 1, f"{x + 15} {y + 4} 248 98"),
        ] + list_panel("v"))
        tabs = [play_tab(), env_page(0, 2), env_page(1, 2)]   # ENV key: AMP ENV and PAN ENV as sub-pages
        key3 = '"replacementStrings": ['
        assert head.count(key3) == 1
        rs = [{"key": prm(f"{x}E Sync"), "value": ["Loop", "Free"]} for x in "AP"]
        rs.append({"key": prm("Voice"), "value": ["1", "2", "3", "4"]})
        rs += [{"key": prm(n), "value": ["Off", "On"]} for n in ("Filter On", "Drive On", "Crush On", "SRR On", "AM On", "Delay On", "Reso On", "Beads On",
                                                                 "L1 On", "L2 On", "ME1 On", "ME2 On")]
        rs += [{"key": prm(f"L{k} Polarity"), "value": ["Bipolar", "Unipolar"]} for k in (1, 2)]
        rs += [{"key": prm(n), "value": ["Off", "On"]} for n in ("MS1 On", "MS2 On", "Ms Edit", "Ms Delete", "Ms Clear")]
        rs += [{"key": prm(f"{n} Run"), "value": ["FREE", "PLAY"]} for n in ("L1", "L2", "ME1", "ME2", "MS1", "MS2")]   # RUN (user 2026-12-13)
        rs += [{"key": prm("Ms Shape"), "value": ["JUMP", "LIN", "EXP", "LOG"]}, {"key": prm("Snap MS"), "value": SNAPS},
               {"key": prm("Mark"), "value": [str(i) for i in range(1, 17)]}]
        rs.append({"key": prm("Reso Out"), "value": ["Stereo", "Mono"]})
        rs.append({"key": prm("Learn"), "value": ["Off", "On"]})
        rs.append({"key": prm("Tuning"), "value": [str(i) for i in range(1, 65)]})   # one knob step = one list entry (0.4.0)
        head = head.replace(key3, key3 + "\n" + ",\n".join(json.dumps(r) for r in rs) + ",", 1)
        key2 = '"localComponentDefinitions": ['
        assert head.count(key2) == 1
        head = head.replace(key2, key2 + "\n" + ",\n".join(json.dumps({"key": n, "value": d}) for n, d in DEFS.items()) + ",", 1)
        head = skin_ui.add_definitions(head, lists)
        # page probes: an invisible Value label per page; the MPC asks for its text when it shows the page (measured on the
        # G2), so the plugin knows the page shown (probe n = tab n in function key order)
        # (REC, added later, has probe 15: the plugin's page numbers of the other tabs stay)
        for n, t in enumerate(sorted([t for t in tabs + gtabs if t["tabName"] not in ("REC", "MSEG 1", "MSEG 2", "BITS")],   # MSEG: own probes; BITS none
                                     key=lambda t: (t["fnKeyIndex"], t["fnKeySubIndex"]))):
            skin_ui.add_to_tab(t, [label(f"probe{n}", "Value", prm(f"Page Probe {n + 1}"), "1240 616 30 12", 12, "00000000")])
        for t in tabs + gtabs:   # heartbeat: one hidden label bound to the same parameter on every page
            skin_ui.add_to_tab(t, [label("seen", "Value", prm("Seen Probe"), "1200 616 30 12", 12, "00000000")])
        rec = next(t for t in gtabs if t["tabName"] == "REC")
        skin_ui.add_to_tab(rec, [label("probe14", "Value", prm("Page Probe 15"), "1240 616 30 12", 12, "00000000")])
        # MSEG 1-2: a touch on a control selects its Q-Link column, though the row-3 Q-Links turn helpers that follow EDIT
        msb = (("Time / Value", ("MS{} Time", "Value")), ("Mode / Shape", ("MS{} Mode", "Ms Shape")),
               ("Sync / Position", ("MS{} Sync", "Ms Position")), ("Pad Trig / Mark", ("MS{} Pad Trig", "Mark")))
        head = skin_ui.bank_taps(head, tail, tabs + gtabs, {f"MSEG {k}": {P[nm.format(k)]: P[h] for h, names in msb for nm in names}
                                                            for k in (1, 2)})
        tui = head + "[\n" + ",\n".join(json.dumps(t, indent=1) for t in tabs + gtabs) + "\n]" + tail
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(tui)
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        for m in ql["Screen Mode Q-Links"]["map"]:
            # generated tabs 1 VOICE, 2-5 FX 1-4, 6-9 LFO 1-2 / ENV 1-2, 10 SETUP, 11 LEARN -> VOICE 2, MOD 4 / 1-4, EFFECTS 5 / 1-4,
            # SETUP 6 / 1-2
            gen = m["Tab"]
            if gen == 15:   # MSEG EDIT: not a page
                continue
            if gen == 16:   # BITS: PLAY key, third page; BIT on Q-Link 13 (user 2026-12-14)
                m["Tab"], m["SubTab"] = 1, 3
                m["Q-Links"] = {f"Q-Link {n}": -1 for n in range(1, 17)}
                m["Q-Links"]["Q-Link 13"] = P["Bit"]
                continue
            m["Tab"], m["SubTab"] = {1: (2, 1), 2: (5, 1), 3: (5, 2), 4: (5, 3), 5: (5, 4), 6: (4, 1), 7: (4, 2), 8: (4, 3), 9: (4, 4),
                                     10: (6, 1), 11: (6, 2), 12: (1, 2), 13: (4, 5), 14: (4, 6)}[gen]
            if gen in (13, 14):   # MSEG: the row-3 Q-Links follow EDIT (user 2026-12-13)
                for c, nm in enumerate(("Time / Value", "Mode / Shape", "Sync / Position", "Pad Trig / Mark")):
                    m["Q-Links"][f"Q-Link {skin_ui.qlink_of_slot(8 + c)}"] = P[nm]
            if gen == 12:   # REC: rows, top first: MONITOR, MON LEVEL | (REC: no knob), MODE, SYNC, FEEDBACK | INPUT, LENGTH, BUF LEN, FADE
                m["Bank Direction"] = "RowTopDown"
                m["Q-Links"] = {f"Q-Link {n}": -1 for n in range(1, 17)}
                for r, row in enumerate((("Monitor", "Mon Level", None, None), (None, "Rec Mode", "Rec Sync", "Rec Feedback"),
                                         ("Rec Input", "Length", "Buf Len", "Rec Fade"))):
                    for c, nm in enumerate(row):
                        if nm:
                            m["Q-Links"][f"Q-Link {13 - 4 * r + c}"] = P[nm]
            if gen in (6, 7):   # LFO pages: the DEST fields (column 3) step through the destinations
                for r in range(4):
                    m["Q-Links"][f"Q-Link {13 + 2 - 4 * r}"] = P[f"L{gen - 5} Dest {r + 1}"]
            if m["Tab"] == 2:
                m["Q-Links"][f"Q-Link {skin_ui.qlink_of_slot(6)}"] = P["Sample List"]
        # PLAY Q-Links (user numbering: knob k = column (k-1)//4, position (k-1)%4 from the top)
        # page 1 Start, Length, Level, Pan; page 2 Speed (Pitch in STRETCH), Time, Direction, Zoom;
        # page 3 Rand Pos, Sample List, Pad, Re-entry; page 4 Master, Crossfade, Snap, Stretch (as the VOICE page)
        user = {1: "Start", 2: "Length", 3: "Level", 4: "Pan", 5: "Speed", 6: "Time", 7: "Direction", 8: "Zoom",
                9: "Rand Pos", 10: "Sample List", 11: "Pad", 12: "Re-entry", 13: "Master", 14: "Crossfade",
                15: "Snap", 16: "Stretch"}
        q = {f"Q-Link {n}": -1 for n in range(1, 17)}
        for k, nm in user.items():
            col, pos = (k - 1) // 4, (k - 1) % 4
            q[f"Q-Link {13 + col - 4 * pos}"] = P[nm]
        ql["Screen Mode Q-Links"]["map"].insert(0, {"Tab": 1, "SubTab": 1, "Bank Direction": "Column", "Q-Links": q})
        ql["Program Mode Q-Links"] = dict(q)
        for kind, x in ((0, "AE"), (1, "PE")):   # AMP ENV / PAN ENV: 1 Rate/Time, 2 Pad Att, 3 Pad Rel, 4 Loop/Free
            qe = {f"Q-Link {n}": -1 for n in range(1, 17)}
            qe["Q-Link 13"] = P[f"{x} Rate/Time"]
            if kind == 0:
                qe["Q-Link 9"] = P["Pad Att"]
                qe["Q-Link 5"] = P["Pad Rel"]
            qe["Q-Link 1"] = P[f"{x} Sync"]
            ql["Screen Mode Q-Links"]["map"].insert(1 + kind, {"Tab": 3, "SubTab": 1 + kind, "Bank Direction": "Column", "Q-Links": qe})
        ql["Screen Mode Q-Links"]["map"] = [m for m in ql["Screen Mode Q-Links"]["map"] if not (m["Tab"] == 15)]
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
    skin_ui.touch_pass(OUT)   # 48 px touch areas (user 2026-12-19, review DM-9 / GT-19)
