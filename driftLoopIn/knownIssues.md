# Known issues

- Two instances of driftLoop In write into the same segment (input A). Use one instance.
- Measured on the MPC One G2 (feasibility build): driftLoop reads every frame. The insert gets sound with Monitor In, or when the track is armed; with Monitor Auto and the track not armed it gets silence. The input gain of the MPC acts before the insert. When you remove driftLoop In, driftLoop continues without problems.
