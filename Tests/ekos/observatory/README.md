# Observatory Tests

Tests of `kstars/ekos/observatory/`.

`Ekos::Observatory` (`observatory.cpp`) is the panel. The module's logic (the reaction to the weather, the choice of
the weather source, and the dome and shutter controls) is moving from it into `Ekos::ObservatoryProcess`
(`observatoryprocess.cpp`), which holds no widgets. So far the process holds the log, the weather sources, the
weather status, the warning and alert actions with their countdowns, the settings of the observatory status, the
sensor readings, and the module's D-Bus interface.

The thresholds for warnings and alerts belong to the INDI weather drivers. KStars only sees the resulting status.

## Test inventory

| Test | File | What it covers |
|---|---|---|
| `TestObservatory` | `test_observatory.cpp` | Actions on a warning or an alert, their delay and its cancellation, a delay or actions changed during a countdown, the last second of a countdown, several weather sources, an unknown weather source name, a reconnected weather source, connection order of dome and weather, removed weather sources, a removed source staying the saved default, park, shutter and slaving controls, what a dome shows as soon as it is set, a dome that disconnects and connects again, a dome that cannot park, a dome replaced by another, setting no dome, one command per click after reconnections, what the panel shows while a roll-off roof opens and closes, a dome turns and parks, the motion back after a turn, a failed park or unpark, and a dome's shutter opens and closes, the icon and log entry of each weather status, the saved weather settings shown and the chosen weather source saved, the settings of the observatory status, the warning actions and the graph scaling, clearing the log, the hidden "Stop Scheduler" boxes, the sensor readings and their graph: the first point drawn as a dot, selection, scaling (also of a sensor that crossed 0 while not shown), clearing and a change of weather source |
| `TestObservatoryLogicNoWidgets` | `check_no_widgets.cmake` | The process files include no QtWidgets or KWidgetsAddons header, QCustomPlot, generated UI class, KStars main window, sky map or Ekos manager, and use none of them. It reads only those files: the KStars headers they need still bring in widget headers themselves. |

The tests create the module without the KStars main window and give it fake INDI devices, which are not connected to a
server. A command changes the properties of the fake device, where the test reads it back. To count the commands a
click sends, `testDomeButtonsAfterReconnection` connects a client manager to a local TCP server that records them.

## Not covered

- Really connecting and disconnecting a device: the INDI classes need the KStars main window for that. The tests
  here only send the signals of a weather device or a dome. `TestEkosObservatory` in `Tests/kstars_ui` does it with
  the INDI simulators.
- The tooltip over the sensor graph.
- The weather action boxes: they are enabled only for a dome that is really connected.
- The INDI properties behind a dome's status: the tests send the signals `ISD::Dome` emits for them, in the same
  order. `ISD::Dome` announces a shutter change through `Ekos::Manager`, which needs the KStars main window.
