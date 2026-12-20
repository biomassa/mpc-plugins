"""The search of the ASSIGN panels' PARAM list (user decisions 2026-12-16, notes/mpc-plugins/mockups/search/A).

The field sits right of the PARAM heading: it shows the search text, or a dim SEARCH while the text is empty. A tap
on the field opens (or closes) the keyboard; while it is open, DONE (right of the field) closes it. The keyboard
covers the left part of the panel (the plugin hides its controls there while it is open): heading SEARCH, a QWERTY
keyboard (123 swaps the top row to digits; it shows ABC then), DEL, SPACE, CLEAR. One touch pad covers the keys;
the plugin works out the key (common/search_kbd.h, the same geometry). A key lights amber while the finger is on it.

Parameters (by name, looked up in the plugin's index map): "Search Open", "Kbd X", "Kbd Y", "Kbd Lit" (0 none,
key + 1), "Kbd Digits", "Search Text", "Search Empty", "Search No Match".
"""
import os

import skin_ui

AMBER, GREY, FIELD, BORDER = (0xd9, 0xa6, 0x4d), (0x3a, 0x3a, 0x3c), (0x26, 0x26, 0x28), (0x6a, 0x6a, 0x6c)
DARK, LIGHT, DIM = (0x1e, 0x1d, 0x1e), (0xe4, 0xe4, 0xe6), (0xff, 0xff, 0xff)   # DIM: white (user 2026-12-19: no dark grey text)
LABEL = "ffffffff"
# key geometry: as common/search_kbd.h
KX, KY, KW, KH, KG = 20, 150, 58, 64, 4
ROW_OFF = (0, 31, 62)
PAD = (KX, KY, 616, 4 * KH + 3 * KG)
LETTERS, DIGITS = "QWERTYUIOPASDFGHJKLZXCVBNM", "1234567890"


def keys():
    """(caption, digits caption or None, x, y, w, h) for key index 0..29, as skbd::keyBox."""
    row_y = [KY + r * (KH + KG) for r in range(4)]
    out = []
    for i in range(26):
        r = 0 if i < 10 else 1 if i < 19 else 2
        c = i if r == 0 else i - 10 if r == 1 else i - 19
        out.append((LETTERS[i], DIGITS[i] if r == 0 else None, KX + ROW_OFF[r] + c * (KW + KG), row_y[r], KW, KH))
    out.append(("DEL", None, KX + ROW_OFF[2] + 7 * (KW + KG), row_y[2], 2 * KW + KG, KH))
    out.append(("123", "ABC", KX, row_y[3], 120, KH))
    out.append(("SPACE", None, KX + 124, row_y[3], 330, KH))
    out.append(("CLEAR", None, KX + 458, row_y[3], 158, KH))
    return out


def _image(name, rect, img, vis=None):
    return skin_ui._entry(name, "Image", {"version": 2, "imageType": "Regular", "colour": "0", "image": (img or "Invalid")},
                          rect, vis)


def search_entries(tag, P, field, done, none_img, img="sr"):
    """The field + DONE (always part of the panel) and the keyboard (shown while Search Open).
    field: (x, y, w, h) right of the PARAM heading; done: (x, y, w, h) right of the field; tag: entry names (one per
    panel); img: the picture file prefix (one set for all panels of a plugin).
    Returns (entries, pictures {file: (w, h, text, bg, fg, size)}): the caller adds the entries ABOVE the panel's
    touch guard and writes the pictures."""
    prm = lambda n: f"Parameter {P[n]}"
    is_open = f"IndexedEnabling/1/2/{prm('Search Open')}"
    empty = f"IndexedEnabling/1/2/{prm('Search Empty')}"
    digits_off, digits_on = f"IndexedEnabling/0/2/{prm('Kbd Digits')}", f"IndexedEnabling/1/2/{prm('Kbd Digits')}"
    pics = {}
    fx, fy, fw, fh = field
    dx, dy, dw, dh = done
    pics[f"{img}_srfield.png"] = ("FIELD", fw, fh)
    pics[f"{img}_srdone.png"] = (dw, dh, "DONE", AMBER, DARK, 22)
    out = [_image(f"{tag}srf", f"{fx} {fy} {fw} {fh}", f"{img}_srfield.png"),
           skin_ui._label(f"{tag}srph", f"WithName[SEARCH]/{prm('Search Text')}", "Name", f"{fx + 12} {fy} {fw - 20} {fh}", 28,
                          "ffffffff", "left verticallyCentred", [empty]),
           skin_ui._label(f"{tag}srtx", prm("Search Text"), "Value", f"{fx + 12} {fy} {fw - 20} {fh}", 28, "ffffffff",
                          "left verticallyCentred"),
           # the field is a button: a tap opens (or closes) the keyboard. Field and DONE are 40 px pictures; their touch
           # areas are 48 px (4 px above and below; user 2026-12-16, the SDK's minimum touch size)
           skin_ui._button(f"{tag}srbtn", prm("Search Open"), none_img, none_img, 1, 1, f"{fx} {fy - 4} {fw} {fh + 8}"),
           _image(f"{tag}srdonei", f"{dx} {dy} {dw} {dh}", f"{img}_srdone.png", [is_open]),
           skin_ui._button(f"{tag}srdone", prm("Search Open"), none_img, none_img, 1, 1, f"{dx} {dy - 4} {dw} {dh + 8}", [is_open])]
    # the keyboard
    out.append(skin_ui._label(f"{tag}srhd", f"WithName[SEARCH]/{prm('Search Text')}", "Name", "40 60 400 40", 28, LABEL,
                              "left verticallyCentred", [is_open]))
    for k, (cap, dcap, x, y, w, h) in enumerate(keys()):
        rect = f"{x} {y} {w} {h}"
        lit = f"IndexedEnabling/{k + 1}/{len(keys()) + 1}/{prm('Kbd Lit')}"
        size = 26 if len(cap) == 1 else 22
        for face, cond in ((cap, digits_off), (dcap, digits_on)) if dcap else ((cap, None),):
            nm = face.lower()
            pics[f"{img}_k_{nm}.png"] = (w, h, face, GREY, LIGHT, size)
            pics[f"{img}_k_{nm}_on.png"] = (w, h, face, AMBER, DARK, size)
            vis = [is_open] + ([cond] if cond else [])
            out.append(_image(f"{tag}k{k}{nm}", rect, f"{img}_k_{nm}.png", vis))
            out.append(_image(f"{tag}k{k}{nm}l", rect, f"{img}_k_{nm}_on.png", vis + [lit]))
    x, y, w, h = PAD
    # ResetOnGestureEnd: X and Y go back to 0 when the finger lifts (the lift types the key), as the finger lists
    out.append(skin_ui.xypad(f"{tag}srpad", f"ResetOnGestureEnd/{prm('Kbd X')}", f"ResetOnGestureEnd/{prm('Kbd Y')}", none_img,
                             f"{x} {y} {w} {h}", [is_open]))
    return out, pics


def no_match(tag, P, rect):
    """The dim "no match" line in the PARAM list's second row (shown while nothing matches)."""
    prm = lambda n: f"Parameter {P[n]}"
    return skin_ui._label(f"{tag}srnm", f"WithName[no match]/{prm('Search No Match')}", "Name", rect, 34, "ffffffff",
                          "left verticallyCentred", [f"IndexedEnabling/1/2/{prm('Search No Match')}"])


def write_pictures(out_dir, pics, text_png):
    """Writes the pictures: text_png(path, w, h, text, bg, fg, size) for buttons, a bordered box for the field."""
    from PIL import Image, ImageDraw
    for name, a in pics.items():
        path = os.path.join(out_dir, name)
        if a[0] == "FIELD":
            w, h = a[1], a[2]
            im = Image.new("RGBA", (w, h), DARK + (255,))
            ImageDraw.Draw(im).rectangle([0, 0, w - 1, h - 1], outline=BORDER + (255,), width=2)
            im.save(path)
        else:
            text_png(path, *a)
