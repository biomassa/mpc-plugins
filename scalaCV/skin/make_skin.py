#!/usr/bin/env python3
"""Make the hand-written skin of scalaCV in skins/.

The CV page comes from ui.json through the SDK generator (tools/gen_ui.py: the Base Note and Bend Range faders).
This script adds the list controls of the seqs (sdk/plugins/common/skin_ui.py): the CV 1-8 and CV Track fields with
their list panels, the Voices and Gate -> Vel pads, and the Found and Status readouts.

Page layout (one page, Q-Link groups are rows):
    row 1: CV 1 .. CV 4                      (list fields)
    row 2: CV 5 .. CV 8                      (list fields)
    row 3: Voices, Base Note, Bend Range, Gate -> Vel
    row 4: CV Track, Found, Status           (Q-Link 1 = CV Track; Q-Links 2-4 unused)

Run from the SDK root after a native build (it needs build/params.json):

    python3 plugins/scalaCV/skin/make_skin.py
    python3 tools/build.py plugins/scalaCV

The build copies skins/ as it is and does not run the generator.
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

N_LISTS = 10   # List Open: 0 = none, 1-8 = CV n SOURCE, 9 = CV TRACK

# (slot, kind, parameter name, list id, panel title)
FIELDS = [(k, "popup", f"CV {k + 1}", k + 1, f"CV {k + 1} SOURCE") for k in range(8)] + [
    (8, "pads", "Voices", None, None),
    (11, "pads", "Gate -> Vel", None, None),
    (12, "popup", "CV Track", 9, "CV TRACK"),
]
READOUTS = [(13, "Found"), (14, "Status")]


def readout(prefix, pidx, k):
    """A name (grey, as the other controls) and the plugin's text under it (white), no touch."""
    x, y = skin_ui.slot_xy(k)
    return [skin_ui._label(f"{prefix}_name", f"Parameter {pidx}", "Name", f"{x + 15} {y + skin_ui.HEAD_Y} 248 {skin_ui.HEAD_H}",
                           skin_ui.NAME_PX, "ffffffff", "left verticallyCentred"),
            skin_ui._label(f"{prefix}_value", f"Parameter {pidx}", "Value", f"{x + 15} {y + skin_ui.BODY_Y} 248 44",
                           skin_ui.VALUE_PX, "ffffffff", "left verticallyCentred")]


def main():
    params = os.path.join(PROJECT, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("build/params.json is missing: build the plugin first")
    pj = json.load(open(params))
    P, choices = {}, {}
    for e in (pj if isinstance(pj, list) else pj["params"]):
        P[e["name"]] = e["index"]
        choices[e["name"]] = e.get("choices") or []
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
        head = skin_ui.enlarge_kit(head)   # the seqs' text sizes of the generated faders
        lists = skin_ui.Lists(OUT, "scv", P["List Open"], N_LISTS)
        ql = json.load(open(os.path.join(tmp, "Q-Links.json")))
        assert len(tabs) == 1 and tabs[0]["tabName"] == "CV"
        qmap = ql["Screen Mode Q-Links"]["map"][0]["Q-Links"]
        fields, panels = [], []
        for k, kind, pname, list_id, title in FIELDS:
            pidx = P[pname]
            if kind == "pads":
                fields += lists.pad_list(f"l{pidx}", pidx, choices[pname], k)
            else:
                fields += lists.popup_field(f"l{pidx}", pidx, list_id, k)
                panels += lists.popup_panel(f"p{pidx}", pidx, choices[pname], list_id, title)
            qmap[f"Q-Link {skin_ui.qlink_of_slot(k)}"] = pidx
        for k, pname in READOUTS:
            fields += readout(f"r{P[pname]}", P[pname], k)
        skin_ui.add_to_tab(tabs[0], fields + panels)   # panels last: on top
        # Program Mode: the same knobs as on the screen
        ql["Program Mode Q-Links"] = dict(qmap)
        tui = skin_ui.add_definitions(head, lists) + json.dumps(tabs, indent=4) + tail
        # scalaCV's control names are white (the seqs keep the grey of skin_ui); the grey is used only for names
        tui = tui.replace('"ffffffff"', '"ffffffff"').replace('"ffffffff"', '"ffffffff"')   # (2026-12-16: the label grey is ffb8b8bc now; was ff6a6a6c)
        with open(os.path.join(OUT, "TUI.json"), "w") as f:
            f.write(tui)
        with open(os.path.join(OUT, "Q-Links.json"), "w") as f:
            json.dump(ql, f, indent=4)
        for n in os.listdir(tmp):
            if n.lower().endswith(".png"):
                shutil.copy(os.path.join(tmp, n), OUT)
        lists.write_images()
        print(f"skin written to {OUT}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
