"""Regression check (2026-12-19, measured on the MPC): with the TARGET panel open, the page's buttons under it took
taps (ENV + ADD opened a new row from a CENTRE drag; MODE took a POPULATE tap). The modulator pages' entries must be
hidden while the panel is open (Assign Open = 1)."""
import json, re, sys
s = open(sys.argv[1] if len(sys.argv) > 1 else "skins/TUI.json").read()
pidx = json.load(open("build/params.json"))
names = [p["name"] if isinstance(p, dict) else p for p in (pidx["params"] if isinstance(pidx, dict) and "params" in pidx else pidx)]
closed = f"IndexedEnabling/0/2/Parameter {names.index('Assign Open')}"
bad = []
for nm in ("eadd", "ertouch", "dm_emode", "ladd", "lrtouch", "msadd", "msrtouch"):
    i = s.find(f'"name": "{nm}"')
    if i < 0:
        continue
    j = s.find('"bounds": {', i)
    k = s.find("}", j)
    if closed not in s[j:k]:
        bad.append(nm)
print("panel cover:", "PASS" if not bad else "FAIL " + ", ".join(bad))
sys.exit(1 if bad else 0)
