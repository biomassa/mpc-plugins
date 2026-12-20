"""The BITS page of the seqs (percSeq, scalaSeq, gestureSeq), as driftLoop's BITS page (user 2026-12-15).

Header: BIT n (the Bit knob), COPY (one touch), PASTE and CLEAR (modes, lit while on: a bit button pastes into /
clears its bit without a switch). 32 buttons in 4 rows of 8: the playing bit amber, a bit that waits for the bar
line blue, the others grey. BIT on Q-Link 13. The page is the second page of the SEQ key.

Parameters (by name, looked up in the plugin's index map): the Bit knob, the copy / paste / clear buttons (their
names differ per plugin), "Bit Cur" (0-31), "Bit Wait" (0 none, 1-32), "Bit Pick" (0 none, 1-32).
"""
import os

import skin_ui

AMBER, BLUE, GREY = (0xd9, 0xa6, 0x4d), (0x4D, 0xB6, 0xD9), (0x3a, 0x3a, 0x3c)
LIME, RED = (0x8f, 0xd2, 0x1f), (0xd3, 0x11, 0x45)   # paste / clear feedback (user 2026-12-16): kit lime, MPC red
DARK, DIM, LIGHT = (0x1e, 0x1d, 0x1e), (0xff, 0xff, 0xff), (0xe4, 0xe4, 0xe6)   # DIM: OFF-button text, white (user 2026-12-19: no dark grey text)
TILE_W, TILE_H = 145, 125


def _image(name, rect, img, vis=None):
    return skin_ui._entry(name, "Image", {"version": 2, "imageType": "Regular", "colour": "0", "image": (img or "Invalid")}, rect, vis)


def bits_tab(tag, P, names, key, sub):
    """The BITS tab. tag: the plugin's picture prefix; P: parameter index by name; names: the plugin's parameter
    names {"bit", "copy", "paste", "clear"}; key, sub: the function key and sub-tab (0-based)."""
    prm = lambda n: f"Parameter {P[n]}"
    x = [skin_ui._label("bithdr", f"WithPrefix[BIT ]/{prm(names['bit'])}", "Value", "20 0 400 44", 34, "ffe4e4e6",
                        "left verticallyCentred"),
         skin_ui._button("bitcopy", prm(names["copy"]), f"{tag}_bitcopy_on.png", f"{tag}_bitcopy_off.png", 1, 1, "880 4 120 40"),
         skin_ui._button("bitpaste", prm(names["paste"]), f"{tag}_bitpaste_on.png", f"{tag}_bitpaste_off.png", 1, 1, "1010 4 120 40"),
         skin_ui._button("bitclear", prm(names["clear"]), f"{tag}_bitclear_on.png", f"{tag}_bitclear_off.png", 1, 1, "1140 4 120 40")]
    for k in range(32):
        r, c = divmod(k, 8)
        rect = f"{20 + c * 155} {60 + r * 140} {TILE_W} {TILE_H}"
        x += [_image(f"bitd{k}", rect, f"{tag}_bit{k + 1}.png"),
              _image(f"bitw{k}", rect, f"{tag}_bit{k + 1}_w.png", [f"IndexedEnabling/{k + 1}/33/{prm('Bit Wait')}"]),
              _image(f"bitc{k}", rect, f"{tag}_bit{k + 1}_c.png", [f"IndexedEnabling/{k}/32/{prm('Bit Cur')}"]),
              _image(f"bitp{k}", rect, f"{tag}_bit{k + 1}_p.png", [f"IndexedEnabling/{k + 1}/65/{prm('Bit Flash')}"]),
              _image(f"bitx{k}", rect, f"{tag}_bit{k + 1}_x.png", [f"IndexedEnabling/{k + 33}/65/{prm('Bit Flash')}"]),
              skin_ui._button(f"bitb{k}", prm("Bit Pick"), f"{tag}_bit_clear.png", f"{tag}_bit_clear.png", k + 1, 33, rect)]
    return {"version": 1, "tabName": "BITS", "fnKeyIndex": key, "fnKeySubIndex": sub,
            "componentDefinition": {"version": 2, "actions": [],
                                    "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": "ff1e1d1e", "image": ""},
                                                       "unfocussed": {"version": 1, "colour": "ff1e1d1e", "image": ""}},
                                    "ignoreMousePresses": False, "disableCoarseDataWheel": False, "componentsData": x},
            "qlinkBoundsData": []}


def bits_qlinks(P, names):
    """Q-Link 13 = Bit, the others unassigned."""
    q = {f"Q-Link {n}": -1 for n in range(1, 17)}
    q["Q-Link 13"] = P[names["bit"]]
    return q


def bits_pictures(out_dir, tag):
    for nm, word in (("copy", "COPY"), ("paste", "PASTE"), ("clear", "CLEAR")):
        skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit{nm}_on.png"), 120, 40, word, AMBER, DARK, 24)
        skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit{nm}_off.png"), 120, 40, word, GREY, DIM, 24)
    for k in range(1, 33):
        skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit{k}.png"), TILE_W, TILE_H, str(k), GREY, LIGHT, 40)
        skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit{k}_w.png"), TILE_W, TILE_H, str(k), BLUE, DARK, 40)
        skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit{k}_c.png"), TILE_W, TILE_H, str(k), AMBER, DARK, 40)
        skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit{k}_p.png"), TILE_W, TILE_H, str(k), LIME, DARK, 40)
        skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit{k}_x.png"), TILE_W, TILE_H, str(k), RED, DARK, 40)
    skin_ui.text_png(os.path.join(out_dir, f"{tag}_bit_clear.png"), TILE_W, TILE_H, "", None, DARK, 40)
