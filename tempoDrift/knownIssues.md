# Known issues

## Tested

- Tested on the computer: the engine tests (tests/run.sh) and the host simulator.
- paramBridge's tempo path was tested on the MPC (MPC OS 3.10.1.12) with pbctl: the tempo changes, also fractions (100.37), with no undo step, and it is saved with the project.
- A first test on the MPC showed a tempo fight (the tempo changed back and forth many times per second). The cause was measured: the MPC changes the song position that it gives to plugins when the tempo changes. tempoDrift now counts the beats itself. The fix is tested on the computer with a model of the measured MPC behaviour, not yet on the MPC.
- Not proven on the MPC:
  - the skin (the timeline columns, the markers, the touch pads, the wide MACRO fader);
  - the CPU of tempoDrift and the cost of the screen changes;
  - how the MPC plays while the tempo changes often (timing, audio clips that follow the tempo).

## Limits

- tempoDrift sets the tempo of the current sequence. With master tempo on (Global), the MPC plays the master tempo, and the changes of tempoDrift are not heard.
- paramBridge works only on MPC OS 3.10.1.12 (Gen 2). See the known issues of paramBridge.
- A text cannot follow a mark on the screen. The tempo of the selected mark shows at the top right of the timeline.
- Other plugins that follow the MPC song position (for example tempo-synced LFOs) can jump when the tempo changes. This follows from the measurement; it is not measured for each plugin.
- The line is drawn in columns of 5 px, so slopes show small steps.
- When you make the timeline shorter, the marks after its end stay, but they are not played.
