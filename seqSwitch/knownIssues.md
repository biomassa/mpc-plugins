# Known issues

## Not tested on the MPC

- **Status (0.1.0):** tested in the unit tests and the host simulator only.
- Not measured: the order in which the MPC processes the plugins in one audio block. With AT ONCE, a seq that the MPC processes before seqSwitch can switch one audio block later than the others (about 2.9 ms at 128 frames).
- Not measured: the switch timing of the seqs at the bar line on the MPC.
- CPU on the MPC is not measured.
- Not known: what the MPC does with automation recorded before 0.2.0 on a parameter that can no longer be
  automated. Not tested on the MPC.

## Bar line

- seqSwitch takes the bar length from the time signature of the MPC at the moment of the touch. A time signature change while a switch waits does not move the bar line of the waiting switch.
- The bar line comes from the beats that seqSwitch and the seqs count themselves. The step timing of the seqs still follows the song position of the MPC, which changes when the tempo changes.
- A seq of an earlier release uses the song position of the MPC for the bar line. With tempo changes, it can switch at a different time than the seqs of this release.

## Shared memory

- The shared memory area stays in `/dev/shm` until the MPC restarts. It is small: 808 bytes (one memory page).
- Up to 64 seqs can follow. A seq that was not active for 5 s gives its place to a new seq.
