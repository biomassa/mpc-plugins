# Known issues

## paramBridge

1. **Thread safety is not proven.** paramBridge calls the MPC's setter and getter from its own thread, not from the MPC's UI thread. All tests worked, but a parameter that the MPC sets at once (not through its queue) could clash with the screen. If you see a crash or a glitch, tell us. A later version can move the calls to the UI thread. To find automatable parameters, paramBridge asks the VST plugin from paramBridge's thread, not from the MPC's UI thread. Plugins made with the MPC Plugin SDK answer from a value that does not change after the plugin loads. For other plugins, this is not known.
2. **One MPC build only.** The offsets are for MPC OS 3.10.1.12 (Gen 2). After an MPC OS update, paramBridge does not start until the offsets are found again.
3. **The track numbers are not proven for a reordered project.** The tests used projects in which the track order is the load order.
4. **Finding the track list takes about 1 second.** This happens at the first command and after each project change. During this time paramBridge does not answer. While the MPC app starts, there is no track list yet: paramBridge searches again every 5 s, so the tracks can show up to about 6 s after the start.
5. **A freed track list is found by a check, not by a signal.** paramBridge checks that each slot still points to a track. In rare cases a freed list could still look valid for a moment. The rules that find the list (one memory block, each track once, the master output track) rest on measurements of one MPC build (3.10.1.12).
6. **Some parameters are not in the table.** The table has 1164 ids, read from the running MPC app. Mixer and track ids (for example the track volume) are not in it. You can still use an id number if you know it.
7. **Level shows dB on the screen.** The table range for Level is 0 to 100, not dB. `d` values use the table range.
8. **`d` does not work for plugin parameters.** Plugins do not tell the range of a parameter. Use 0 to 1.
9. **Built-in MPC plugins have no parameter names.** For the MPC's own plugins (for example OPx-4, Solina), `PARAMS <track> plug` gives no names: use the parameter index. In percSeq and scalaSeq, use LEARN. The names are not in JUCE's parameter list of these plugins.
10. **Not tested with a reboot.** A plugin loads paramBridge from `/data`, which a reboot does not remove (not tested with a reboot). The loader setting for `pbctl` without a plugin is in `/run`, so a reboot removes it.
11. **No undo.** A change from paramBridge does not go into the MPC's undo list. This is not verified.
12. **paramBridge's thread takes the priority and the CPU of the thread that loads it.** If a plugin loads paramBridge from an MPC audio thread, paramBridge's thread runs at audio priority on the audio CPU. A track search (up to about 1 s, after a project change) then runs there too. No dropouts were seen.
13. **Tempo with master tempo on is only partly tested.** With `direct` or `tempo_set()`, the sequence tempo changes, but the master tempo plays. `tempo <bpm>` without `direct` with master tempo on is not tested.
14. **Many tempo changes per second are not measured.** The cost on the MPC screen and, without `direct`, the growth of the undo list are not known.
