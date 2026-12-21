# Known issues

## Tested

- Tested on the computer: the engine tests (tests/run.sh) and the host simulator.
- paramBridge's tempo path was tested on the MPC (MPC OS 3.10.1.12) with pbctl: the tempo changes, also fractions (100.37), with no undo step, and it is saved with the project.
- A first test on the MPC showed a tempo fight (the tempo changed back and forth many times per second). The cause was measured: the MPC changes the song position that it gives to plugins when the tempo changes. tempoDrift now counts the beats itself. The fix is tested on the computer with a model of the measured MPC behaviour, not yet on the MPC.
- Tested on the MPC One G2 (MPC OS 3.11.0.12, paramBridge 0.8.0): editing in OFF; the SETUP status "paramBridge 0.8.0: ready"; a sequence change while MARKS plays (the left sequence got its BASE back as its stored tempo); a drag on the MARKS timeline (17 % of one core, was 99 %).
- Not proven on the MPC:
  - the skin (the timeline columns, the markers, the touch pads, the wide MACRO fader);
  - the CPU of tempoDrift and the cost of the screen changes;
  - how the MPC plays while the tempo changes often (timing, audio clips that follow the tempo).

## Limits

- tempoDrift sets the tempo of the current sequence. With master tempo on (Global), the MPC plays the master tempo, and the changes of tempoDrift are not heard.
- paramBridge 0.8.0 works only on MPC OS 3.11.0.12 (Gen 2); paramBridge 0.5.0 and older work only on 3.10.1.12. See the known issues of paramBridge.
- tempoDrift does not support the MPC Sample. paramBridge does not run on the MPC Sample, and tempoDrift has no Knob FX mapping.
- A text cannot follow a mark on the screen. The tempo of the selected mark shows at the top right of the timeline.
- Other plugins that follow the MPC song position (for example tempo-synced LFOs) can jump when the tempo changes. This follows from the measurement; it is not measured for each plugin.
- The line is drawn in columns of 5 px, so slopes show small steps.
- When you make the timeline shorter, the marks after its end stay, but they are not played.
