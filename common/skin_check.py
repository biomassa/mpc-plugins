#!/usr/bin/env python3
"""skin_check.py - checks a plugin's built skin against the plugin itself (user 2026-12-13).

Run from a plugin's tests/run.sh after the build:
    python3 ../common/skin_check.py <plugin folder> [--opens "Button Param:Panel Param" ...]

It reads build/params.json, the built Plugin Skins/TUI.json and Q-Links.json, and asks the native build
(build/native/*.dylib or *.so) for each parameter's integer range (VST2 effGetParameterProperties, which the SDK
framework fills for Int and Choice parameters).

Checks:
  (a) frames: a film-strip Image driven by an Int or Choice parameter has one frame per value
      (max - min + 1 == numFrames). The MPC picks frame round(normalised x (numFrames - 1)), so a mismatch draws
      the wrong frames (driftLoop MSEG line, 2026-12-13).
  (b) limit: no skin handle or Q-Link uses a parameter number the MPC ignored. MEASURED on the MPC One G2
      2026-12-13 (driftLoop 0.6.x MSEG pages): parameters up to #3916 worked, #4385 and higher did nothing.
      Numbers from 3917 to 4384 are not measured: a warning.
  (c) panels: --opens "A:B": on every page with a button that sets parameter A, some part is shown by
      parameter B (an IndexedEnabling step above 0), i.e. the panel that A opens is on that page
      (driftLoop MSEG DEST lines, 2026-12-13).
  (d) redraw (a warning, review C-2 audit, user 2026-12-19): an XYPad whose value changes at run time (a touch pad or a
      parameter-driven marker) over film strips that are visible with it. MEASURED on the MPC One G2 2026-12-19: when a
      component's value changes, the MPC redraws the visible film strips inside its bounds, about 0.16 us per px2 of
      strip per change (driftMod MSEG drag: 300 strips, 97 % of a core); hidden strips and strips outside the bounds
      cost nothing. Warns above REDRAW_MS per change. A strip counts when its visibility conditions are a subset of the
      XYPad's (shown whenever the XYPad is); a strip with its own condition (hidden while dragging) does not.
  (e) touch layers (2026-12-20): each 48 px touch area of a small button (skin_ui.touch_areas: "<name>_t", picture
      touch_none.png) comes right after its button in the same list, so it is on the button's layer. MEASURED on the
      MPC 2026-12-20: touch areas appended last (on top) took touches through the open ASSIGN panel (percSeq / scalaSeq
      LOCK: a tap on a TRACK row opened another lock's panel).

Exit code 0: all checks pass (warnings allowed); 1: a check failed; 2: the files or the plugin could not be read.
"""

import argparse
import ctypes
import glob
import json
import os
import re
import sys

LIMIT_OK, LIMIT_DEAD = 3916, 4385   # measured (see above)
US_PER_PX2, REDRAW_MS = 0.16, 20.0   # check (d): measured cost; warning limit per change

# ---- the plugin's integer ranges, from its native build ----------------------------------------------------------

VstIntPtr = ctypes.c_ssize_t
CALLBACK = ctypes.CFUNCTYPE(VstIntPtr, ctypes.c_void_p, ctypes.c_int32, ctypes.c_int32, VstIntPtr, ctypes.c_void_p,
                            ctypes.c_float)
DISPATCH = ctypes.CFUNCTYPE(VstIntPtr, ctypes.c_void_p, ctypes.c_int32, ctypes.c_int32, VstIntPtr, ctypes.c_void_p,
                            ctypes.c_float)


class AEffect(ctypes.Structure):   # framework/mpc_vst2_abi.h
    _fields_ = [("magic", ctypes.c_int32), ("dispatcher", DISPATCH), ("process", ctypes.c_void_p),
                ("setParameter", ctypes.c_void_p), ("getParameter", ctypes.c_void_p),
                ("numPrograms", ctypes.c_int32), ("numParams", ctypes.c_int32), ("numInputs", ctypes.c_int32),
                ("numOutputs", ctypes.c_int32), ("flags", ctypes.c_int32), ("resvd1", VstIntPtr),
                ("resvd2", VstIntPtr), ("initialDelay", ctypes.c_int32), ("realQualities", ctypes.c_int32),
                ("offQualities", ctypes.c_int32), ("ioRatio", ctypes.c_float), ("object", ctypes.c_void_p),
                ("user", ctypes.c_void_p), ("uniqueID", ctypes.c_int32), ("version", ctypes.c_int32),
                ("processReplacing", ctypes.c_void_p), ("processDoubleReplacing", ctypes.c_void_p),
                ("future", ctypes.c_char * 56)]


class VstParameterProperties(ctypes.Structure):   # framework/mpc_vst2_abi.h
    _fields_ = [("stepFloat", ctypes.c_float), ("smallStepFloat", ctypes.c_float), ("largeStepFloat", ctypes.c_float),
                ("label", ctypes.c_char * 64), ("flags", ctypes.c_int32), ("minInteger", ctypes.c_int32),
                ("maxInteger", ctypes.c_int32), ("stepInteger", ctypes.c_int32), ("largeStepInteger", ctypes.c_int32),
                ("shortLabel", ctypes.c_char * 8), ("displayIndex", ctypes.c_int16), ("category", ctypes.c_int16),
                ("numParametersInCategory", ctypes.c_int16), ("reserved", ctypes.c_int16),
                ("categoryLabel", ctypes.c_char * 24), ("future", ctypes.c_char * 16)]


EFF_OPEN, EFF_CLOSE, EFF_GET_PARAM_PROPS = 0, 1, 56
USES_INT_MIN_MAX = 1 << 1   # kVstParameterUsesIntegerMinMax (framework/mpc_vst2_abi.h)
AUDIO_MASTER_VERSION = 1


def int_ranges(lib_path):
    """{parameter index: (min, max)} for the plugin's Int and Choice parameters."""
    lib = ctypes.CDLL(os.path.abspath(lib_path))
    main = lib.VSTPluginMain
    main.restype = ctypes.POINTER(AEffect)
    main.argtypes = [CALLBACK]

    def host(effect, opcode, index, value, ptr, opt):
        return 2400 if opcode == AUDIO_MASTER_VERSION else 0

    cb = CALLBACK(host)
    eff = main(cb)
    if not eff:
        raise RuntimeError(f"{lib_path}: VSTPluginMain returned no effect")
    e = eff.contents
    e.dispatcher(eff, EFF_OPEN, 0, 0, None, 0.0)
    out = {}
    for i in range(e.numParams):
        pp = VstParameterProperties()
        if e.dispatcher(eff, EFF_GET_PARAM_PROPS, i, 0, ctypes.byref(pp), 0.0) and pp.flags & USES_INT_MIN_MAX:
            out[i] = (pp.minInteger, pp.maxInteger)
    n = e.numParams
    e.dispatcher(eff, EFF_CLOSE, 0, 0, None, 0.0)
    return out, n, cb


# ---- the skin ------------------------------------------------------------------------------------------------------

PARAM = re.compile(r"Parameter (\d+)")


def definitions(tui):
    """{name: component definition} for every custom component in the skin."""
    defs = {}

    def walk(o):
        if isinstance(o, dict):
            if "key" in o and isinstance(o.get("value"), dict) and "componentsData" in o["value"]:
                defs[o["key"]] = o["value"]
            for v in o.values():
                walk(v)
        elif isinstance(o, list):
            for v in o:
                walk(v)
    walk(tui)
    return defs


def tabs(tui):
    out = []

    def walk(o):
        if isinstance(o, dict):
            if "tabName" in o and "componentDefinition" in o:
                out.append(o)
                return
            for v in o.values():
                walk(v)
        elif isinstance(o, list):
            for v in o:
                walk(v)
    walk(tui)
    return out


def resolve(h, remap):
    if not isinstance(h, str):
        return h
    if h in remap:
        return remap[h]
    for k, v in remap.items():
        if h.endswith("/" + k):
            return h[: -len(k)] + v
    return h


def parts(tab, defs):
    """Every primitive part of a page: (name, type, data, visibility handles), handles resolved through the entries'
    handle remapping (custom components nest)."""
    out = []

    def walk(entries, remap, vis, depth):
        for e in entries:
            m = {x["key"]: resolve(x["value"], remap) for x in e.get("handle remapping", {}).get("map", [])}
            r = dict(remap)
            r.update(m)
            v = vis + [resolve(h, r) for h in e.get("bounds", {}).get("additionalInvalidatingHandles", []) or []]
            cd = e["componentData"]
            if cd["type"] in defs and depth < 8:
                walk(defs[cd["type"]]["componentsData"], r, v, depth + 1)
            else:
                data = {k: resolve(x, r) if k == "handleName" or k.endswith("Handle") else x for k, x in cd.get("data", {}).items()}
                out.append((cd["name"], cd["type"], data, v))
    walk(tab["componentDefinition"]["componentsData"], {}, [], 0)
    return out


def main():
    ap = argparse.ArgumentParser(description="Check a plugin's built skin against the plugin.")
    ap.add_argument("plugin", help="the plugin folder (sdk/plugins/<Name>)")
    ap.add_argument("--opens", action="append", default=[], help='"Button Param:Panel Param" (check c)')
    a = ap.parse_args()
    root = os.path.abspath(a.plugin)
    try:
        params = json.load(open(os.path.join(root, "build", "params.json")))["params"]
        tui_path = glob.glob(os.path.join(root, "build", "*", "Plugin Skins", "TUI.json"))[0]
        tui = json.load(open(tui_path))
        ql_path = os.path.join(os.path.dirname(tui_path), "Q-Links.json")
        qlinks = json.load(open(ql_path)) if os.path.exists(ql_path) else {}
        lib = (glob.glob(os.path.join(root, "build", "native", "*.dylib")) + glob.glob(os.path.join(root, "build", "native", "*.so")))[0]
        ranges, nparams, _keep = int_ranges(lib)
    except Exception as ex:   # noqa: BLE001
        print(f"skin_check: cannot read {root}: {ex}")
        return 2
    index = {p["name"]: p["index"] for p in params}
    name = {p["index"]: p["name"] for p in params}
    fails, warns = [], []
    defs = definitions(tui)
    pages = [(t["tabName"], parts(t, defs)) for t in tabs(tui)]

    # (a) frames
    checked = 0
    for tab, ps in pages:
        for nm, ty, data, _ in ps:
            # Image film strips show one frame per value; Knob film strips (the UI kit's 127 frames) show a position, so
            # they are not checked here (review C-1)
            if ty != "Image" or data.get("imageType") != "FilmStrip":
                continue
            found = [int(x) for x in PARAM.findall(str(data.get("handleName", "")))]
            if len(found) != 1 or found[0] not in ranges:
                continue
            lo, hi = ranges[found[0]]
            checked += 1
            if hi - lo + 1 != data["numFrames"]:
                fails.append(f"(a) {tab}: {nm} shows '{name.get(found[0], found[0])}' (#{found[0]}, {lo}..{hi} = "
                             f"{hi - lo + 1} values) with {data['numFrames']} frames ({data.get('image')})")

    # (b) parameter limit
    used = set()
    for _, ps in pages:
        for _, _, data, vis in ps:
            # review C-1: every handle (handleName and the keys that end in Handle, as an XYPad's x/yPositionHandle)
            hs = [x for k, x in data.items() if k == "handleName" or k.endswith("Handle")]
            for x in hs + vis:
                used.update(int(n) for n in PARAM.findall(str(x)))
    text = json.dumps(qlinks)
    used.update(int(n) for n in PARAM.findall(text))
    for m in re.finditer(r'"Q-Link \d+": (-?\d+)', text):
        if int(m.group(1)) >= 0:
            used.add(int(m.group(1)))
    for n in sorted(used):
        if n >= nparams:
            fails.append(f"(b) the skin uses #{n}, the plugin has {nparams} parameters")
        elif n >= LIMIT_DEAD:
            fails.append(f"(b) the skin uses '{name.get(n, n)}' #{n}: the MPC ignored #{LIMIT_DEAD} and higher")
        elif n > LIMIT_OK:
            warns.append(f"(b) the skin uses '{name.get(n, n)}' #{n}: not measured on the MPC (worked up to #{LIMIT_OK})")

    # (c) panels
    for rule in a.opens:
        try:
            bn, pn = (s.strip() for s in rule.split(":"))
            b, p = index[bn], index[pn]
        except (ValueError, KeyError):
            print(f"skin_check: bad --opens rule '{rule}' (parameter names as in params.json)")
            return 2
        shown = re.compile(rf"IndexedEnabling/([1-9]\d*)/\d+/Parameter {p}$")
        for tab, ps in pages:
            has_button = any(ty == "Button" and f"Parameter {b}" == str(data.get("handleName", "")).split("/")[-1]
                             for _, ty, data, _ in ps)
            has_panel = any(any(shown.search(str(h)) for h in vis) for _, _, _, vis in ps)
            if has_button and not has_panel:
                fails.append(f"(c) {tab}: a button sets '{bn}', but no part is shown by '{pn}' (its panel is missing)")

    # (d) redraw cost of changing XYPads over visible film strips (top-level entries of each tab)
    def rect(e):
        try:
            x, y, w, h = (int(float(v)) for v in e["bounds"]["bounds"].split())
            return x, y, w, h
        except (KeyError, ValueError):
            return None

    def overlap(r1, r2):
        w = min(r1[0] + r1[2], r2[0] + r2[2]) - max(r1[0], r2[0])
        h = min(r1[1] + r1[3], r2[1] + r2[3]) - max(r1[1], r2[1])
        return max(0, w) * max(0, h)

    redraw = 0
    for t in tabs(tui):
        es = t["componentDefinition"].get("componentsData", [])
        strips = [(rect(e), set(e["bounds"].get("additionalInvalidatingHandles") or [])) for e in es
                  if e["componentData"]["type"] == "Image" and e["componentData"].get("data", {}).get("imageType") == "FilmStrip"]
        seen = {}
        for e in es:
            cd = e["componentData"]
            if cd["type"] != "XYPad":
                continue
            d = cd.get("data", {})
            if str(d.get("xPositionHandle", "")).startswith("Fixed/") and str(d.get("yPositionHandle", "")).startswith("Fixed/"):
                continue
            r = rect(e)
            if not r:
                continue
            vis = set(e["bounds"].get("additionalInvalidatingHandles") or [])
            area = sum(overlap(r, sr) for sr, sv in strips if sr and sv <= vis)
            ms = US_PER_PX2 * area / 1000.0
            if ms > REDRAW_MS:
                key = re.sub(r"\d+", "#", cd["name"])
                if key not in seen:
                    seen[key] = 0
                    warns.append(f"(d) {t['tabName']}: '{cd['name']}' ({'touch pad' if 'ResetOnGestureEnd' in str(d) else 'moving marker'}) "
                                 f"redraws about {ms:.0f} ms of film strips per change")
                seen[key] += 1
                redraw += 1

    # (e) touch layers: every touch area right after its button (any list in the skin)
    touch = 0
    def walk_lists(o):
        nonlocal touch
        if isinstance(o, list):
            names = [x.get("componentData", {}).get("name") if isinstance(x, dict) else None for x in o]
            for i, x in enumerate(o):
                if not isinstance(x, dict):
                    continue
                cd = x.get("componentData", {})
                if cd.get("type") == "Button" and cd.get("data", {}).get("onImage") == "touch_none.png" and str(cd.get("name", "")).endswith("_t"):
                    touch += 1
                    if i == 0 or names[i - 1] != cd["name"][:-2]:
                        fails.append(f"(e) touch area '{cd['name']}' is not right after its button '{cd['name'][:-2]}' (it may take touches "
                                     f"meant for what is drawn over that button)")
            for x in o:
                walk_lists(x)
        elif isinstance(o, dict):
            for v in o.values():
                walk_lists(v)
    walk_lists(tui)

    for w in warns:
        print(f"WARN  {w}")
    for f in fails:
        print(f"FAIL  {f}")
    print(f"skin_check {os.path.basename(root)}: (a) {checked} film strips, (b) {len(used)} parameters, "
          f"(c) {len(a.opens)} rules, (d) {redraw} redraw warnings, (e) {touch} touch areas: {'FAIL' if fails else 'PASS'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
