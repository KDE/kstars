# Mount Unit Tests

These tests cover the Ekos mount module (`kstars/ekos/mount/`): what stops the mount at its limits, and parking.
They need no INDI server, no display and no KStars main window. A fake INDI mount reports positions and park states,
and the tests read back the commands that KStars sends to it.

Tests of the meridian flip and of the mount control panel run the whole of KStars and live in
[`Tests/kstars_ui/`](../../kstars_ui/README.md): see `test_ekos_meridianflip.cpp`,
`test_ekos_meridianflip_specials.cpp`, `test_ekos_meridianflipstate.cpp` and `test_ekos_mount.cpp`.

## Running the tests

```bash
cd build-testing/Tests/ekos/mount && QT_QPA_PLATFORM=offscreen ./test_mount
```

They need INDI at build time, and carry the CTest label `stable`.

## `test_mount.cpp`

| Area | What is tested |
|---|---|
| Altitude limits | Stop tracking and slews that leave the limits, but not motion back into them; "Tracking only"; the limits work again after a stop; suspended during a meridian flip; slews to targets outside the limits are refused |
| Hour angle limit | Both pier sides, and an unknown pier side; the limit works again after a stop, and after the mount stood still past it; suspending and resuming it, which nothing in KStars does yet, so the limit stays active during a meridian flip |
| Connection | A mount that is ready, or ready later, gets the limits and its status is sent; a disconnected or removed mount; commands without a mount |
| Movement | Slew, sync, targets by name, abort, arrow buttons, slew rate, guide pulses, reversed axes |
| Tracking | Commands and status; the question before tracking is turned off |
| Parking | Buttons and status, commands, mounts that cannot park, a mount that is removed |
| Auto park | Countdown, stopping it, a mount that is parked or already parking, "Every day", warnings |
| Meridian flip | Countdown, start and log; waits for the Capture module; off during a polar alignment |
| Mount data | Clearing the alignment model; the warning before the configuration is purged |
| Time and location | The list of sources; the chosen device is asked for new values |
| Settings and display | Settings from outside, by the user, and saved ones; position, pier side and target in the module and the control window; log |
