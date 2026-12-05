# Known issues

- TOUCH page: the headings (Text labels) do not draw on the MPC One G2. The values draw.
- MULTI page: the large touch area under the tiles got no touches in the test on the MPC One G2. The tiles cover it completely, so the test does not show whether it works at all.
- MULTI page: with two fingers in one tile, the values of the two fingers come mixed in the same x and y. When one of the two fingers lifts, the log shows a release and a new press. The dot jumps between the two fingers.
- The log is in RAM (`/tmp` is tmpfs on the MPC One G2). It is lost when the MPC switches off. Each new touchProbe instance deletes the log and starts a new one. Copy it first.
- The log has no size limit.
