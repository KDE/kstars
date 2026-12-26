# Observatory Tests

Tests of `kstars/ekos/observatory/`.

`Ekos::Observatory` (`observatory.cpp`) is the panel. The module's logic is in `Ekos::ObservatoryProcess`
(`observatoryprocess.cpp`), which holds no widgets: the weather sources and status, the warning and alert actions with
their countdowns, the dome with its commands, the sensor readings, the log, the settings of the observatory status, and
the module's D-Bus interface. The panel shows the process's state and passes what is done in it on to the process.

The thresholds for warnings and alerts belong to the INDI weather drivers. KStars only sees the resulting status.

## Test inventory

| Test | File | What it covers |
|---|---|---|
| `TestObservatory` | `test_observatory.cpp` | Actions on a warning or an alert, their delay and its cancellation, a delay or actions changed during a countdown, the last second of a countdown, several weather sources, an unknown weather source name, a reconnected weather source, connection order of dome and weather, removed weather sources, a removed source staying the saved default, park, shutter and slaving controls, what a dome shows as soon as it is set, a dome that disconnects and connects again, a dome that cannot park, a dome replaced by another, setting no dome, one command per click after reconnections, what the panel shows while a roll-off roof opens and closes, a dome turns and parks, the motion back after a turn, a failed park or unpark, and a dome's shutter opens and closes, the icon and log entry of each weather status, the saved weather settings shown and the chosen weather source saved, the settings of the observatory status, the warning actions and the graph scaling, clearing the log, the hidden "Stop Scheduler" boxes, the sensor readings and their graph: the first point drawn as a dot, selection, scaling (also of a sensor that crossed 0 while not shown), clearing and a change of weather source |
| `TestObservatoryProcess` | `test_observatoryprocess.cpp` | `ObservatoryProcess` on its own, under a `QGuiApplication` in which no widget can be created: the weather status and its log, the warning and alert actions read from the saved settings, their countdowns, their length and their cancellation by better weather, actions changed or switched with and without a weather source and during a countdown, which goes on from where it was, the weather sources, the saved default, which source takes over after a removal, a source that reconnects, each dome command and the commands a dome cannot do, the log of each dome and shutter status, the dome state logged when it is set, what the dome reports passed on, a dome that reconnects and logs its state again, a dome removed or replaced by none, another device removed, the sensor history with the time of each reading, the ranges, clearing it, a new source's readings and ranges, the log, the settings of the observatory status |
| `TestObservatoryLogicNoWidgets` | `check_no_widgets.cmake` | The process files include no QtWidgets or KWidgetsAddons header, QCustomPlot, generated UI class, KStars main window, sky map or Ekos manager, and use none of them. It reads only those files: the KStars headers they need still bring in widget headers themselves. |

The tests create the module without the KStars main window and give it fake INDI devices (`observatory_fakes.h`), which are not connected to a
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
