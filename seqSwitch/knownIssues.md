# Known issues

## Not tested on the MPC

- **Status (0.1.0):** tested in the unit tests and the host simulator only.
- scalaSeq, percSeq and gestureSeq do not follow seqSwitch yet. gestureSeq is not released yet. FOLLOWING shows NO SEQS FOLLOWING.
- Not measured: the order in which the MPC processes the plugins in one audio block. With AT ONCE, a seq that the MPC processes before seqSwitch can switch one audio block later than the others (about 2.9 ms at 128 frames).
- Not measured: the switch timing of the seqs at the bar line on the MPC.
- CPU on the MPC is not measured.

## Bar line

- seqSwitch takes the bar length from the time signature of the MPC at the moment of the touch. A time signature change while a switch waits does not move the bar line of the waiting switch.

## Shared memory

- The shared memory area stays in `/dev/shm` until the MPC restarts. It is small: 808 bytes (one memory page).
- Up to 64 seqs can follow. A seq that was not active for 5 s gives its place to a new seq.
