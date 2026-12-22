# Observatory Tests

Tests of `kstars/ekos/observatory/`.

`Ekos::Observatory` (`observatory.cpp`) holds all of the module's logic: the reaction to the weather, the choice of
the weather source, and the dome and shutter controls.

The thresholds for warnings and alerts belong to the INDI weather drivers. KStars only sees the resulting status.

## Test inventory

| Test | File | What it covers |
|---|---|---|
| `TestObservatory` | `test_observatory.cpp` | Actions on a warning or an alert, their delay and its cancellation, several weather sources, a reconnected weather source, connection order of dome and weather, removed weather sources, park, shutter and slaving controls, one command per click after reconnections, what the panel shows while a roll-off roof opens and closes, a dome turns and parks, and a dome's shutter opens and closes, the settings of the observatory status, the warning actions and the graph scaling, the sensor readings and their graph: selection, scaling, clearing and a change of weather source |

The tests create the module without the KStars main window and give it fake INDI devices, which are not connected to a
server. A command changes the properties of the fake device, where the test reads it back. To count the commands a
click sends, `testDomeButtonsAfterReconnection` connects a client manager to a local TCP server that records them.

## Not covered

- Really connecting and disconnecting a device: the INDI classes need the KStars main window for that. The tests
  here only send the signals of a weather device or a dome. `TestEkosObservatory` in `Tests/kstars_ui` does it with
  the INDI simulators.
- The tooltip over the sensor graph.
- The INDI properties behind a dome's status: the tests send the signals `ISD::Dome` emits for them, in the same
  order. `ISD::Dome` announces a shutter change through `Ekos::Manager`, which needs the KStars main window.

## Expected failures

Two checks are marked `QEXPECT_FAIL` for bugs that are not fixed yet. When a fix makes one pass, remove its mark.

- `testFirstSensorShown`: no sensor is shown in the graph before one is clicked.
- `testSensorsOfNewSource`: after a change of weather source, the graph keeps the readings of the previous source.
