"""Shared skin parts for percSeq and scalaSeq (2026-11-22): list controls drawn with buttons.

The MPC's own list overlay (MenuOverlay) opens empty for external plugins (seen on the MPC One G2,
MPC OS 3.10.1, and reported by the Open MPC project), so list parameters are drawn here:

- pad list: a short list (2-6 choices) as amber/grey pads, always on the page (lit = current).
- pop-up list: a field that shows the current choice; a tap opens a panel with one button per
  choice (8 per column, current lit amber); a tap on a choice picks it and the plugin closes the
  panel; X closes it without a change. One UI parameter ("List Open", 0 = none) says which panel
  is open; each panel is shown with a visibility rule (IndexedEnabling) on it.

Labels are put under the buttons: the Open MPC project found that labels on top of buttons take the
taps. Button pictures carry their text (drawn here with Pillow).

The generated pages (tools/gen_ui.py) leave an "empty" slot where a list goes; inject() adds the
list there and gives the slot's Q-Link to the list parameter.
"""
import json
import os
import re

from PIL import Image, ImageDraw, ImageFont

SLOT_X, SLOT_Y, SLOT_W, SLOT_H = [23, 343, 663, 983], [45, 196, 346, 497], 278, 107
ON_C, OFF_C, DARK_C, PANEL_C = (0xd9, 0xa6, 0x4d), (0x3a, 0x3a, 0x3c), (0x1e, 0x1d, 0x1e), (0x26, 0x26, 0x28)
# text sizes on the pages other than SEQ (font height in px, as the MPC's textStyle)
NAME_PX, VALUE_PX = 34, 38               # names (grey) and values (white) of faders, switches, lists, step controls
HEAD_Y, HEAD_H = 4, 44                   # the name / value line at the top of a slot
BODY_Y = 52                              # the control under it (fader strip, pads, field, < value >)
FADER_H = 36                             # the generated fader strip's thickness (set by short_fader_definition)
PAD_PX, PAD2_PX = 26, 22                 # captions of 1-row and 2-row list pads (pictures)
OPT_PX, TITLE_PX = 28, 34                # pop-up list options (pictures) and the pop-up title
ARROW_PX = 34                            # < and > of the step controls (pictures)
TALL_PAD_H = 36                          # 2026-11-24: Snap pads (2 rows) fill the slot
TALL_EXTRA = 50 + 2 * TALL_PAD_H + 4 - SLOT_H   # how far tall pads run below the slot (19 px)
QFRAME_TOP = 36                          # 2026-11-24: a Q-Link frame starts this far above its top control,
                                         # so the MPC's Q badge (about 45 x 34 px) sits above the name
# SEQ page Q-Link panel (2026-11-22, user): names 24 px light grey, values 34 px white, bank titles light grey
SEQ_NAME_PX, SEQ_VALUE_PX, SEQ_LEGEND_C = 24, 34, "ffe8e6df"
# text in pictures: Titillium Web (SIL OFL 1.1, common/fonts with its OFL.txt; user 2026-12-19), the MPC's label font,
# the same on every build machine (was the machine's Helvetica or DejaVu)
FONT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fonts")
FONT_REGULAR = os.path.join(FONT_DIR, "TitilliumWeb-Regular.ttf")
FONT_BOLD = os.path.join(FONT_DIR, "TitilliumWeb-Bold.ttf")


def _font(size, bold=False):
    return ImageFont.truetype(FONT_BOLD if bold else FONT_REGULAR, size)


def text_png(path, w, h, text, bg, fg, size=22, border=None):
    """A button picture: a filled box (bg None = transparent) with centred text."""
    im = Image.new("RGBA", (w, h), (0, 0, 0, 0) if bg is None else bg + (255,))
    d = ImageDraw.Draw(im)
    if border:
        d.rectangle([0, 0, w - 1, h - 1], outline=border + (255,), width=2)
    if text:
        f = _font(size)
        b = d.textbbox((0, 0), text, font=f)
        d.text(((w - (b[2] - b[0])) / 2 - b[0], (h - (b[3] - b[1])) / 2 - b[1]), text, font=f, fill=fg + (255,))
    im.save(path)


def _text_w(text, size):
    """The width in px of text at a font size (as text_png draws it)."""
    return ImageDraw.Draw(Image.new("RGBA", (1, 1))).textbbox((0, 0), text, font=_font(size))[2]


def slot_xy(k):
    """Top-left of slot k (reading order) of the generator's 4 x 4 grid."""
    return SLOT_X[k % 4], SLOT_Y[k // 4]


def qlink_of_slot(k):
    return 13 + (k % 4) - 4 * (k // 4)


def _bounds(rect, visible_when=None):
    """visible_when: a handle or a list of handles; the entry is hidden while any of them is invalid."""
    b = {"version": 2 if visible_when else 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show",
         "whenVisible": "Always", "boundsType": "Absolute", "bounds": rect}
    if visible_when:
        b["additionalInvalidatingHandles"] = list(visible_when) if isinstance(visible_when, (list, tuple)) else [visible_when]
    return b


def _entry(name, wtype, data, rect, visible_when=None):
    return {"version": 2, "componentData": {"version": 1, "name": name, "type": wtype, "data": data},
            "handle remapping": {"version": 1, "map": []}, "bounds": _bounds(rect, visible_when)}


def _label(name, handle, kind, rect, h, colour, just, visible_when=None, style="Regular"):
    return _entry(name, "Label", {"version": 1, "textStyle": {"version": 1, "font": {"version": 1, "name": "Titillium Web",
                  "style": style, "height": float(h)}, "colour": colour, "justification": just, "case": "Original"},
                  "type": kind, "handleName": handle}, rect, visible_when)


def _button(name, handle, on_img, off_img, bid, n, rect, visible_when=None):
    return _entry(name, "Button", {"version": 2, "onImage": on_img, "offImage": off_img, "buttonId": bid,
                                   "numButtonsInGroup": n, "handleName": handle, "gestureBehaviour": "Instant"}, rect, visible_when)


def _header(prefix, pidx, k, value=True, title=None):
    """Name (and value) at the top of a slot, as the kit fader's header. title: shown in place of the name."""
    x, y = slot_xy(k)
    nh = f"WithName[{title}]/Parameter {pidx}" if title else f"Parameter {pidx}"
    # 1.2 sizes: name 34, value 38, each in a full-width box (name left, value right), so nothing is clipped
    out = [_label(f"{prefix}_name", nh, "Name", f"{x + 15} {y + HEAD_Y} 248 {HEAD_H}", NAME_PX, "ffffffff",
                  "left verticallyCentred")]
    if value:
        out.append(_label(f"{prefix}_value", f"Parameter {pidx}", "Value", f"{x + 15} {y + HEAD_Y} 248 {HEAD_H}", VALUE_PX,
                          "ffffffff", "right verticallyCentred"))
    return out


def _local(entries, x0, y0):
    """Children with absolute tab coordinates -> coordinates inside a container at (x0, y0)."""
    for e in entries:
        x, y, w, h = e["bounds"]["bounds"].split()
        e["bounds"]["bounds"] = f"{float(x) - x0:g} {float(y) - y0:g} {w} {h}"
    return entries


class Lists:
    """Collects the list controls of one plugin skin and writes their pictures."""

    def __init__(self, out_dir, tag, list_open_param, n_lists):
        self.out, self.tag, self.lo, self.n = out_dir, tag, list_open_param, n_lists   # n = lists + 1 (state 0 = none)
        self.images = {}
        self.defs = []   # (name, CustomComponentDefinition) for localComponentDefinitions

    def _container(self, name, children, rect, visible_when=None, hide_qlink=False):
        """One entry for a list control (its parts in a custom component), so the page and its Q-Link
        frames see one control of slot size (or one full-page layer for a panel)."""
        x0, y0 = (float(v) for v in rect.split()[:2])
        d = {"version": 4 if hide_qlink else 2, "actions": [],
             "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": "0", "image": ""},
                                "unfocussed": {"version": 1, "colour": "0", "image": ""}},
             "ignoreMousePresses": False, "disableCoarseDataWheel": True}
        if hide_qlink:   # 2026-11-22: version 4: no Q-Link frame over the component while it is shown (ui-reference 4.1)
            d["repeats"] = 1
            d["hideQLinkBounds"] = True
        d["componentsData"] = _local(children, x0, y0)
        self.defs.append((name, d))
        e = _entry(name, name, {"version": 1, "handleName": "Data"}, rect, visible_when)
        e["bounds"]["acceptsHWFocus"] = "Children"
        return [e]

    def definitions_json(self):
        return ",\n".join(json.dumps({"key": n, "value": d}) for n, d in self.defs)

    def _img(self, key, w, h, text, bg, fg, size=22, border=None):
        name = f"{self.tag}_{key}.png"
        self.images[name] = (w, h, text, bg, fg, size, border)
        return name

    def write_images(self):
        for name, args in self.images.items():
            text_png(os.path.join(self.out, name), *args)

    def pad_list(self, prefix, pidx, choices, k, title=None, visible_when=None, on_colours=None, tall=False):
        """A short list in slot k: header (name) and one pad per choice (one row, or 2 rows of 3 for 6).
        on_colours: the lit colour of each choice (default amber).
        tall (2026-11-24, Snap): 2 rows of 36 px pads from y + 50; they run TALL_EXTRA px below the slot, into
        the gap under it (the container is made that much taller)."""
        x, y = slot_xy(k)
        n = len(choices)
        rows = 2 if n > 4 else 1
        per = (n + rows - 1) // rows
        gap = 6
        w = (248 - gap * (per - 1)) // per
        h = 44 if rows == 1 else (TALL_PAD_H if tall else 26)
        out = _header(prefix, pidx, k, value=False, title=title)
        # one caption size for the whole row (user 2026-12-16: no mixed sizes in a selector): the largest size at which
        # every caption fits its pad (2026-11-28: a caption that is cut off shrinks, e.g. ASSIGN "Row Pad")
        px = PAD_PX if rows == 1 else PAD2_PX
        while px > 14 and any(_text_w(c, px) > w for c in choices):
            px -= 1
        for i, c in enumerate(choices):
            r, col = divmod(i, per)
            lit = on_colours[i] if on_colours else ON_C
            tag = "" if lit == ON_C else "_%02x%02x%02x" % lit
            bx, by = x + 15 + col * (w + gap), (y + 50 + r * (h + 4)) if tall else (y + BODY_Y + r * (h + 2))
            on = self._img(f"pad_{w}x{h}_{i}_{c}_on{tag}".replace("/", "-").replace(" ", "_"), w, h, c, lit, DARK_C, px)
            off = self._img(f"pad_{w}x{h}_{i}_{c}_off".replace("/", "-").replace(" ", "_"), w, h, c, OFF_C, (0xe4, 0xe4, 0xe6), px)
            out.append(_button(f"{prefix}_{i}", f"Parameter {pidx}", on, off, i, n, f"{bx} {by} {w} {h}"))
        # 2026-11-25: the container is as tall as the pads (the MPC cuts a child at its container's edge; seen
        # on the MPC One G2: the second row of the tall Snap pads was cut in half)
        return self._container(f"{self.tag}_{prefix}", out, f"{x} {y} {SLOT_W} {SLOT_H + (TALL_EXTRA if tall else 0)}", visible_when)

    def popup_field(self, prefix, pidx, list_id, k, title=None, visible_when=None):
        """The field in slot k: name, a box with the current choice, and a clear button that opens the list."""
        x, y = slot_xy(k)
        box = self._img("field_box", 248, 44, "", PANEL_C, (0, 0, 0), border=(0x6a, 0x6a, 0x6c))
        clear = self._img("clear", 278, 107, "", None, (0, 0, 0))
        out = _header(prefix, pidx, k, value=False, title=title)
        out.append(_entry(f"{prefix}_box", "Image", {"version": 2, "imageType": "Regular", "colour": "0", "image": (box or "Invalid")},
                          f"{x + 15} {y + BODY_Y} 248 44"))
        out.append(_label(f"{prefix}_choice", f"Parameter {pidx}", "Value", f"{x + 15} {y + BODY_Y} 248 44", VALUE_PX, "ffffffff",
                          "horizontallyCentred verticallyCentred"))
        out.append(_button(f"{prefix}_open", f"Parameter {self.lo}", clear, clear, list_id, self.n, f"{x} {y} {SLOT_W} {SLOT_H}"))
        return self._container(f"{self.tag}_{prefix}", out, f"{x} {y} {SLOT_W} {SLOT_H}", visible_when)

    def popup_panel(self, prefix, pidx, choices, list_id, title):
        """The panel for one list: shown while List Open = list_id; placed last on the page (on top)."""
        vis = f"IndexedEnabling/{list_id}/{self.n}/Parameter {self.lo}"
        n = len(choices)
        cols = (n + 7) // 8
        rows = min(8, n)
        # buttons are 150 px wide, 170 px when the longest choice needs it (for example SND HOLD at 28 px)
        bw, bh, gap = 150, 56, 8
        if max(_font(OPT_PX).getlength(c) for c in choices) > bw - 12:
            bw = 170
        pw = cols * bw + (cols - 1) * gap + 32
        ph = 56 + rows * bh + (rows - 1) * gap + 24
        px, py = (1280 - pw) // 2, max(0, (628 - ph) // 2)
        bg = self._img(f"panel_{pw}x{ph}", pw, ph, "", PANEL_C, (0, 0, 0), border=(0x6a, 0x6a, 0x6c))
        out = [_button(f"{prefix}_panel", f"Parameter {self.lo}", bg, bg, list_id, self.n, f"{px} {py} {pw} {ph}"),
               _label(f"{prefix}_title", f"WithName[{title}]/Parameter {pidx}", "Name", f"{px + 16} {py + 6} {pw - 80} 44", TITLE_PX,
                      "ffffffff", "left verticallyCentred")]
        x_img = self._img("close", 44, 44, "X", OFF_C, (0xe4, 0xe4, 0xe6), 24)
        out.append(_button(f"{prefix}_x", f"Parameter {self.lo}", x_img, x_img, 0, self.n, f"{px + pw - 52} {py + 6} 44 44"))
        for i, c in enumerate(choices):
            col, r = divmod(i, 8)
            bx, by = px + 16 + col * (bw + gap), py + 56 + r * (bh + gap)
            key = re.sub(r"[^A-Za-z0-9]+", "_", c) or "dash"
            on = self._img(f"opt_{i}_{key}_{bw}_on", bw, bh, c, ON_C, DARK_C, OPT_PX)
            off = self._img(f"opt_{i}_{key}_{bw}_off", bw, bh, c, OFF_C, (0xe4, 0xe4, 0xe6), OPT_PX)
            out.append(_button(f"{prefix}_{i}", f"Parameter {pidx}", on, off, i, n, f"{bx} {by} {bw} {bh}"))
        return self._container(f"{self.tag}_{prefix}", out, "0 0 1280 628", vis, hide_qlink=True)


    def text_button(self, prefix, pidx, label, k):
        """A text button that fills slot k (grey; lit amber while its parameter is on, for example armed)."""
        x, y = slot_xy(k)
        on = self._img(f"tb_{label}_on", 248, 90, label, ON_C, DARK_C, NAME_PX)
        off = self._img(f"tb_{label}_off", 248, 90, label, OFF_C, (0xe4, 0xe4, 0xe6), NAME_PX)
        out = [_button(f"{prefix}_b", f"Parameter {pidx}", on, off, 1, 1, f"{x + 15} {y + 8} 248 90")]
        return self._container(f"{self.tag}_{prefix}", out, f"{x} {y} {SLOT_W} {SLOT_H}")

    def seq_cell(self, prefix, pidx, rect, drag=True, quiet_knob=False):
        """A touch cell of the SEQ page Q-Link panel (2026-11-22): a tap selects the Q-Link column
        (Mouse Down -> Q-Link), a double-tap or Enter opens the big knob editor, and (drag=True) a
        vertical drag on the value changes it. The value text is drawn here (34 px, white); the name
        label stays on the page under the cell. Same structure as the generated kit faders (a container
        with the actions and a Knob inside), which select their column on the G2.
        drag=False: the value is a Label (no drag), for values the plugin limits (a drag could jump)."""
        # quiet_knob (scalaMPE 2026-12-01): the drag knob's own text is transparent (on the MPC One G2 it drew a second,
        # lower copy of the value under the label)
        name = ("seqCellDragQuiet" if quiet_knob else "seqCellDrag") if drag else "seqCellStep"
        if not any(n == name for n, _ in self.defs):
            w, h = (float(v) for v in rect.split()[2:])
            style = {"version": 1, "font": {"version": 1, "name": "Titillium Web", "style": "SemiBold",
                                            "height": float(SEQ_VALUE_PX)},
                     "colour": "ffffffff", "justification": "left verticallyCentred", "case": "Original"}
            focus = _entry("focus", "Focus", {"version": 1, "backgroundColour": "19ffffff", "outlineColour": "ffe4e4e6",
                                              "backgroundInset": 2.0, "outlineThickness": 1.0}, f"0 0 {w:g} {h:g}")
            focus["bounds"]["whenVisible"] = "WhenFocussed"
            vrect = f"2 {h - 44:g} {w - 4:g} 42"
            # the value text is a Label: the ValueSlider knob drew no text on the G2 (user photo, 2026-11-22)
            value = [_entry("value", "Label", {"version": 1, "textStyle": style, "type": "Value", "handleName": "Data"}, vrect)]
            if drag:   # the knob on top of the label takes the drag
                kstyle = dict(style, colour="00000000") if quiet_knob else style
                value.append(_entry("drag", "Knob", {"version": 4, "knobType": "ValueSlider", "textStyle": kstyle,
                                                     "dragOrientation": "Vertical", "handleName": "Data"}, vrect))
            act = lambda on, handler, extra: {"version": 1, "onAction": on, "handler": handler, "handleName": "Data",
                                              "additionalData": extra}
            self.defs.append((name, {"version": 2,
                                     "actions": [act("Mouse Down", "Q-Link", ""),
                                                 act("Double Click", "Show Overlay", "knob overlay"),
                                                 act("Enter Pressed", "Show Overlay", "knob overlay")],
                                     "backgroundData": {"version": 1, "focussed": {"version": 1, "colour": "0", "image": ""},
                                                        "unfocussed": {"version": 1, "colour": "0", "image": ""}},
                                     "ignoreMousePresses": False, "disableCoarseDataWheel": True,
                                     "componentsData": [focus] + value}))
        e = _entry(prefix, name, {"version": 1, "handleName": "Data"}, rect)
        e["handle remapping"]["map"] = [{"key": "Data", "value": f"Parameter {pidx}"}]
        e["bounds"]["acceptsHWFocus"] = "Yes"
        return e

    def step_control(self, prefix, pidx, prev_idx, next_idx, k, title=None, visible_when=None):
        """A < value > control in slot k: the name on top, then a < button, the value and a > button.
        The buttons are momentary parameters (prev_idx, next_idx) that the plugin acts on and sets back to 0.
        Used where the plugin limits the value (a fader handle would spring back)."""
        x, y = slot_xy(k)
        bw, bh = 64, 48
        lt = self._img("step_prev", bw, bh, "<", OFF_C, (0xe4, 0xe4, 0xe6), ARROW_PX)
        gt = self._img("step_next", bw, bh, ">", OFF_C, (0xe4, 0xe4, 0xe6), ARROW_PX)
        out = _header(prefix, pidx, k, value=False, title=title)
        out.append(_button(f"{prefix}_prev", f"Parameter {prev_idx}", lt, lt, 1, 1, f"{x + 15} {y + BODY_Y} {bw} {bh}"))
        out.append(_label(f"{prefix}_value", f"Parameter {pidx}", "Value", f"{x + 15 + bw} {y + BODY_Y} {248 - 2 * bw} {bh}",
                          VALUE_PX, "ffffffff", "horizontallyCentred verticallyCentred"))
        out.append(_button(f"{prefix}_next", f"Parameter {next_idx}", gt, gt, 1, 1, f"{x + 263 - bw} {y + BODY_Y} {bw} {bh}"))
        return self._container(f"{self.tag}_{prefix}", out, f"{x} {y} {SLOT_W} {SLOT_H}", visible_when)


def enlarge_kit(head):
    """The generated kit components (TUI.json text before the tabs) with the 1.2 text sizes:
    faders: name and value on one line, each in a full-width box; switches: name and On/Off larger."""
    import re as _re
    def block(text, key):
        i = text.index(f'"key": "{key}"')
        j = text.find('"key": "', i + 10)
        return i, (j if j > 0 else len(text))
    def sub_label(seg, height, rect, new_h, new_rect, just=None):
        # rect: one bounds string, or a tuple of them (the SDK generator's positions differ by version: SDK 1.2 moved the
        # fader name and value from y 8 to y 6)
        rects = rect if isinstance(rect, tuple) else (rect,)
        alt = "|".join(_re.escape(r) for r in rects)
        pat = _re.compile(r'("height": )' + _re.escape(height) + r'(.*?"justification": ")([^"]*)(".*?"bounds": ")(?:' + alt + ')"',
                          _re.S)
        m = pat.search(seg)
        assert m, (height, rect)
        rep = m.group(1) + new_h + m.group(2) + (just or m.group(3)) + m.group(4) + new_rect + '"'
        return seg[:m.start()] + rep + seg[m.end():]
    for key in ("faderUni", "faderBi"):
        if f'"key": "{key}"' not in head:
            continue
        i, j = block(head, key)
        seg = head[i:j]
        seg = sub_label(seg, "24.0", ("15 8 135 34", "15 6 135 34"), f"{NAME_PX}.0", f"15 {HEAD_Y} 248 {HEAD_H}", "left verticallyCentred")
        seg = sub_label(seg, "26.0", ("150 8 113 34", "150 6 113 34"), f"{VALUE_PX}.0", f"15 {HEAD_Y} 248 {HEAD_H}", "right verticallyCentred")
        head = head[:i] + seg + head[j:]
    if '"key": "toggle"' in head:
        i, j = block(head, "toggle")
        seg = head[i:j]
        seg = sub_label(seg, "26.0", "15 12 170 36", f"{NAME_PX}.0", f"15 6 170 {HEAD_H}")
        seg = sub_label(seg, "30.0", "15 52 170 42", f"{VALUE_PX}.0", f"15 52 170 46")
        head = head[:i] + seg + head[j:]
    return head


def split_tabs(tui):
    """The generated TUI.json text -> (text before the tabs array, tabs as Python objects, text after).
    The tabs hold no duplicate keys (only the overlay definitions do), so they parse as JSON."""
    i = tui.index('"tabs": [') + len('"tabs": ')
    depth, j = 0, i
    while True:
        ch = tui[j]
        if ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
            if depth == 0:
                break
        elif ch == '"':
            j += 1
            while tui[j] != '"':
                j += 2 if tui[j] == "\\" else 1
        j += 1
    def no_dups(pairs):
        keys = [k for k, _ in pairs]
        assert len(keys) == len(set(keys)), f"duplicate keys in a tab: {keys}"
        return dict(pairs)
    return tui[:i], json.loads(tui[i:j + 1], object_pairs_hook=no_dups), tui[j + 1:]


def add_to_tab(tab, entries):
    """Append entries on top of a tab (version-1 tab with an inline root)."""
    tab["componentDefinition"]["componentsData"].extend(entries)


def add_definitions(head, lists):
    """Put the containers' definitions into the TUI.json text before the tabs."""
    key = '"localComponentDefinitions": ['
    assert head.count(key) == 1
    return head.replace(key, key + "\n" + lists.definitions_json() + ",", 1) if lists.defs else head


def bank_taps(head, tail, tabs, links):
    """A touch on a control selects its Q-Link bank only when its "Q-Link" action names a parameter of the page's Q-Link
    map. Where a Q-Link turns a helper parameter instead of the control's own, the control gets a copy of its component
    whose action names the helper. links: tab name -> {the control's parameter number: the helper's}. Call it on the final
    head (all definitions in it) before the tabs are written; returns the new head."""
    page = json.loads(head + "[]" + tail)["pageData"]
    defs = {d["key"]: d["value"] for d in page["componentDefinitions"]["localComponentDefinitions"]}
    new = {}
    for t in tabs:
        m, done = links.get(t["tabName"], {}), set()
        for e in t["componentDefinition"]["componentsData"]:
            d = defs.get(e["componentData"]["type"])
            data = next((x["value"] for x in (e.get("handle remapping") or {}).get("map", []) if x["key"] == "Data"), "")
            own = int(data.rsplit("Parameter ", 1)[1]) if "Parameter " in data else -1
            if d is None or own not in m or not any(a["handler"] == "Q-Link" for a in d["actions"]):
                continue
            name = f"{e['componentData']['type']}_q{m[own]}"
            c = json.loads(json.dumps(d))
            for a in c["actions"]:
                if a["handler"] == "Q-Link":
                    a["handleName"] = f"Parameter {m[own]}"
            new[name] = c
            e["componentData"]["type"] = name
            done.add(own)
        assert done or not m, f"{t['tabName']}: no control found for the Q-Link helpers"
    key = '"localComponentDefinitions": ['
    assert head.count(key) == 1
    return head.replace(key, key + "\n" + "".join(json.dumps({"key": n, "value": d}) + ",\n" for n, d in new.items()), 1)


def set_qlink(qlinks, tab_number, k, pidx):
    for m in qlinks["Screen Mode Q-Links"]["map"]:
        if m["Tab"] == tab_number:
            m["Q-Links"][f"Q-Link {qlink_of_slot(k)}"] = pidx


def shift_tab(tab, dy):
    """2026-11-24: move every control of a tab dy px down (the CHANCE header strip)."""
    for e in tab["componentDefinition"]["componentsData"]:
        b = e["bounds"]
        if b.get("boundsType") == "Absolute":
            x, y, w, h = b["bounds"].split()
            b["bounds"] = f"{x} {float(y) + dy:g} {w} {h}"


def short_fader_definition(head, width):
    """2026-11-24: a copy of the generated faderUni component ('faderUniShort') whose strip is width px long
    (fader_h_uni_short.png); the name / value header stays full width."""
    key = '"key": "faderUni"'
    i = head.index(key)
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
    block = head[start:j + 1]
    short = block.replace(key, '"key": "faderUniShort"').replace('"fader_h_uni.png"', '"fader_h_uni_short.png"')
    # the strip's bounds as the SDK generator wrote them (1.1: 15 54 248 36; 1.2: 15 50 248 48); its thickness is kept
    # in FADER_H for the short strip picture
    m = re.search(r'("fader_h_uni_short\.png".*?"bounds": "15 \d+ )248 (\d+)"', short, re.S)
    assert m and short.count("fader_h_uni_short.png") == 1
    global FADER_H
    FADER_H = int(m.group(2))
    short = short[:m.start()] + m.group(1) + f'{width} {FADER_H}"' + short[m.end():]
    return head[:j + 1] + ",\n" + short + head[j + 1:]


def xypad(name, xh, yh, img, rect, visible_when=None):
    return _entry(name, "XYPad", {"version": 1, "xPositionHandle": xh, "yPositionHandle": yh, "image": img}, rect, visible_when)


def finger_list(tag, header, rows_p, sel_p, tx_p, bar_p, x, y_head, y0, w, rows, none_img, bar_imgs, vis=None,
                head_px=24, head_colour="ffffffff"):
    """A finger-scrolled list (first built for percSeq's ASSIGN page; logic in common/finger_list.h).
    rows_p / sel_p: parameter index of row 0's text / picked flag (consecutive); tx_p: touch X (Y = tx_p + 1);
    bar_p: position bar piece 0 X (then Y, then piece 1 X ...). Rows are 52 px at a 56 px pitch, 34 px text; the
    picked row amber with dark text; the touch pad runs 16 px left of and 16 px below the rows; the bar (6 px) is
    right of the list. Returns (entries on top, entries for the bottom of the page)."""
    V = list(vis or [])
    ROWH, PITCH, PADB, PADL = 52, 56, 16, 16
    out, under = [], []
    if header:   # a Name label with a fixed name (Text labels did not draw on the MPC One G2, scalaMPE 2026-12-01)
        out.append(_label(f"{tag}_hdr", f"WithName[{header}]/Parameter {rows_p}", "Name", f"{x} {y_head} {w} 40", head_px, head_colour,
                          "left verticallyCentred", V or None))
    for r in range(rows):
        y = y0 + r * PITCH
        sel = f"IndexedEnabling/1/2/Parameter {sel_p + r}"
        out.append(_entry(f"{tag}_bg{r}", "Image", {"version": 2, "imageType": "Regular", "colour": "ff242426", "image": "Invalid"},
                          f"{x} {y} {w} {ROWH}", V or None))
        out.append(_label(f"{tag}_row{r}", f"Parameter {rows_p + r}", "Value", f"{x + 10} {y} {w - 14} {ROWH}", 34, "ffffffff",
                          "left verticallyCentred", V or None))
        out.append(_entry(f"{tag}_hi{r}", "Image", {"version": 2, "imageType": "Regular", "colour": "ffd9a64d", "image": "Invalid"},
                          f"{x} {y} {w} {ROWH}", V + [sel]))
        out.append(_label(f"{tag}_rowd{r}", f"Parameter {rows_p + r}", "Value", f"{x + 10} {y} {w - 14} {ROWH}", 34, "ff1e1d1e",
                          "left verticallyCentred", V + [sel]))
    h = rows * PITCH - 4
    out.append(xypad(f"{tag}_touch", f"ResetOnGestureEnd/Parameter {tx_p}", f"ResetOnGestureEnd/Parameter {tx_p + 1}", none_img,
                     f"{x - PADL} {y0} {w + PADL} {h + PADB}", V or None))
    bx = x + w + 4
    for k in range(10):
        under.append(xypad(f"{tag}_bar{k}", f"Parameter {bar_p + 2 * k}", f"Parameter {bar_p + 2 * k + 1}", bar_imgs[k],
                           f"{-30} {y0} {bx + 30 + 6} {h + (1 << k)}", V or None))
    return out, under


def bar_pictures(out_dir, tag):
    """The position bar pieces (6 px wide, 1 .. 512 px high, grey) and a transparent puck. Returns (none, [bars])."""
    none = f"{tag}_none.png"
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(out_dir, none))
    bars = []
    for k in range(10):
        n = f"{tag}_bar{k}.png"
        Image.new("RGBA", (6, 1 << k), (0x8a, 0x88, 0x85, 255)).save(os.path.join(out_dir, n))   # as percSeq
        bars.append(n)
    return none, bars


# ---- 48 px touch areas (user 2026-12-19, review DM-9 / GT-19: the SDK's minimum touch size) -------------------------
TOUCH_MIN = 48
TOUCH_NONE = "touch_none.png"


def touch_none_picture(out_dir):
    """The transparent picture of the touch areas (write it once per skin)."""
    from PIL import Image
    Image.new("RGBA", (2, 2), (0, 0, 0, 0)).save(os.path.join(out_dir, TOUCH_NONE))


def _rect(c):
    b = c.get("bounds", {})
    if b.get("boundsType") != "Absolute":
        return None
    try:
        x, y, w, h = (int(float(v)) for v in str(b.get("bounds", "")).split())
    except ValueError:
        return None
    return x, y, w, h


def touch_areas(components, minpx=TOUCH_MIN, qlinks=(), with_src=False):
    """Adds an invisible button of at least minpx x minpx over each visible picture button that is smaller (same
    parameter, button id and visibility; the picture and its size stay). An area grows evenly on each short side but
    stops halfway to a separate button, so two areas never overlap. Returns the new entries; with_src: (button, entry)
    pairs. 2026-12-20: put each entry right after its button (touch_pass), not last: an entry on top of everything took
    touches through a panel that covers its button (percSeq / scalaSeq LOCK ASSIGN under the ASSIGN panel)."""
    btns = [(c, _rect(c)) for c in components if c.get("componentData", {}).get("type") == "Button" and _rect(c)]
    def apart(a, b):   # no overlap at all
        return a[0] + a[2] <= b[0] or b[0] + b[2] <= a[0] or a[1] + a[3] <= b[1] or b[1] + b[3] <= a[1]
    out = []
    for c, r in btns:
        d = c["componentData"]["data"]
        if d.get("onImage") == TOUCH_NONE or (r[2] >= minpx and r[3] >= minpx):
            continue
        x, y, w, h = r
        others = [o for _, o in btns if o is not r and apart(o, r)]
        def grow(need, lo_room, hi_room):
            g = max(0, need)
            a = min(g // 2 + g % 2, lo_room); b = min(g // 2, hi_room)
            return a, b
        # room on each side: half the gap to the nearest separate button that faces this one
        up = down = left = right = 10 ** 6
        for ox, oy, ow, oh in others:
            if ox < x + w and x < ox + ow:   # same columns: above / below
                if oy + oh <= y: up = min(up, (y - (oy + oh)) // 2)
                if oy >= y + h: down = min(down, (oy - (y + h)) // 2)
            if oy < y + h and y < oy + oh:   # same rows: left / right
                if ox + ow <= x: left = min(left, (x - (ox + ow)) // 2)
                if ox >= x + w: right = min(right, (ox - (x + w)) // 2)
        # the Q-Link rectangles (the SDK checks that no control crosses their edges): an area stays inside the rectangle
        # its button is in, and out of the rectangles its button is not in
        up, left = min(up, y), min(left, x)   # the page: 1280 x 628
        down, right = min(down, max(0, 628 - (y + h))), min(right, max(0, 1280 - (x + w)))
        crosses = False
        for q in qlinks:
            try:
                qx, qy, qw, qh = (int(float(v)) for v in str(q).split())
            except ValueError:
                continue
            inside = qx <= x and qy <= y and x + w <= qx + qw and y + h <= qy + qh
            if not inside and not apart((qx, qy, qw, qh), r):
                crosses = True   # the button itself already crosses the rectangle's edge: no area
            if inside:
                up = min(up, y - qy); down = min(down, qy + qh - (y + h)); left = min(left, x - qx); right = min(right, qx + qw - (x + w))
            elif apart((qx, qy, qw, qh), r):
                if qx < x + w and x < qx + qw:
                    if qy + qh <= y: up = min(up, y - (qy + qh))
                    if qy >= y + h: down = min(down, qy - (y + h))
                if qy < y + h and y < qy + qh:
                    if qx + qw <= x: left = min(left, x - (qx + qw))
                    if qx >= x + w: right = min(right, qx - (x + w))
        if crosses:
            continue
        t, bt = grow(minpx - h, up, down)
        l, rt = grow(minpx - w, left, right)
        if t + bt + l + rt == 0:
            continue   # no room to grow: no copy
        e = _entry(c["componentData"]["name"] + "_t", "Button",
                   {**d, "onImage": TOUCH_NONE, "offImage": TOUCH_NONE},
                   f"{x - l} {y - t} {w + l + rt} {h + t + bt}",
                   c["bounds"].get("additionalInvalidatingHandles"))
        out.append((c, e) if with_src else e)
    return out


def touch_pass(out_dir):
    """Adds the 48 px touch areas (touch_areas) to every tab of out_dir/TUI.json, after the old ones are removed, and
    writes their transparent picture. Run after the skin is written."""
    p = os.path.join(out_dir, "TUI.json")
    head, tabs, tail = split_tabs(open(p).read())
    added = 0
    for t in tabs:
        cd = t.get("componentDefinition", {})
        comps = [c for c in cd.get("componentsData", [])
                 if not (c.get("componentData", {}).get("type") == "Button"
                         and c["componentData"].get("data", {}).get("onImage") == TOUCH_NONE)]
        new = touch_areas(comps, qlinks=t.get("qlinkBoundsData") or [], with_src=True)
        after = {id(c): e for c, e in new}
        merged = []
        for c in comps:   # each touch area right after its button: the same layer (2026-12-20)
            merged.append(c)
            if id(c) in after:
                merged.append(after[id(c)])
        cd["componentsData"] = merged
        added += len(new)
    with open(p, "w") as f:
        f.write(head + json.dumps(tabs, indent=1) + tail)
    touch_none_picture(out_dir)
    print(f"touch areas: {added} (48 px)")
