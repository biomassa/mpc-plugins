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
            for x in [data.get("handleName", "")] + vis:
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

    for w in warns:
        print(f"WARN  {w}")
    for f in fails:
        print(f"FAIL  {f}")
    print(f"skin_check {os.path.basename(root)}: (a) {checked} film strips, (b) {len(used)} parameters, "
          f"(c) {len(a.opens)} rules: {'FAIL' if fails else 'PASS'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
