# gestureTwister

gestureTwister is an instrument plugin for Akai MPC standalone hardware (MPC OS 3.11.0.12). It is a gesture looper for the DJ TechTools Midi Fighter Twister. Hold a Twister knob to record its turns. Release it, and the recorded gesture plays as a loop. Each knob moves one MPC parameter: a parameter of a plugin, an insert effect, a drum pad, a drum program, a keygroup or a CV output.

gestureTwister needs paramBridge. It sets the target parameters through paramBridge. paramBridge 0.8.0 and 0.9.0 work only on MPC OS 3.11.0.12 (see the known issues of paramBridge).

See the [changelog](CHANGELOG.md) and the [known issues](knownIssues.md).

## Before you start

- Connect the Twister to the USB host port of the MPC. gestureTwister finds it by its name "Midi Fighter Twister".
- On the MPC: Preferences → Enhancements (Beta) → turn on Enable Enhancements and External Plugin Support.
- Put gestureTwister on a track of its own. The plugin makes no sound.
- gestureTwister reads the Twister directly. The track does not need a MIDI input.
- Only one gestureTwister works at a time. The first instance connects to the Twister. Other instances show "in use by another instance" and do nothing: they play no loops, do no LEARN and no POPULATE, and send nothing to the Twister. When the first instance is removed, the next one takes over and sends all rings and colours again.

## The Twister settings that gestureTwister expects

gestureTwister does not change the settings of the Twister. It expects this mapping, on MIDI channel 1:

| Bank | Knob turn | Knob press |
|---|---|---|
| 1 | CC 1-16 | CC 17-32 |
| 2 | CC 33-48 | CC 49-64 |
| 3 | CC 65-80 | CC 81-96 |
| 4 | CC 97-112 | CC 113-127 (knob 16: none) |

- The knob turns send absolute values 0-127. The Twister's own speed and acceleration settings apply.
- A bank change sends CC 0-3 = 127 on channel 16 (bank 1-4).
- Bank 4 knob 16 has no looper: its press sends the same CC as its turn (CC 112).
- The colours use the Twister's colour values (Classic colour map).

## How a knob works

- **Turn**: the knob moves its target at once.
- **Hold and turn**: recording starts when you press the knob. The first value of the loop is the value at the press. While you hold the knob, your turns move the target and are recorded. The knob is red.
- **Release**: the loop plays and moves the target. The ring follows the loop. The knob is green. Turns do nothing while the loop plays.
- **Tap** (shorter than 0.2 s): erases the loop. The target keeps its last value. The knob shows its bank colour again.
- A recording stops after 60 s. The loop then plays as if you released the knob.
- Between two recorded values, the loop moves in a straight line. After the last recorded value, the loop holds that value until it starts again.
- A knob without a target records and loops too. It moves nothing until you give it a target.
- Two knobs on the same target: the last value written wins.

## FREE and QUANT

Each knob has a MODE (in the knob panel).

- **FREE** (default): the loop is as long as you held the knob. It starts at the release. It runs also when the MPC is stopped.
- **QUANT**: the loop length is the hold time, rounded to the nearest whole number of DIVISIONs (at least one), at the tempo at the release. The gesture is stretched to fit. The loop follows the song position of the MPC. Its start is on the grid point nearest to the press.
  - DIVISION: 1/64 to 2/1, with triplets (T) and dotted (D). Default 1/4.
  - When the MPC stops, the loop holds its value. When the MPC plays again, the loop continues at the song position.
  - A loop that you record while the MPC is stopped holds its first value until the MPC plays.
- When you change MODE or DIVISION of a knob that has a loop, the loop is fitted again from its hold time. It continues to play.

## Rates

- A loop writes its target at most 100 times per second, and only when the value changes. CV Out targets are faster: after every audio block.
- A loop sends its ring position to the Twister at most 50 times per second, and only when the value changes.
- The colours change only when the state of a knob changes.

## KNOBS page

- The page shows the 16 knobs of one bank, as on the Twister. The header shows the bank.
- The page follows the Twister: a bank change, or a turn or press of any knob, shows the bank of that knob. The buttons 1-4 show another bank.
- Each cell shows:
  - the knob number (top left);
  - the mode and the loop length (top right): "Q 1/8" for QUANT, "4 x 1/8" for a QUANT loop, "3.2 s" for a FREE loop;
  - the target: the track (amber) and the parameter (white), or "no target". When the target's track is gone, the track line shows "? <track name>";
  - the colour of the knob: red while it records, green while it loops, the bank colour when it is idle.
- Touch a cell to open the knob panel.
- The Q-Links do nothing on this page.

## Knob panel

The panel opens when you touch a cell. X closes it.

- MODE: FREE or QUANT.
- DIVISION (only in QUANT): touch the field to open the list.
- CLEAR LOOP: erases the loop of this knob.
- TARGET: the target of this knob.
- LEARN: touch it, then move a parameter on the MPC. The parameter becomes the target of this knob.
- POPULATE: reads the track list and the names of the plugin parameters. Touch it once after you load a project. After that, gestureTwister reads them again by itself when the track list changes. The loops continue to play while POPULATE works.
- TRACK: touch a track to show its parameters in PARAM. The list shows 4 rows.
- PAD / KG (drum and keygroup tracks, and tracks with insert effects): Prog (the program, the default), a pad A01-H16, or a keygroup KG 1-128.
  - For an insert effect, turn PAD / KG past Prog: Insert 1 to Insert 4 with the name of the effect. Empty inserts are skipped. The PARAM list then shows the parameters of the effect that can be automated. Returns, submixes and outputs are in the TRACK list, after the tracks, if they have an insert effect. If a different effect is in the insert, the target shows "? " and the name (for example "? vastFX") and gestureTwister sends nothing to it. The target works again when the effect is back in that insert. Insert effects need paramBridge 0.9.0 or later.
- LAYER (when PAD / KG is a pad or a keygroup): Pad or Keygroup (the parameters of the pad or keygroup itself), Layer 1-8, or All Layers. An All Layers target writes the parameter on all 8 layers. The target name shows the layer, for example "L2 Level" or "All Layers Level". LAYER needs paramBridge 0.7.0 or later.
- SEARCH: touch the field over the PARAM list to open a keyboard (letters, 123 for digits, SPACE, DEL, CLEAR). DONE closes it. PARAM then shows only the parameters whose name contains the text (any letter case), or "no match". The search is cleared when the panel opens or closes.
- PARAM: touch a parameter to make it the target. [none] removes the target. On a plugin track, the PARAM list shows only the parameters that the plugin reports as automatable. "no targets": the plugin has none.
  - Plugin tracks: the names of the plugin's parameters.
  - Drum and keygroup tracks: with PAD / KG on Prog, the parameters of the program. With a pad or a keygroup, its parameters or the parameters of the LAYER. With paramBridge 0.8.0, these lists show only the parameters that paramBridge allows for the track type.
  - CV tracks: CV Out 1 to CV Out 8. The two outputs of a socket are together: 1 and 5, 2 and 6, 3 and 7, 4 and 8. LEARN also works.
  - MIDI and audio tracks: use LEARN.
- The Q-Links work only while the panel is open. Q-Links 13-16: MODE, DIVISION, PARAM PAGE (moves the PARAM list by 9 rows per step), PARAM (1 row per step). Q-Links 9 and 10: PAD / KG and LAYER.
- When a knob gets a target, the ring shows the target's value. Your next turn continues from there.

## SETUP page

- LEARN: assigns targets to many knobs.
  1. Touch LEARN.
  2. Turn a Twister knob. The knob blinks amber.
  3. Move a parameter on the MPC. The parameter becomes the target of that knob.
  4. Turn the next Twister knob, and so on. Touch LEARN again to stop.
  - While LEARN is on, the Twister knobs only select knobs. They move no targets and record nothing. The loops continue to play.
  - LEARN ignores the parameters that the plugin's own playing loops move.
- CLEAR ALL LOOPS: hold it for 1 s to erase all loops of all banks. It is amber while you hold it.
- RESYNC RINGS: reads all targets, and sends the rings and the colours to the Twister again.
- Status:
  - Twister: connected, not found, or in use by another instance.
  - paramBridge: loaded or not loaded.
  - LEARN: off, turn a Twister knob, or move an MPC parameter.

## Saved in the project

- The targets, MODE and DIVISION of all 64 knobs, and the loops. A QUANT loop keeps its length in beats.
- The names of the target tracks. A target follows its track by name: when you delete or move a track, the target keeps its track. When the track is gone, the knob writes nothing. The target works again when a track with that name comes back. This needs paramBridge 0.8.0 or later.
- LEARN, the panel and the lists start off after a project load.
- After a project load, the loops play again. FREE loops start from their beginning. QUANT loops follow the song position.
- After a project load, the rings show the values of the targets.

## Twister connection

- gestureTwister looks for the Twister every 2 s. When the Twister comes back (for example after you connect it again), gestureTwister sends all rings and colours again. A ring or colour message that fails is sent again.
- When you remove gestureTwister or close the project, all knobs get colour value 0 (the "off" colour of the Twister's knob settings).

## Build and test

From the SDK root:

```
python3 tools/build.py plugins/gestureTwister
python3 plugins/gestureTwister/skin/make_skin.py
python3 tools/build.py plugins/gestureTwister
sh plugins/gestureTwister/tests/run.sh
.sdk-tools/host_sim plugins/gestureTwister/build/native/gesturetwister.dylib test
```

- `skin/make_skin.py` writes the skin in `skins/`. Run it after a change of the parameters or of the layout.

## CPU

- The audio thread only reads the transport.
- The control thread works every 10 ms, and at once when a Twister message comes. While a loop plays on a CV Out target, it also works after every audio block.
- Not measured on the MPC yet.

## Licence

MIT. See [LICENSE](../LICENSE).
