# touchProbe

A test plugin for Akai MPC standalone hardware, by blackdingus. It makes no sound. It measures touches on the MPC screen and writes each touch value with a time stamp to a log file. Use it to find how the screen reports taps, drags and two fingers before you design a touch UI.

## Pages

| Page | What it does |
|---|---|
| TOUCH | One large touch area with a dot at the finger and a bar from the press point to the finger. A second small area (AREA 2) tests two fingers. Counters show presses, releases and moves. |
| AIM | Accuracy and tap timing. An amber ring shows a target. Tap the ring 5 times, then double-tap it 2 times. Then the ring moves to the next target. There are 15 targets (5 x 3) in the area of the SEQ grid of percSeq and scalaSeq. The text at the top shows the target and the step, for example "T 1/15  TAP 1/5". At the end it shows DONE. |
| MULTI | Two fingers. The same area is split into 4 tiles (2 x 2). Each tile is its own touch area. A large touch area is under the tiles. A dot shows each finger that a tile tracks. |
| INFO | The Volume knob (parameter 0). touchProbe makes no sound. |

## Measure

1. Install the plugin and add it to a track (External Plugins).
2. AIM: tap each target as accurately as you can. Use your normal fingertip.
3. MULTI: put two fingers on two tiles. Pinch in and out. Drag a finger from one tile into the next tile. Drag a finger out of the area.
4. Copy the log before you add touchProbe to a track again, because each new instance starts a new log. Also copy it before you restart the MPC app or switch the MPC off. The log is `/tmp/touchprobe.log` on the MPC (in RAM). Read it over SSH, for example `ssh root@<MPC IP> cat /tmp/touchprobe.log > touchprobe.log`.

## Log format

Each line starts with a time stamp in ms.

- `<t> <pad> x <value>` and `<t> <pad> y <value>`: a raw touch value (0-1). The pads are `aim`, `big`, `tile0` (top left), `tile1` (top right), `tile2` (bottom left) and `tile3` (bottom right). A release sets x to 0, then y to 0.
- `<t> DOWN <pad> <x> <y>`: a press, in screen pixels (y down). On AIM the line also has the target, the tap kind (single or double), the press number, the distance to the target (dx, dy) and the time since the previous press. On MULTI the line also has the number of pads that have a finger.
- `<t> UP <pad> dur <ms> move <px> end <x> <y>`: a release, with the duration, the largest distance from the press point, and the last position.
- `<t> AIM DONE`: all 15 targets are done.

The TOUCH page writes its own lines in the same file.

## Build

```
python tools/build.py plugins/touchProbe
python tools/package.py plugins/touchProbe
```

## Project layout

- `plugin.json` - manifest (name, manufacturer, uid). The `uid` must match the C++ `uniqueId`.
- `src/TouchProbe.cpp` - the plugin source (parameters, touch state, the log).
- `skin/make_skin.py` - makes the hand-written skin in `skins/`. Run it after a change of the parameters or of `ui.json`.
- `ui.json` - which parameters appear on the MPC screen, in which order.
- `build/` - build output (the deployable `blackdingus - VST - touchProbe` folder lives here).
- `dist/` - zips produced by `package.py`.
