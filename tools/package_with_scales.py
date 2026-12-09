#!/usr/bin/env python3
"""Package a blackdingus Scala plugin: the SDK's tools/package.py, then the example scales.

The Scala plugins (Scala Retuner, scalaSeq, driftLoop, scalaMPE, gestureSeq) read their scales from one shared folder on
the MPC, /storage/Scales. This script runs the SDK's package.py (unchanged), then adds the folder "Scales" (the files in
sdk/plugins/common/Scales) to the zip and a SCALES paragraph to its INSTALL.txt.

Run from the SDK root:

    python3 plugins/tools/package_with_scales.py "plugins/Scala Retuner"
"""
import os
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
PLUGINS = os.path.dirname(HERE)
SDK = os.path.dirname(PLUGINS)
SCALES = os.path.join(PLUGINS, "common", "Scales")
sys.path.insert(0, os.path.join(SDK, "tools"))
import package  # noqa: E402  (the SDK's package.py: make_slug, legal_filename)

INSTALL_SCALES = """
SCALES
Copy the folder "Scales" from this zip into the MPC's internal storage, so that the files are in /storage/Scales
(for example over USB in Computer mode). All Scala plugins of blackdingus read their scales from this folder. Files
that are there already need not be copied again.
"""


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    project = os.path.abspath(sys.argv[1])
    subprocess.run([sys.executable, os.path.join(SDK, "tools", "package.py"), project], check=True)
    import json
    manifest = json.load(open(os.path.join(project, "plugin.json")))
    version = str(manifest.get("version", "1.0.0")).strip() or "1.0.0"
    zip_path = os.path.join(project, "dist", "%s-%s-mpc.zip" % (package.make_slug(manifest["name"]),
                                                                 package.legal_filename(version).replace(" ", "-")))
    if not os.path.isfile(zip_path):
        sys.exit("zip not found: " + zip_path)
    # zipfile cannot change an entry: copy every entry, INSTALL.txt with the paragraph, then add Scales/
    tmp = zip_path + ".tmp"
    with zipfile.ZipFile(zip_path) as zin, zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as zout:
        for item in zin.infolist():
            data = zin.read(item.filename)
            if item.filename == "INSTALL.txt":
                data = data.rstrip(b"\n") + b"\n" + INSTALL_SCALES.encode()
            zout.writestr(item, data)
        for n in sorted(os.listdir(SCALES)):
            if n.lower().endswith((".scl", ".kbm")):
                zout.write(os.path.join(SCALES, n), "Scales/" + n)
    os.replace(tmp, zip_path)
    print("added the folder Scales and the SCALES paragraph of INSTALL.txt:", zip_path)


if __name__ == "__main__":
    main()
