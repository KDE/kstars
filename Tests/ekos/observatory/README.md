# Observatory Tests

Tests of `kstars/ekos/observatory/`.

`Ekos::Observatory` (`observatory.cpp`) holds all of the module's logic: the reaction to the weather, the choice of
the weather source, and the dome and shutter controls. `ObservatoryModel`, `ObservatoryDomeModel` and
`ObservatoryWeatherModel` are not part of the build, so there is nothing to test in them.

The thresholds for warnings and alerts belong to the INDI weather drivers. KStars only sees the resulting status.

## Test inventory

| Test | File | What it covers |
|---|---|---|
| `TestObservatory` | `test_observatory.cpp` | Actions on a warning or an alert, their delay and its cancellation, several weather sources, connection order of dome and weather, park, shutter and slaving controls |

The tests create the module without the KStars main window and give it fake INDI devices, which are not connected to a
server. A command changes the properties of the fake device, where the test reads it back.

## Not covered

- Connecting and disconnecting a dome or weather device: the INDI classes need the KStars main window for that.
- The sensor values and their graphs.
