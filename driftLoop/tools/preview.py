#!/usr/bin/env python3
"""Approximate preview of a hand-written skin tab (for checking a layout on the computer, not exact MPC drawing).

    python3 tools/preview.py skins/TUI.json <tab name> <state.tsv> <out.png>

state.tsv: index, normalised value, name, display text (tests/dump_state.cpp writes it). Draws Image (colour,
picture, film strip), XYPad pucks, Button on/off pictures, Name / Value labels (approximate font), and applies
IndexedEnabling visibility. Fonts and text sizes are approximate.
"""
import json
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

FONTS = ["/System/Library/Fonts/Helvetica.ttc", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"]


def font(px):
    for p in FONTS:
        if os.path.exists(p):
            return ImageFont.truetype(p, int(px * 0.8))
    return ImageFont.load_default()


def colour(s):
    if not s or s == "0":
        return None
    a, r, g, b = (int(s[i:i + 2], 16) for i in (0, 2, 4, 6))
    return (r, g, b, a)


def main():
    tui_path, tab_name, state_path, out = sys.argv[1:5]
    folder = os.path.dirname(tui_path)
    text = open(tui_path).read()
    # the MPC's duplicate "version" keys: json keeps the last, which is fine here
    tui = json.loads(text)
    tab = next(t for t in tui["pageData"]["tabs"] if t["tabName"] == tab_name)
    val, disp = {}, {}
    for line in open(state_path):
        i, v, _, d = line.rstrip("\n").split("\t")
        val[int(i)], disp[int(i)] = float(v), d

    def hval(h):
        if h.startswith("Fixed/"):
            return float(re.search(r"value ([0-9.]+)$", h).group(1))
        for m in ("ResetOnGestureEnd/", "DisableCoarseIncrement/"):
            if h.startswith(m):
                return hval(h[len(m):])
        if h.startswith("Invert/"):
            return 1 - hval(h[7:])
        if h.startswith("WithName["):
            return hval(h.split("]/", 1)[1])
        return val[int(h.split()[-1])]

    def visible(b):
        for h in b.get("additionalInvalidatingHandles", []):
            m = re.match(r"IndexedEnabling/(\d+)/(\d+)/(.*)", h)
            if m and round(hval(m.group(3)) * (int(m.group(2)) - 1)) != int(m.group(1)):
                return False
            m = re.match(r"RangedEnabling/(\d+)/(\d+)/(\d+)/(.*)", h)
            if m:
                st = round(hval(m.group(4)) * (int(m.group(3)) - 1))
                if not int(m.group(1)) <= st <= int(m.group(2)):
                    return False
        return True

    im = Image.new("RGBA", (1280, 628), colour(tab["componentDefinition"]["backgroundData"]["unfocussed"]["colour"]))
    d = ImageDraw.Draw(im)
    cache = {}

    def pic(name):
        if name not in cache:
            cache[name] = Image.open(os.path.join(folder, name)).convert("RGBA")
        return cache[name]

    defs = {}
    m = re.search(r'"localComponentDefinitions": \[\n(\{"key": "dlListPanel.*)', text)
    for line in text.splitlines():
        if line.startswith('{"key": "dlListPanel'):
            o = json.loads(line.rstrip(','))
            defs[o["key"]] = o["value"]

    def draw_all(entries, ox, oy):
        for e in entries:
            b = e["bounds"]
            if not visible(b):
                continue
            x, y, w, h = (float(t) for t in b["bounds"].split())
            cd = e["componentData"]
            if cd["type"] in defs:
                draw_all(defs[cd["type"]]["componentsData"], ox + x, oy + y)
                continue
            draw_one(cd["type"], cd["data"], ox + x, oy + y, w, h)

    def draw_one(t, data, x, y, w, h):
        if t == "Image":
            c = colour(data.get("colour"))
            if c:
                layer = Image.new("RGBA", im.size, (0, 0, 0, 0))
                ImageDraw.Draw(layer).rectangle([x, y, x + w - 1, y + h - 1], fill=c)
                im.alpha_composite(layer)
            if data.get("image"):
                p = pic(data["image"])
                if data.get("imageType") == "FilmStrip":
                    n = data["numFrames"]
                    f = round(hval(data["handleName"]) * (n - 1))
                    fh = p.height // n
                    p = p.crop((0, f * fh, p.width, (f + 1) * fh))
                im.alpha_composite(p.resize((int(w), int(h))), (int(x), int(y)))
        elif t == "XYPad":
            p = pic(data["image"])
            px = x + hval(data["xPositionHandle"]) * (w - p.width)
            py = y + (1 - hval(data["yPositionHandle"])) * (h - p.height)
            layer = Image.new("RGBA", (1280 + 4000, 628 + 2000), (0, 0, 0, 0))
            layer.alpha_composite(p, (int(px) + 2000, int(py) + 1000))
            im.alpha_composite(layer.crop((2000, 1000, 2000 + 1280, 1000 + 628)))
        elif t == "Button":
            n = max(2, data["numButtonsInGroup"])
            step = round(hval(data["handleName"]) * (n - 1))
            p = pic(data["onImage"] if step == data["buttonId"] else data["offImage"])
            im.alpha_composite(p, (int(x + (w - p.width) / 2), int(y + (h - p.height) / 2)))
        elif t == "Label":
            st = data["textStyle"]
            hnd = data["handleName"]
            if data["type"] == "Name":
                m = re.match(r"WithName\[(.*?)\]/", hnd)
                s = m.group(1) if m else "?"
            else:
                s = disp[int(hnd.split()[-1])]
            f = font(st["font"]["height"])
            bb = d.textbbox((0, 0), s, font=f)
            tx = x if "left" in st["justification"] else x + (w - (bb[2] - bb[0])) / 2
            d.text((tx, y + (h - (bb[3] - bb[1])) / 2 - bb[1]), s, font=f, fill=colour(st["colour"]))
    draw_all(tab["componentDefinition"]["componentsData"], 0, 0)
    im.save(out)


if __name__ == "__main__":
    main()
