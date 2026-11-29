# SDK patches

The plugins in this repo build with the MPC Plugin SDK (github.com/inmusic-software/mpc-plugin-builder-sdk). driftLoop
needs two local changes to the SDK. This folder keeps them as patch files.

- `build-py-plugin-build-block.patch`: `tools/build.py` reads an optional `build` block in a plugin's
  `plugin.json`: the C++ standard (`cxxStd`), include folders, defines and extra source files (C or C++). The extra
  files are compiled once per target into `build/obj/<target>/` and linked into the plugin.
  `build/obj/<target>/objects.txt` lists the objects of the last build. driftLoop uses it for C++20 and the Bungee
  library.
- `mpc-plugin-format-name.patch`: `framework/mpc_plugin.h` gets a `formatName()` hook, so a parameter name can
  change at run time. driftLoop reports "Pitch" for the Speed knob in STRETCH.

The patches were made against SDK commit a5949cf.

## Apply

From this repo's folder (the SDK clone is two folders up, as in `sdk/plugins`):

```sh
sh tools/sdk-patches/apply.sh
```

Or give the SDK folder: `sh tools/sdk-patches/apply.sh /path/to/sdk`. A patch that is already applied is skipped.
Run the script again after an SDK update.
