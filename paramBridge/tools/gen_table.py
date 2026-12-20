#!/usr/bin/env python3
"""Turns the MPC's automation parameter registry into src/param_table.h for param_bridge.c.
MIT licence, see LICENSE in the repository root.

The source is data/registry_runtime_3.10.1.12.tsv (1164 parameters, read from the running app with
test/regdump.c). Two flags per parameter:
  PB_F_LISTED: in the old table (data/listed_ids_*.txt, the 260 ids of data/param_ids_*.tsv); only these are shown by
               param_table_count/param_table_entry (the TRACK / PARAM lists of the seqs stay as they were).
  PB_F_KG:     part of a keygroup (data/kg_ids_*.txt: the user guide's keygroup list (page 309) plus every "Layer ",
               "Keygroup " and "KG " parameter): WATCH reads these per keygroup on keygroup tracks.
Review PB-15 / crash 2026-12-20 (one READ of a drum pad's "DrumFX 9", id 1008, crashed the MPC app): the ids that may be
read or written per target kind, by name (data/safe_*.txt: what the MPC's own Q-Link "+" menus offer, read on screen
2026-12-20, plus ids that a write test showed safe):
  PB_F_PAD_OK  4   a drum pad (inst 0..127 on a drum track)      data/safe_pad.txt
  PB_F_KGI_OK  8   a keygroup (inst 0..127 on a keygroup track)  data/safe_keygroup.txt
  PB_F_PD_OK  16   the program of a drum track (inst 257)        data/safe_prog_drum.txt
  PB_F_PK_OK  32   the program of a keygroup track (inst 257)    data/safe_prog_keygroup.txt
  PB_F_KG_FAN 64   keygroup track, program target: use the hidden id           data/kg_hidden.txt"""
import os
here = os.path.dirname(os.path.abspath(__file__))
d = os.path.join(here, "..", "data")
src = os.path.join(d, "registry_runtime_3.10.1.12.tsv")
listed = {int(x) for x in open(os.path.join(d, "listed_ids_3.10.1.12.txt")).read().split()}
kg = {int(x) for x in open(os.path.join(d, "kg_ids_3.10.1.12.txt")).read().split()}
dst = os.path.join(here, "..", "src", "param_table.h")
def names(fn):   # one name per line ("Layer n X" = Layer 1..8 X), or "id:N" for one id (names shared by two ids); "#" comments
    out, ids = set(), set()
    for l in open(os.path.join(d, fn), encoding="utf-8"):
        l = l.split("#", 1)[0].strip()
        if not l:
            continue
        if l.startswith("ids:"):   # ids:A-B, a range of ids
            a, b = l[4:].split("-")
            ids |= set(range(int(a), int(b) + 1))
        elif l.startswith("id:"):
            ids.add(int(l[3:]))
        else:
            out |= {l.replace("Layer n ", f"Layer {k} ") for k in range(1, 9)} if l.startswith("Layer n ") else {l}
    regnames = {ln.split("\t")[1] for ln in open(src, encoding="utf-8") if ln[:1].isdigit()}
    regnames |= {f"DrumFX {n}" for n in range(2, 9)} | {f"DrumFX Type{n}" for n in range(2, 9)}   # range interiors (gaps below)
    unknown = sorted(out - regnames)
    if unknown:
        raise SystemExit(f"{fn}: names not in the registry: {unknown}")
    return out, ids
# data/kg_hidden.txt: "<registry id> <hidden id>" pairs (keygroup program: the hidden id is the one that works)
kg_hidden = [tuple(int(x) for x in l.split("#")[0].split()) for l in open(os.path.join(here, "..", "data", "kg_hidden.txt"), encoding="utf-8")
             if l.split("#")[0].strip()]
safe = [(64, (set(), {v for v, _ in kg_hidden})), (4, names("safe_pad.txt")), (8, names("safe_keygroup.txt")), (16, names("safe_prog_drum.txt")), (32, names("safe_prog_keygroup.txt"))]
rows, seen = [], set()
for line in open(src, encoding="utf-8"):
    f = line.rstrip("\n").split("\t")
    if len(f) < 5 or not f[0].lstrip("-").isdigit():
        continue
    pid = int(f[0])
    if not (0 <= pid <= 0x7fff) or pid in seen or not f[1]:
        continue
    seen.add(pid)
    lo, hi = int(f[3]), int(f[4])
    name = f[1].replace("\\", "\\\\").replace('"', '\\"')
    flags = (1 if pid in listed else 0) | (2 if pid in kg else 0)
    for bit, (s, ids) in safe:
        if f[1] in s or pid in ids: flags |= bit
    rows.append((pid, name, lo, hi, flags))
# The registry gives only the first and last id of three ranges (measured 2026-12-20; the MPC's own Q-Link menus offer the
# ids between): DrumFX 1..9 (1000..1008), DrumFX Type1..9 (1009..1017), the layers' Osc Params 1..7 (3224..3279, parameter
# by parameter: id = 3224 + (param - 1) * 8 + (layer - 1); measured on the screen: 3232 = Layer 1 Start Phase (param 2),
# 3240 = Layer 1 Precision (param 3)).
gaps = [(n, f"DrumFX {n - 999}") for n in range(1001, 1008)] + [(n, f"DrumFX Type{n - 1008}") for n in range(1010, 1017)] + \
       [(n, f"Layer {(n - 3224) % 8 + 1} Osc Param {(n - 3224) // 8 + 1}") for n in range(3225, 3279)]
for pid, gname in gaps:
    if pid in seen:
        continue
    first = 1000 if pid < 1009 else 1009 if pid < 1018 else 3224
    lo, hi = next((r[2], r[3]) for r in rows if r[0] == first)
    flags = 2 if first in kg else 0   # per pad / keygroup like the range's first id
    for bit, (s, ids) in safe:
        if gname in s or pid in ids: flags |= bit
    rows.append((pid, gname, lo, hi, flags))
    seen.add(pid)
rows.sort(key=lambda r: r[0])
missing = listed - seen
with open(dst, "w", encoding="utf-8") as o:
    o.write("// Generated by tools/gen_table.py from data/registry_runtime_3.10.1.12.tsv. Do not edit.\n")
    o.write("// MPC OS 3.10.1.12 Gen 2 automation parameters: id, name, display min, display max, flags.\n")
    o.write("#define PB_F_LISTED 1   // shown by param_table_count / param_table_entry (the old 260-id table)\n")
    o.write("#define PB_F_KG     2   // per keygroup: WATCH reads it for keygroups 1-16 of keygroup tracks\n")
    o.write("#define PB_F_PAD_OK 4   // may be read / written on a drum pad (review 2026-12-20)\n")
    o.write("#define PB_F_KGI_OK 8   // ... on a keygroup\n")
    o.write("#define PB_F_PD_OK  16  // ... on a drum track's program\n")
    o.write("#define PB_F_PK_OK  32  // ... on a keygroup track's program\n")
    o.write("#define PB_F_KG_FAN 64  // keygroup track, program target: use the hidden id (pb_kg_hidden) at target 258\n")
    o.write("typedef struct { int id; const char* name; int lo, hi, flags; } PbParam;\n")
    o.write("static const PbParam pb_params[] = {\n")
    for pid, name, lo, hi, fl in rows:
        o.write(f'    {{ {pid}, "{name}", {lo}, {hi}, {fl} }},\n')
    o.write("};\n#define PB_NPARAMS ((int)(sizeof pb_params / sizeof pb_params[0]))\n")
    o.write("// Keygroup program: registry id -> hidden id (data/kg_hidden.txt, measured on the MPC 2026-12-20).\n")
    o.write("static const short pb_kg_hidden[][2] = {\n")
    for v, h in kg_hidden:
        o.write(f"    {{ {v}, {h} }},\n")
    o.write("};\n#define PB_NKG_HIDDEN ((int)(sizeof pb_kg_hidden / sizeof pb_kg_hidden[0]))\n")
print(f"{len(rows)} parameters -> {dst}; listed {sum(1 for r in rows if r[4] & 1)} (missing from registry: {sorted(missing)}); kg {sum(1 for r in rows if r[4] & 2)}")
