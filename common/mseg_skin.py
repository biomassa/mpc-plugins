"""mseg_skin.py - the screen parts of the MSEG editor (common/mseg.h), shared by driftMod and driftLoop.

The editor is tempoDrift's marks timeline made general (user 2026-12-13, notes/mpc-plugins/mseg-decisions.md): the
line drawn by two film strips per column (a top strip in the line colour, white on the selected mark's segment, and a
bottom mask in the canvas colour), one marker per mark (its dot shows the mark's SHAPE), the selection ring, the
playhead under the editor, a touch guard and the touch pad (ResetOnGestureEnd: 0 0 = the finger lifted).

The parameter names are the plugin's: "MH n", "MLo n" (columns), "MsX n", "MsY n", "MsS n" (marks), "Ms Count",
"Ms Sel", "Ms Sel X", "Ms Sel Y", "Ms Touch X", "Ms Touch Y", "Ms Head".
"""

import os

from PIL import Image, ImageDraw

from skin_ui import _entry, xypad

COLS, LEVELS, MAXM = 150, 64, 16      # common/mseg.h kCols, kLevels, kMax
X, Y, W, H = 40, 48, 1200, 252        # common/mseg.h kW, kH (the editor area)
COLW = W // COLS
HANDLE, SELH, PADM = 28, 44, 16
CANVAS = (0x14, 0x14, 0x14)
LIGHT, DARK = (0xe4, 0xe4, 0xe6), (0x1e, 0x1d, 0x1e)
GUARD = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0 "
         "displayString '' name '' value 0")
FIXED_Y = ("Fixed/displayRange 0 1 valueRange 0 1 fineIncrement 0 coarseIncrement 0 defaultValue 0.5 "
           "displayString '' name '' value 0.5")


def _image(nm, colour, rect, vis=None, img=""):
    return _entry(nm, "Image", {"version": 2, "imageType": "Regular", "colour": colour, "image": (img or "Invalid")}, rect, vis)


def _strip(nm, img, frames, handle, rect, vis=None):
    return _entry(nm, "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": img, "numFrames": frames,
                                "handleName": handle}, rect, vis)


def editor(tag, P, bip_handle=None, vis=None, bip_step=1, y=Y, h=H, colours=1, pics=None):
    """The editor's components. tag: a short unique prefix (also the picture names); P: parameter name -> index;
    bip_handle: a 2-step handle whose step bip_step is BIPOLAR (the centre line), or None; vis: extra visibility
    conditions; y, h: the editor area's top and height (h as the plugin's mseg::Editor); colours: line colours (as the
    plugin's mseg::Editor and pictures())."""
    Y, H = y, h
    v = list(vis or [])
    pt = pics or tag   # review DL-19: the picture prefix (two editors with the same pictures share one set)

    def prm(name):
        return f"Parameter {P[name]}"

    c = [_image(f"{tag}bg", "ff141414", f"{X} {Y} {W} {H}", v or None)]
    # review C-2 (user 2026-12-19): the columns hide while a finger is on the editor (Ms Drag): while a touch pad changes,
    # the MPC redraws the visible film strips inside its bounds (measured: ~90 % of a core for these 300)
    cv = v + [f"IndexedEnabling/0/2/{prm('Ms Drag')}"]
    for col in range(COLS):
        r = f"{X + col * COLW} {Y} {COLW} {H}"
        c.append(_strip(f"{tag}c{col}", f"{pt}_hi.png", (colours + 1) * (LEVELS + 1), f"Parameter {P['MH 0'] + col}", r, cv))
        c.append(_strip(f"{tag}l{col}", f"{pt}_lo.png", LEVELS + 1, f"Parameter {P['MLo 0'] + col}", r, cv))
    # the grid over the line (as tempoDrift): value quarters, the BIPOLAR centre, 1/16 of the pass (quarters brighter)
    for g in (1, 2, 3):
        c.append(_image(f"{tag}hg{g}", "ff2a2a2c", f"{X} {Y + H * g // 4} {W} 1", v or None))
    if bip_handle:
        c.append(_image(f"{tag}mid", "ff3a3a3c", f"{X} {Y + H // 2} {W} 1", v + [f"IndexedEnabling/{bip_step}/2/{bip_handle}"]))
    for q in range(1, 16):
        colour = "ff3a3a3c" if q % 4 == 0 else "ff222224"
        c.append(_image(f"{tag}vg{q}", colour, f"{X + round(W * q / 16)} {Y} 1 {H}", v or None))
    cnt = prm("Ms Count")
    for k in range(MAXM):   # the dot shows the mark's SHAPE: one marker per shape, shown by MsS k
        for sh in range(4):
            c.append(xypad(f"{tag}mk{k}_{sh}", f"Parameter {P['MsX 0'] + k}", f"Parameter {P['MsY 0'] + k}", f"{pt}_mk{sh}.png",
                           f"{X - HANDLE // 2} {Y - HANDLE // 2} {W + HANDLE} {H + HANDLE}",
                           v + [f"RangedEnabling/{k + 1}/{MAXM}/{MAXM + 1}/{cnt}",
                                f"IndexedEnabling/{sh}/4/Parameter {P['MsS 0'] + k}"]))
    c.append(xypad(f"{tag}sel", prm("Ms Sel X"), prm("Ms Sel Y"), f"{pt}_sel.png",
                   f"{X - SELH // 2} {Y - SELH // 2} {W + SELH} {H + SELH}", v + [f"NonZero/{prm('Ms Sel')}"]))
    c.append(_image(f"{tag}phbg", "ff2e2d33", f"{X} {Y + H + 4} {W} 10", v or None))
    c.append(xypad(f"{tag}head", prm("Ms Head"), FIXED_Y, f"{pt}_head.png", f"{X - 2} {Y + H + 4} {W + 4} 10", v or None))
    c.append(xypad(f"{tag}guard", GUARD, GUARD, f"{pt}_none.png", f"0 {Y - 12} 1280 {H + 24}", v or None))
    c.append(xypad(f"{tag}touch", f"ResetOnGestureEnd/{prm('Ms Touch X')}", f"ResetOnGestureEnd/{prm('Ms Touch Y')}",
                   f"{pt}_none.png", f"{X - PADM} {Y - PADM} {W + 2 * PADM} {H + 2 * PADM}", v or None))
    return c


def pictures(out, tag, colour, h=H, colours=None):
    """Writes the editor's pictures (tag as in editor(); colour: the marker colour, RGB; h: the editor height as in
    editor(); colours: the line colours, RGB each (default: colour); the top strip holds one set of frames per colour,
    then the white one of the selected segment)."""
    H = h
    colours = list(colours or [colour])
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(out, f"{tag}_none.png"))
    for sh in range(4):   # mark dots with a tiny drawing of the SHAPE: JUMP step, LIN slash, EXP slow rise, LOG fast rise
        big = 4 * HANDLE
        im = Image.new("RGBA", (big, big), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        d.ellipse([6, 6, big - 7, big - 7], fill=DARK + (255,), outline=tuple(colour) + (255,), width=12)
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
        im.resize((HANDLE, HANDLE), Image.LANCZOS).save(os.path.join(out, f"{tag}_mk{sh}.png"))
    im = Image.new("RGBA", (SELH, SELH), (0, 0, 0, 0))
    ImageDraw.Draw(im).ellipse([2, 2, SELH - 3, SELH - 3], outline=(255, 255, 255, 255), width=4)
    im.save(os.path.join(out, f"{tag}_sel.png"))
    Image.new("RGBA", (4, 10), (255, 255, 255, 255)).save(os.path.join(out, f"{tag}_head.png"))

    # the line (as tempoDrift): top strip frame = set * (LEVELS + 1) + level (set: the colour, or the last = white, lit): the line colour from the
    # level's dot down to the bottom; level LEVELS = empty. Bottom mask frame = level: the canvas colour from just below
    # the level's dot down to the bottom (LEVELS = none). Together they leave the span between two levels: a line.
    def yv(lv):
        return H - 3 - round(lv / (LEVELS - 1) * (H - 6))
    sets = colours + [(255, 255, 255)]
    st = Image.new("RGBA", (COLW, H * len(sets) * (LEVELS + 1)), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for n, col in enumerate(sets):
        for lv in range(LEVELS):
            top = (n * (LEVELS + 1) + lv) * H
            d.rectangle([0, top + yv(lv) - 2, COLW - 1, top + H - 1], fill=tuple(col) + (255,))
    st.save(os.path.join(out, f"{tag}_hi.png"))
    st = Image.new("RGBA", (COLW, H * (LEVELS + 1)), (0, 0, 0, 0))
    d = ImageDraw.Draw(st)
    for lv in range(LEVELS):
        top = lv * H
        if yv(lv) + 2 <= H - 1:
            d.rectangle([0, top + yv(lv) + 2, COLW - 1, top + H - 1], fill=CANVAS + (255,))
    st.save(os.path.join(out, f"{tag}_lo.png"))
