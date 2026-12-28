# Changelog

This file records all notable changes to gestureTwister.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.4.0] - 2026-12-29

### Added

- CV outputs in the PARAM list: on a CV track, PARAM shows CV Out 1 to CV Out 8. The two outputs of a socket are together:
  1 and 5, 2 and 6, 3 and 7, 4 and 8. LEARN still works. A learned parameter that is not a CV output has its own row
  after the outputs.

### Changed

- A loop on a CV Out target sends a new value after every audio block, not every 10 ms, for changes of 1 mV or more.

## [0.3.0] - 2026-12-26

### Added

- Insert effects can be targets. Pick a track, then turn PAD / KG past Prog: Insert 1 to Insert 4 with the name of the
  effect. Empty inserts are skipped. PARAM shows the parameters that can be automated, also for the MPC's own effects.
- Returns, submixes and outputs are in the TRACK list, after the tracks, if they have an insert effect.
- LEARN also finds a control that you move on an insert effect.
- If a different effect is in the insert, the plugin sends nothing and shows "? <effect>". The target works again when
  the effect is back in that insert.
- This needs paramBridge 0.9.0.

## [0.2.1] - 2026-12-22

### Fixed

- The Q-Links that scroll the PARAM list could move it in the wrong direction when you turned back, and could miss slow
  clicks. Now one click moves one row, and one click of PARAM PAGE moves one page.
- The TRACK list did not scroll past the picked track. Now it stays where you put it. It shows the picked track when the
  panel opens and when you pick another track.

## [0.2.0] - 2026-12-21

### Added

- Knob panel: SEARCH field over the PARAM list. Touch it to open a keyboard (letters, 123 for digits, SPACE, DEL,
  CLEAR) and DONE to close it. The PARAM list then shows only the parameters whose name contains the text (any
  letter case), or "no match". The panel forgets the search when it opens or closes.
- Knob panel: PAD / KG and LAYER, under the TRACK list, while the browsed track is a drum or keygroup track. PAD / KG
  selects Prog (the program, the default), a pad (A01-H16) or a keygroup (KG 1-128). LAYER selects the parameters of
  the pad or keygroup itself (Pad / Keygroup), of Layer 1-8, or of All Layers. An All Layers target writes the
  parameter on all 8 layers. The target names show the layer, for example "L2 Level" or "All Layers Level". LAYER
  needs paramBridge 0.7.0 or later.
- Q-Links 9 and 10 move PAD / KG and LAYER while the knob panel is open.
- Targets follow their track by its name. When you delete or move a track, the targets keep their track. When a
  target's track is gone, the knob writes nothing, and the track line shows "? <track name>" (for example "? Drum
  001"). The target works again when a track with that name comes back. This needs paramBridge 0.8.0 or later.
- After the first POPULATE, gestureTwister reads the track list and the parameter names again by itself when the
  track list changes.

### Changed

- Drum and keygroup tracks: the PARAM list shows the pad, keygroup and layer parameters. Before, pads needed LEARN,
  and keygroup tracks needed LEARN for all targets.
- With paramBridge 0.8.0, the pad, keygroup, layer and program lists show only the parameters that paramBridge
  allows for that track type. Reading some other parameters crashed the MPC app (measured).
- The TRACK list shows 4 rows (was 9).
- Only the first gestureTwister works. Other instances play no loops, do no LEARN and no POPULATE, and send nothing
  to the Twister. When the first instance is removed, the next one takes over, sends all rings and colours again,
  and the "in use by another instance" text goes away.
- POPULATE reads the track list and the names on a separate thread. The loops continue to play while it works.
- SETUP LEARN ignores the targets of the plugin's own playing loops.
- A failed ring or colour message to the Twister is sent again. After a project load, the rings are read again up to
  10 times (1 s apart) when the targets cannot be read yet.
- An erased loop gives back its memory (about 131 kB for each knob).
- Small buttons and the SEARCH field take touches in an area of at least 48 px.
- All text is white (the knob numbers, "no target" and the panel names were grey).
- The text in the pictures uses the font Titillium Web (the font of the MPC labels).

### Removed

- The parameters Track Row 5-9 and Track Sel 5-9 (not used since the TRACK list has 4 rows).

### Fixed

- After a project load, an All Layers target wrote nothing until you opened a pad list.
- A new gestureTwister set PAD / KG to pad A01 at the first control pass. It now starts on Prog.
- A recording that the 60 s limit ended was not saved with the project.
- A QUANT loop could get a different length at a project load (for example 4 beats recorded at 90 BPM came back as
  5 beats). The loop length in beats is now saved.
- LEARN, the knob panel, the lists, POPULATE and CLEAR ALL LOOPS could be saved in their active state. A project
  saved with SETUP LEARN on loaded with all Twister input muted. These states now start off at a project load.
- A value was marked as sent also when paramBridge did not take it.
- The ALSA input of the Twister was tried every 200 ms for ever when it could not open. Now every 2 s.

## [0.1.0] - 2026-12-11

### Added

- First version. gestureTwister is a gesture looper for the Midi Fighter Twister. It makes no sound.
- 64 knob loopers (4 banks of 16; bank 4 knob 16 has no looper). Hold a knob to record its turns, release it to loop them, tap it to erase the loop.
- The knobs move MPC parameters through paramBridge: plugin parameters, drum pad and program parameters, keygroup parameters and CV outputs.
- MODE per knob: FREE (the hold time) or QUANT (the hold time rounded to a DIVISION, locked to the song position).
- The Twister reads and writes: the plugin reads the Twister directly and sends ring positions and colours back.
- Knob panel Q-Links: MODE, DIVISION, PARAM PAGE (9 rows per step) and PARAM (1 row per step).
- KNOBS page (a 4 x 4 grid that follows the Twister's bank), a knob panel (MODE, DIVISION, CLEAR LOOP, TARGET, LEARN, POPULATE, TRACK and PARAM lists) and a SETUP page (LEARN, CLEAR ALL LOOPS, RESYNC RINGS, status).
- The targets, settings and loops are saved in the project.
- The PARAM list shows only the plugin parameters that the plugin reports as automatable ("no targets" if it has none).
