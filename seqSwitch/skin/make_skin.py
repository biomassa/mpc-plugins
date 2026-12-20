#!/usr/bin/env python3
"""Make the hand-written skin of seqSwitch in skins/.

One page, SWITCH (user decisions 2026-12-06, layout A):
    header strip: TIMING with the AT ONCE / NEXT BAR buttons (left), the Following text (right)
    8 x 4 sequence buttons 1-32 (reading order), 146 x 128 px
Colours: playing = amber D9A64D, waiting for the bar line = blue 4DB6D9, others grey 3A3A3C. No Q-Links.

Each sequence button is three Button entries on the Sequence parameter (radio group of 32), one shown at a time:
    normal       (Waiting off):                  lit amber, else grey
    waiting      (Waiting on):                   lit blue (the waiting Sequence), else grey
    playing      (Waiting on and Playing = n):   amber (on top; a touch cancels the waiting switch)

Run from the SDK root after a native build (it needs build/params.json):

    python3 plugins/seqSwitch/skin/make_skin.py
    python3 tools/build.py plugins/seqSwitch
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
SDK = os.path.dirname(os.path.dirname(PROJECT))
OUT = os.path.join(PROJECT, "skins")
sys.path.insert(0, os.path.join(SDK, "plugins", "common"))
import skin_ui  # noqa: E402

AMBER, BLUE, GREY = (0xD9, 0xA6, 0x4D), (0x4D, 0xB6, 0xD9), (0x3A, 0x3A, 0x3C)
DARK, LIGHT = (0x1E, 0x1D, 0x1E), (0xE4, 0xE4, 0xE6)
TEXT_GREY = "ffffffff"   # white (user 2026-12-19: no dark grey text; the name stays)
N = 32
BW, BH, GX, GY, X0, Y0 = 146, 128, 8, 10, 23, 70   # sequence buttons
NUM_PX = 38                                          # numbers on the buttons
HEAD_Y, HEAD_H = 8, 44                               # header strip
TB_W = 180                                           # timing buttons


def main():
    params = os.path.join(PROJECT, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("build/params.json is missing: build the plugin first")
    pj = json.load(open(params))
    P = {e["name"]: e["index"] for e in (pj if isinstance(pj, list) else pj["params"])}
    seq, timing, playing, waiting, following = (f"Parameter {P[n]}" for n in ("Bit", "Timing", "Playing", "Waiting", "Following"))
    tmp = tempfile.mkdtemp()
    try:
        subprocess.run([sys.executable, os.path.join(SDK, "tools", "gen_ui.py"), "--params", params,
                        "--ui", os.path.join(PROJECT, "ui.json"), "--out", tmp,
                        "--kit-cache", os.path.join(PROJECT, "build"), "--quiet"], check=True)
        if os.path.isdir(OUT):
            shutil.rmtree(OUT)
        os.makedirs(OUT)
        head, tabs, tail = skin_ui.split_tabs(open(os.path.join(tmp, "TUI.json")).read())
        assert len(tabs) == 1 and tabs[0]["tabName"] == "SWITCH"
        images = {}

        def img(name, w, h, text, bg, fg, size):
            f = f"ssw_{name}.png"
            images[f] = (w, h, text, bg, fg, size)
            return f

        e = []
        # header strip
        # a Text label needs a valid handle or it draws nothing (SDK 1.2 ui-reference 6.3; measured on the MPC
        # 2026-12-15): Data, mapped to Parameter 0
        e.append(skin_ui._label("timing_name", "Data", "Text", f"{X0} {HEAD_Y} 120 {HEAD_H}", 30, TEXT_GREY,
                                "left verticallyCentred"))
        e[-1]["componentData"]["data"]["text"] = "TIMING"
        e[-1]["handle remapping"]["map"] = [{"key": "Data", "value": "Parameter 0"}]
        for i, cap in enumerate(["AT ONCE", "NEXT BAR"]):
            on = img(f"t{i}_on", TB_W, HEAD_H, cap, AMBER, DARK, skin_ui.PAD_PX)
            off = img(f"t{i}_off", TB_W, HEAD_H, cap, GREY, LIGHT, skin_ui.PAD_PX)
            e.append(skin_ui._button(f"timing_{i}", timing, on, off, i, 2, f"{150 + i * (TB_W + 8)} {HEAD_Y} {TB_W} {HEAD_H}"))
        e.append(skin_ui._label("following", following, "Value", f"700 {HEAD_Y} {1257 - 700} {HEAD_H}", 30, TEXT_GREY,
                                "right verticallyCentred"))
        # sequence buttons
        not_waiting, is_waiting = f"IndexedEnabling/0/2/{waiting}", f"IndexedEnabling/1/2/{waiting}"
        for i in range(N):
            r, c = divmod(i, 8)
            rect = f"{X0 + c * (BW + GX)} {Y0 + r * (BH + GY)} {BW} {BH}"
            t = str(i + 1)
            amber = img(f"{i + 1}_amber", BW, BH, t, AMBER, DARK, NUM_PX)
            blue = img(f"{i + 1}_blue", BW, BH, t, BLUE, DARK, NUM_PX)
            grey = img(f"{i + 1}_grey", BW, BH, t, GREY, LIGHT, NUM_PX)
            e.append(skin_ui._button(f"s{i + 1}_normal", seq, amber, grey, i, N, rect, not_waiting))
            e.append(skin_ui._button(f"s{i + 1}_waiting", seq, blue, grey, i, N, rect, is_waiting))
            e.append(skin_ui._button(f"s{i + 1}_playing", seq, blue, amber, i, N, rect,
                                     [is_waiting, f"IndexedEnabling/{i}/{N}/{playing}"]))
        skin_ui.add_to_tab(tabs[0], e)
        tabs[0]["qlinkBoundsData"] = []
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        for m in ql["Screen Mode Q-Links"]["map"]:
            m["Q-Links"] = {f"Q-Link {q}": -1 for q in range(1, 17)}
        ql["Program Mode Q-Links"] = {f"Q-Link {q}": -1 for q in range(1, 17)}
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(head + json.dumps(tabs, indent=4) + tail)
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        for name, a in images.items():
            skin_ui.text_png(os.path.join(OUT, name), *a)
        print(f"skin written to {OUT} ({len(images)} pictures)")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
