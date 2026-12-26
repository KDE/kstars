/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/observatory/observatoryprocess.h"
#include "kstarsdata.h"
#include "Options.h"
#include "observatory_fakes.h"

#include "../../testhelpers.h"

#include <QGuiApplication>
#include <QSignalSpy>
#include <QTest>

using namespace ObservatoryTest;

Q_DECLARE_METATYPE(Ekos::SensorRange)

/**
 * The observatory's logic without its panel: the weather sources and status, the warning and alert actions, the dome
 * and its commands, the sensor readings, the log and the settings of the observatory status.
 *
 * It runs with a QGuiApplication but no QApplication, under which creating any widget aborts. KStarsData, which the
 * INDI devices and the log need for the clock, needs the QGuiApplication for its star images. TestObservatory checks
 * what the panel shows of the process.
 */
class TestObservatoryProcess : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void init();

        // Weather status and actions
        void testWeatherStatus();
        void testWeatherActions_data();
        void testWeatherActions();
        void testCountdown();
        void testCountdownLength_data();
        void testCountdownLength();
        void testCountdownCancelled_data();
        void testCountdownCancelled();
        void testActionsSwitchedOff();
        void testActionsChangedDuringCountdown_data();
        void testActionsChangedDuringCountdown();
        void testActionsChangedWithoutSource();
        void testActionsSwitchedOnWithoutSource();
        void testSavedActionsRead();

        // Weather sources
        void testWeatherSources();
        void testDefaultWeatherSource();
        void testRemoveWeatherSource_data();
        void testRemoveWeatherSource();
        void testWeatherReconnects();

        // Dome
        void testDomeCommands();
        void testDomeCommandsNotOffered();
        void testDomeMotionCommands();
        void testDomeStatusLog_data();
        void testDomeStatusLog();
        void testDomeStateLoggedWhenSet();
        void testDomeSignalsPassedOn();
        void testShutterStatusLog_data();
        void testShutterStatusLog();
        void testDomeReconnects();
        void testDomeForgotten_data();
        void testDomeForgotten();
        void testOtherDeviceRemoved();

        // Sensor readings
        void testSensorHistory();
        void testSensorRange_data();
        void testSensorRange();
        void testClearSensorHistory();
        void testNewSourceForgetsReadings();

        // Log and settings
        void testLog();
        void testStatusControl();

    private:
        ClientManager m_ClientManager;
};

void TestObservatoryProcess::initTestCase()
{
    KTEST_BEGIN();
    // INDI devices and the log follow the KStars clock
    QVERIFY(KStarsData::Create() != nullptr);
    qRegisterMetaType<ISD::Dome::Status>();
    qRegisterMetaType<ISD::Dome::ShutterStatus>();
    qRegisterMetaType<ISD::ParkStatus>();
    qRegisterMetaType<ISD::Weather::Status>();
}

void TestObservatoryProcess::cleanupTestCase()
{
    KTEST_END();
}

void TestObservatoryProcess::init()
{
    Options::setDefaultObservatoryWeatherSource(QString());
    Options::setWarningActionsActive(true);
    Options::setWeatherWarningCloseDome(true);
    Options::setWeatherWarningCloseShutter(true);
    Options::setWeatherWarningDelay(0);
    Options::setAlertActionsActive(true);
    Options::setWeatherAlertCloseDome(true);
    Options::setWeatherAlertCloseShutter(true);
    Options::setWeatherAlertDelay(0);
}

// Each change of the weather status is logged and passed on once, also over D-Bus through the same signal
void TestObservatoryProcess::testWeatherStatus()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QCOMPARE(process.status(), ISD::Weather::WEATHER_IDLE);
    QSignalSpy statusSpy(&process, &Ekos::ObservatoryProcess::newStatus);

    QVERIFY(process.addWeatherSource(weather.weather.get()));
    QCOMPARE(process.status(), ISD::Weather::WEATHER_OK);
    weather.report(ISD::Weather::WEATHER_WARNING);
    weather.report(ISD::Weather::WEATHER_WARNING);
    weather.report(ISD::Weather::WEATHER_ALERT);

    QCOMPARE(statusSpy.count(), 3);
    QCOMPARE(statusSpy.at(0).at(0).value<ISD::Weather::Status>(), ISD::Weather::WEATHER_OK);
    QCOMPARE(statusSpy.at(1).at(0).value<ISD::Weather::Status>(), ISD::Weather::WEATHER_WARNING);
    QCOMPARE(statusSpy.at(2).at(0).value<ISD::Weather::Status>(), ISD::Weather::WEATHER_ALERT);
    QCOMPARE(process.status(), ISD::Weather::WEATHER_ALERT);
    QCOMPARE(process.logText().size(), 3);
    QVERIFY(process.logText().at(0).endsWith("Weather Alert"));
    QVERIFY(process.logText().at(1).endsWith("Weather Warning"));
    QVERIFY(process.logText().at(2).endsWith("Weather is OK"));
}

void TestObservatoryProcess::testWeatherActions_data()
{
    QTest::addColumn<ISD::Weather::Status>("status");
    QTest::addColumn<bool>("parkDome");
    QTest::addColumn<bool>("closeShutter");
    QTest::addColumn<bool>("hasShutter");

    const QList<ISD::Weather::Status> statuses {ISD::Weather::WEATHER_WARNING, ISD::Weather::WEATHER_ALERT};
    for (auto status : statuses)
    {
        const QString name = status == ISD::Weather::WEATHER_WARNING ? "warning" : "alert";
        QTest::addRow("%s: park and close", qPrintable(name)) << status << true << true << true;
        QTest::addRow("%s: park only", qPrintable(name)) << status << true << false << true;
        QTest::addRow("%s: close only", qPrintable(name)) << status << false << true << true;
        QTest::addRow("%s: close, no shutter", qPrintable(name)) << status << false << true << false;
    }
}

// A warning or an alert parks the dome and closes the shutter, as set, once its delay has passed
void TestObservatoryProcess::testWeatherActions()
{
    QFETCH(ISD::Weather::Status, status);
    QFETCH(bool, parkDome);
    QFETCH(bool, closeShutter);
    QFETCH(bool, hasShutter);

    FakeDome dome(&m_ClientManager, hasShutter);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    const Ekos::WeatherActions actions {parkDome, closeShutter, false, 0};
    if (status == ISD::Weather::WEATHER_WARNING)
        process.setWarningActions(actions);
    else
        process.setAlertActions(actions);

    weather.report(status);
    QTest::qWait(SETTLE_MS);

    QCOMPARE(dome.parkSent(), parkDome);
    QCOMPARE(hasShutter && dome.closeShutterSent(), hasShutter && closeShutter);
}

// The countdown runs for the delay, and stops when the weather is OK again
void TestObservatoryProcess::testCountdown()
{
    Options::setWeatherWarningDelay(5);
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    QCOMPARE(process.warningCountdown(), -1);
    QCOMPARE(process.alertCountdown(), -1);

    weather.report(ISD::Weather::WEATHER_WARNING);
    QVERIFY(process.warningCountdown() >= 4 && process.warningCountdown() <= 5);
    QCOMPARE(process.alertCountdown(), -1);

    // An alert replaces the warning's countdown with its own
    weather.report(ISD::Weather::WEATHER_ALERT);
    QCOMPARE(process.warningCountdown(), -1);
    QTest::qWait(SETTLE_MS);
    QVERIFY(dome.parkSent());

    weather.report(ISD::Weather::WEATHER_WARNING);
    weather.report(ISD::Weather::WEATHER_OK);
    QCOMPARE(process.warningCountdown(), -1);
    QCOMPARE(process.alertCountdown(), -1);
}

void TestObservatoryProcess::testCountdownLength_data()
{
    QTest::addColumn<bool>("alert");

    QTest::newRow("warning") << false;
    QTest::newRow("alert") << true;
}

// The countdown starts at the delay in seconds
void TestObservatoryProcess::testCountdownLength()
{
    QFETCH(bool, alert);

    Options::setWeatherWarningDelay(10);
    Options::setWeatherAlertDelay(10);
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));

    weather.report(alert ? ISD::Weather::WEATHER_ALERT : ISD::Weather::WEATHER_WARNING);
    const int countdown = alert ? process.alertCountdown() : process.warningCountdown();
    QVERIFY2(countdown >= 9 && countdown <= 10, qPrintable(QString::number(countdown)));
    QCOMPARE(alert ? process.warningCountdown() : process.alertCountdown(), -1);
}

void TestObservatoryProcess::testCountdownCancelled_data()
{
    QTest::addColumn<ISD::Weather::Status>("first");
    QTest::addColumn<ISD::Weather::Status>("then");

    QTest::newRow("warning, then OK") << ISD::Weather::WEATHER_WARNING << ISD::Weather::WEATHER_OK;
    QTest::newRow("alert, then OK") << ISD::Weather::WEATHER_ALERT << ISD::Weather::WEATHER_OK;
    QTest::newRow("alert, then warning") << ISD::Weather::WEATHER_ALERT << ISD::Weather::WEATHER_WARNING;
}

// Better weather stops the countdown of worse weather, and nothing is done when its delay would have ended
void TestObservatoryProcess::testCountdownCancelled()
{
    QFETCH(ISD::Weather::Status, first);
    QFETCH(ISD::Weather::Status, then);

    Options::setWeatherWarningDelay(1);
    Options::setWeatherAlertDelay(1);
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    // A warning after an alert starts its own countdown: switch the warning actions off, so that only the alert's counts
    if (then == ISD::Weather::WEATHER_WARNING)
        process.setWarningActionsActive(false);

    weather.report(first);
    QVERIFY((first == ISD::Weather::WEATHER_ALERT ? process.alertCountdown() : process.warningCountdown()) >= 0);
    weather.report(then);
    QCOMPARE(process.warningCountdown(), -1);
    QCOMPARE(process.alertCountdown(), -1);
    QTest::qWait(1500);
    QVERIFY(!dome.parkSent());
    QVERIFY(!dome.closeShutterSent());
}

// Switching the actions off stops their countdown and is saved; switching them on during a warning starts it
void TestObservatoryProcess::testActionsSwitchedOff()
{
    Options::setWeatherWarningDelay(5);
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    weather.report(ISD::Weather::WEATHER_WARNING);
    QVERIFY(process.warningCountdown() >= 0);

    process.setWarningActionsActive(false);
    QCOMPARE(process.warningCountdown(), -1);
    QVERIFY(!process.warningActionsActive());
    QVERIFY(!Options::warningActionsActive());

    process.setWarningActionsActive(true);
    QVERIFY(process.warningCountdown() >= 0);
    QVERIFY(Options::warningActionsActive());

    // The same for an alert
    Options::setWeatherAlertDelay(5);
    Ekos::ObservatoryProcess alertProcess;
    QVERIFY(alertProcess.setDome(dome.dome.get()));
    QVERIFY(alertProcess.addWeatherSource(weather.weather.get()));
    weather.report(ISD::Weather::WEATHER_ALERT);
    QVERIFY(alertProcess.alertCountdown() >= 0);
    alertProcess.setAlertActionsActive(false);
    QCOMPARE(alertProcess.alertCountdown(), -1);
    QVERIFY(!alertProcess.alertActionsActive());
    QVERIFY(!Options::alertActionsActive());
    alertProcess.setAlertActionsActive(true);
    QVERIFY(alertProcess.alertCountdown() >= 0);
}

void TestObservatoryProcess::testActionsChangedDuringCountdown_data()
{
    QTest::addColumn<bool>("alert");

    QTest::newRow("warning") << false;
    QTest::newRow("alert") << true;
}

// During a countdown, new actions keep it running from where it was, and clearing all actions stops it
void TestObservatoryProcess::testActionsChangedDuringCountdown()
{
    QFETCH(bool, alert);

    Options::setWeatherWarningDelay(5);
    Options::setWeatherAlertDelay(5);
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    weather.report(alert ? ISD::Weather::WEATHER_ALERT : ISD::Weather::WEATHER_WARNING);
    auto countdown = [&]()
    {
        return alert ? process.alertCountdown() : process.warningCountdown();
    };
    auto setActions = [&](Ekos::WeatherActions actions)
    {
        if (alert)
            process.setAlertActions(actions);
        else
            process.setWarningActions(actions);
    };
    QVERIFY(countdown() >= 0);

    // The countdown goes on from where it was, and does not start again. A timer this long may end up to 5% late, so
    // after 2.1 s it has at most 3.15 s left, and one started again at least 4.75 s.
    QTest::qWait(2100);
    setActions({false, true, false, 5});
    QVERIFY2(countdown() >= 0 && countdown() <= 3, qPrintable(QString::number(countdown())));

    setActions({false, false, false, 5});
    QCOMPARE(countdown(), -1);
    QTest::qWait(SETTLE_MS);
    QVERIFY(!dome.parkSent());
}

// Without a weather source the actions stay as saved
void TestObservatoryProcess::testActionsChangedWithoutSource()
{
    Ekos::ObservatoryProcess process;
    QCOMPARE(process.warningActions().parkDome, true);
    QCOMPARE(process.warningActions().delay, 0u);

    process.setWarningActions({false, false, false, 30});
    process.setAlertActions({false, false, false, 30});
    QCOMPARE(process.warningActions().parkDome, true);
    QCOMPARE(process.alertActions().delay, 0u);
    QCOMPARE(Options::weatherWarningCloseDome(), true);
    QCOMPARE(Options::weatherAlertDelay(), 0u);

    // With one, they change and are saved
    FakeWeather weather("Weather A", &m_ClientManager);
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    process.setWarningActions({false, true, false, 30});
    QCOMPARE(process.warningActions().parkDome, false);
    QCOMPARE(process.warningActions().closeShutter, true);
    QCOMPARE(process.warningActions().delay, 30u);
    QCOMPARE(Options::weatherWarningCloseDome(), false);
    QCOMPARE(Options::weatherWarningDelay(), 30u);
    process.setWarningActions({true, false, false, 30});
    QCOMPARE(Options::weatherWarningCloseDome(), true);
    QCOMPARE(Options::weatherWarningCloseShutter(), false);

    process.setAlertActions({false, false, false, 20});
    QCOMPARE(process.alertActions().parkDome, false);
    QCOMPARE(process.alertActions().closeShutter, false);
    QCOMPARE(process.alertActions().delay, 20u);
    QCOMPARE(Options::weatherAlertCloseDome(), false);
    QCOMPARE(Options::weatherAlertCloseShutter(), false);
    QCOMPARE(Options::weatherAlertDelay(), 20u);
}

// The actions can be switched on and off before any weather source is known
void TestObservatoryProcess::testActionsSwitchedOnWithoutSource()
{
    Ekos::ObservatoryProcess process;
    process.setWarningActionsActive(false);
    process.setWarningActionsActive(true);
    process.setAlertActionsActive(true);
    QVERIFY(process.warningActionsActive());
    QVERIFY(process.alertActionsActive());
    QCOMPARE(process.warningCountdown(), -1);
}

// A new process starts from the saved actions; stopping the scheduler is not implemented and starts off
void TestObservatoryProcess::testSavedActionsRead()
{
    Options::setWarningActionsActive(false);
    Options::setWeatherWarningCloseDome(false);
    Options::setWeatherWarningCloseShutter(false);
    Options::setWeatherWarningDelay(7);
    Options::setAlertActionsActive(false);
    Options::setWeatherAlertCloseDome(false);
    Options::setWeatherAlertCloseShutter(false);
    Options::setWeatherAlertDelay(9);
    Ekos::ObservatoryProcess process;

    QVERIFY(!process.warningActionsActive());
    QVERIFY(!process.warningActions().parkDome);
    QVERIFY(!process.warningActions().closeShutter);
    QVERIFY(!process.warningActions().stopScheduler);
    QCOMPARE(process.warningActions().delay, 7u);
    QVERIFY(!process.alertActionsActive());
    QVERIFY(!process.alertActions().parkDome);
    QVERIFY(!process.alertActions().closeShutter);
    QVERIFY(!process.alertActions().stopScheduler);
    QCOMPARE(process.alertActions().delay, 9u);

    // With the actions on but none chosen, bad weather starts no countdown
    Options::setWarningActionsActive(true);
    Options::setAlertActionsActive(true);
    Ekos::ObservatoryProcess activeProcess;
    FakeWeather weather("Weather A", &m_ClientManager);
    QVERIFY(activeProcess.addWeatherSource(weather.weather.get()));
    weather.report(ISD::Weather::WEATHER_WARNING);
    QCOMPARE(activeProcess.warningCountdown(), -1);
    weather.report(ISD::Weather::WEATHER_ALERT);
    QCOMPARE(activeProcess.alertCountdown(), -1);
}

// The first source is used, a source is added once only, and an unknown name changes nothing
void TestObservatoryProcess::testWeatherSources()
{
    FakeWeather first("Weather A", &m_ClientManager);
    FakeWeather second("Weather B", &m_ClientManager, ISD::Weather::WEATHER_ALERT);
    Ekos::ObservatoryProcess process;
    QSignalSpy addedSpy(&process, &Ekos::ObservatoryProcess::weatherSourceAdded);
    QSignalSpy changedSpy(&process, &Ekos::ObservatoryProcess::weatherSourceChanged);

    QVERIFY(process.addWeatherSource(first.weather.get()));
    QVERIFY(process.addWeatherSource(second.weather.get()));
    QVERIFY(!process.addWeatherSource(second.weather.get()));
    QCOMPARE(process.weatherSourceNames(), QStringList({"Weather A", "Weather B"}));
    QCOMPARE(addedSpy.count(), 2);
    QCOMPARE(changedSpy.count(), 1);
    QCOMPARE(process.weatherSource(), first.weather.get());
    QCOMPARE(process.status(), ISD::Weather::WEATHER_OK);

    process.setWeatherSource("Weather X");
    QCOMPARE(process.weatherSource(), first.weather.get());

    process.setWeatherSource("Weather B");
    QCOMPARE(process.weatherSource(), second.weather.get());
    QCOMPARE(process.status(), ISD::Weather::WEATHER_ALERT);
    QCOMPARE(changedSpy.count(), 2);
    QCOMPARE(Options::defaultObservatoryWeatherSource(), QString());

    // The source not in use is not followed
    first.report(ISD::Weather::WEATHER_WARNING);
    QCOMPARE(process.status(), ISD::Weather::WEATHER_ALERT);
}

// The saved source is used when it comes, and choosing a source saves it
void TestObservatoryProcess::testDefaultWeatherSource()
{
    Options::setDefaultObservatoryWeatherSource("Weather B");
    FakeWeather first("Weather A", &m_ClientManager);
    FakeWeather second("Weather B", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.addWeatherSource(first.weather.get()));
    QVERIFY(process.addWeatherSource(second.weather.get()));
    QCOMPARE(process.weatherSource(), second.weather.get());

    process.setDefaultWeatherSource("Weather A");
    QCOMPARE(process.weatherSource(), first.weather.get());
    QCOMPARE(Options::defaultObservatoryWeatherSource(), QString("Weather A"));
}

void TestObservatoryProcess::testRemoveWeatherSource_data()
{
    QTest::addColumn<QString>("inUse");
    QTest::addColumn<QString>("removed");
    QTest::addColumn<QString>("takesOver");

    // The next source listed takes over, or the one before it if the source in use was the last
    QTest::newRow("first in use") << "Weather A" << "Weather A" << "Weather B";
    QTest::newRow("middle in use") << "Weather B" << "Weather B" << "Weather C";
    QTest::newRow("last in use") << "Weather C" << "Weather C" << "Weather B";
    QTest::newRow("another one removed") << "Weather A" << "Weather B" << "Weather A";
}

// A source that goes away leaves the list; the saved default does not change
void TestObservatoryProcess::testRemoveWeatherSource()
{
    QFETCH(QString, inUse);
    QFETCH(QString, removed);
    QFETCH(QString, takesOver);

    FakeWeather a("Weather A", &m_ClientManager);
    FakeWeather b("Weather B", &m_ClientManager);
    FakeWeather c("Weather C", &m_ClientManager);
    QMap<QString, FakeWeather *> sources{{"Weather A", &a}, {"Weather B", &b}, {"Weather C", &c}};
    Ekos::ObservatoryProcess process;
    for (auto source : sources)
        QVERIFY(process.addWeatherSource(source->weather.get()));
    process.setDefaultWeatherSource(inUse);
    QSignalSpy removedSpy(&process, &Ekos::ObservatoryProcess::weatherSourceRemoved);

    process.removeDevice(sources[removed]->generic);
    QCOMPARE(removedSpy.count(), 1);
    QVERIFY(!process.weatherSourceNames().contains(removed));
    QCOMPARE(process.weatherSource(), sources[takesOver]->weather.get());
    QCOMPARE(Options::defaultObservatoryWeatherSource(), inUse);

    sources[takesOver]->report(ISD::Weather::WEATHER_ALERT);
    QCOMPARE(process.status(), ISD::Weather::WEATHER_ALERT);
}

// A source that disconnects leaves the status idle until it is ready again; when the last one goes, none is in use
void TestObservatoryProcess::testWeatherReconnects()
{
    FakeWeather weather("Weather A", &m_ClientManager, ISD::Weather::WEATHER_WARNING);
    Ekos::ObservatoryProcess process;
    QSignalSpy disconnectedSpy(&process, &Ekos::ObservatoryProcess::weatherSourceDisconnected);
    QSignalSpy readySpy(&process, &Ekos::ObservatoryProcess::weatherSourceReady);
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    QCOMPARE(process.status(), ISD::Weather::WEATHER_WARNING);

    // The device cannot really connect without the KStars main window, so send its signals
    Q_EMIT weather.weather->Disconnected();
    QCOMPARE(process.status(), ISD::Weather::WEATHER_IDLE);
    QCOMPARE(disconnectedSpy.count(), 1);

    weather.changeProperty(ISD::Weather::WEATHER_ALERT);
    Q_EMIT weather.weather->ready();
    QCOMPARE(process.status(), ISD::Weather::WEATHER_ALERT);
    QCOMPARE(readySpy.count(), 1);

    process.removeDevice(weather.generic);
    QCOMPARE(process.weatherSource(), nullptr);
    QCOMPARE(process.status(), ISD::Weather::WEATHER_IDLE);
    QCOMPARE(disconnectedSpy.count(), 2);
    QVERIFY(process.weatherSourceNames().isEmpty());
}

// Each command reaches the dome
void TestObservatoryProcess::testDomeCommands()
{
    FakeDome dome(&m_ClientManager, true);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(!process.setDome(dome.dome.get()));
    QCOMPARE(process.dome(), dome.dome.get());

    process.parkDome();
    QVERIFY(dome.isOn("DOME_PARK", "PARK"));
    process.unparkDome();
    QVERIFY(dome.isOn("DOME_PARK", "UNPARK"));
    process.openShutter();
    QVERIFY(dome.isOn("DOME_SHUTTER", "SHUTTER_OPEN"));
    process.closeShutter();
    QVERIFY(dome.isOn("DOME_SHUTTER", "SHUTTER_CLOSE"));
    QVERIFY(process.setAutoSync(true));
    QVERIFY(dome.isOn("DOME_AUTOSYNC", "DOME_AUTOSYNC_ENABLE"));
    QVERIFY(process.setAutoSync(false));
    QVERIFY(dome.isOn("DOME_AUTOSYNC", "DOME_AUTOSYNC_DISABLE"));
    process.setDomePosition(123.5);
    QCOMPARE(dome.base.getNumber("ABS_DOME_POSITION")[0].getValue(), 123.5);
}

// A command the dome cannot do is not sent, and none is sent without a dome
void TestObservatoryProcess::testDomeCommandsNotOffered()
{
    Ekos::ObservatoryProcess process;
    process.parkDome();
    process.unparkDome();
    process.openShutter();
    process.closeShutter();
    process.abortDome();
    process.setDomePosition(10);
    process.setDomeRelativePosition(10);
    process.moveDome(ISD::Dome::DOME_CW, ISD::Dome::MOTION_START);
    QVERIFY(!process.setAutoSync(true));

    // A roll-off roof without a shutter or park
    FakeDome roof(&m_ClientManager, false, true, false, false);
    QVERIFY(process.setDome(roof.dome.get()));
    QVERIFY(roof.dome->isRolloffRoof());
    process.parkDome();
    process.openShutter();
    QVERIFY(!process.setAutoSync(true));
    QVERIFY(!roof.base.getSwitch("DOME_PARK").isValid());
    QVERIFY(!roof.base.getSwitch("DOME_SHUTTER").isValid());
}

// Turning, moving by an angle and stopping reach the dome
void TestObservatoryProcess::testDomeMotionCommands()
{
    FakeDome dome(&m_ClientManager, false, false, true);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));

    process.moveDome(ISD::Dome::DOME_CW, ISD::Dome::MOTION_START);
    QVERIFY(dome.isOn("DOME_MOTION", "DOME_CW"));
    process.moveDome(ISD::Dome::DOME_CCW, ISD::Dome::MOTION_START);
    QVERIFY(dome.isOn("DOME_MOTION", "DOME_CCW"));
    process.setDomeRelativePosition(-20);
    QCOMPARE(dome.base.getNumber("REL_DOME_POSITION")[0].getValue(), -20.0);
    process.abortDome();
    QVERIFY(dome.isOn("DOME_ABORT_MOTION", "ABORT"));
}

void TestObservatoryProcess::testDomeStatusLog_data()
{
    QTest::addColumn<bool>("rolloffRoof");
    QTest::addColumn<ISD::Dome::Status>("status");
    QTest::addColumn<QString>("log");

    using S = ISD::Dome;
    QTest::newRow("dome error") << false << S::DOME_ERROR << "Dome error. See INDI log for details.";
    QTest::newRow("dome idle") << false << S::DOME_IDLE << "Dome is idle.";
    QTest::newRow("dome clockwise") << false << S::DOME_MOVING_CW << "Dome is moving clockwise...";
    QTest::newRow("dome counter clockwise") << false << S::DOME_MOVING_CCW << "Dome is moving counter clockwise...";
    QTest::newRow("dome parked") << false << S::DOME_PARKED << "Dome is parked.";
    QTest::newRow("dome parking") << false << S::DOME_PARKING << "Dome is parking...";
    QTest::newRow("dome unparking") << false << S::DOME_UNPARKING << "Dome is unparking...";
    QTest::newRow("dome tracking") << false << S::DOME_TRACKING << "Dome is tracking.";
    QTest::newRow("roof error") << true << S::DOME_ERROR << "Rolloff roof error. See INDI log for details.";
    QTest::newRow("roof opening") << true << S::DOME_MOVING_CW << "Rolloff roof opening...";
    QTest::newRow("roof closing") << true << S::DOME_MOVING_CCW << "Rolloff roof is closing...";
    QTest::newRow("roof parked") << true << S::DOME_PARKED << "Rolloff roof is parked.";
}

// Each dome status is logged, for a dome or a roll-off roof, and passed on
void TestObservatoryProcess::testDomeStatusLog()
{
    QFETCH(bool, rolloffRoof);
    QFETCH(ISD::Dome::Status, status);
    QFETCH(QString, log);

    FakeDome dome(&m_ClientManager, false, rolloffRoof);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QSignalSpy statusSpy(&process, &Ekos::ObservatoryProcess::newDomeStatus);
    QSignalSpy logSpy(&process, &Ekos::ObservatoryProcess::newLog);

    Q_EMIT dome.dome->newStatus(status);
    QCOMPARE(statusSpy.count(), 1);
    QCOMPARE(statusSpy.first().first().value<ISD::Dome::Status>(), status);
    QCOMPARE(logSpy.count(), 1);
    QCOMPARE(logSpy.first().first().toString(), log);
}

// When a dome is set, its shutter and a failed park are logged as they are
void TestObservatoryProcess::testDomeStateLoggedWhenSet()
{
    FakeDome dome(&m_ClientManager, true);
    dome.setSwitch("DOME_SHUTTER", "SHUTTER_OPEN", IPS_OK);
    // ISD::Dome learns the park status from the driver's updates only. A failed park is the one it can take in here:
    // the others also change the actions of the KStars main window.
    dome.setSwitch("DOME_PARK", "PARK", IPS_ALERT);
    dome.generic->updateProperty(dome.base.getSwitch("DOME_PARK"));
    Ekos::ObservatoryProcess process;
    QSignalSpy readySpy(&process, &Ekos::ObservatoryProcess::domeReady);
    QSignalSpy logSpy(&process, &Ekos::ObservatoryProcess::newLog);

    QVERIFY(process.setDome(dome.dome.get()));
    QCOMPARE(readySpy.count(), 1);
    QCOMPARE(logSpy.count(), 2);
    QCOMPARE(logSpy.at(0).at(0).toString(), QString("Shutter is open."));
    QCOMPARE(logSpy.at(1).at(0).toString(), QString("Dome parking or unparking failed. See INDI log for details."));
}

// The park and shutter states, the azimuth and slaving are passed on as the dome reports them
void TestObservatoryProcess::testDomeSignalsPassedOn()
{
    FakeDome dome(&m_ClientManager, true);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QSignalSpy parkSpy(&process, &Ekos::ObservatoryProcess::newDomeParkStatus);
    QSignalSpy shutterSpy(&process, &Ekos::ObservatoryProcess::newShutterStatus);
    QSignalSpy positionSpy(&process, &Ekos::ObservatoryProcess::domePositionChanged);
    QSignalSpy autoSyncSpy(&process, &Ekos::ObservatoryProcess::domeAutoSyncChanged);
    QSignalSpy logSpy(&process, &Ekos::ObservatoryProcess::newLog);

    Q_EMIT dome.dome->newParkStatus(ISD::PARK_ERROR);
    Q_EMIT dome.dome->newShutterStatus(ISD::Dome::SHUTTER_CLOSING);
    Q_EMIT dome.dome->positionChanged(42.5);
    Q_EMIT dome.dome->newAutoSyncStatus(true);

    QCOMPARE(parkSpy.count(), 1);
    QCOMPARE(parkSpy.first().first().value<ISD::ParkStatus>(), ISD::PARK_ERROR);
    QCOMPARE(shutterSpy.count(), 1);
    QCOMPARE(shutterSpy.first().first().value<ISD::Dome::ShutterStatus>(), ISD::Dome::SHUTTER_CLOSING);
    QCOMPARE(positionSpy.count(), 1);
    QCOMPARE(positionSpy.first().first().toDouble(), 42.5);
    QCOMPARE(autoSyncSpy.count(), 1);
    QCOMPARE(autoSyncSpy.first().first().toBool(), true);
    QCOMPARE(logSpy.count(), 2);
    QCOMPARE(logSpy.at(0).at(0).toString(), QString("Dome parking or unparking failed. See INDI log for details."));
    QCOMPARE(logSpy.at(1).at(0).toString(), QString("Shutter is closing..."));
}

void TestObservatoryProcess::testShutterStatusLog_data()
{
    QTest::addColumn<ISD::Dome::ShutterStatus>("status");
    QTest::addColumn<QString>("log");

    QTest::newRow("open") << ISD::Dome::SHUTTER_OPEN << "Shutter is open.";
    QTest::newRow("opening") << ISD::Dome::SHUTTER_OPENING << "Shutter is opening...";
    QTest::newRow("closed") << ISD::Dome::SHUTTER_CLOSED << "Shutter is closed.";
    QTest::newRow("closing") << ISD::Dome::SHUTTER_CLOSING << "Shutter is closing...";
    QTest::newRow("unknown") << ISD::Dome::SHUTTER_UNKNOWN << "";
}

// Each shutter status is logged as the dome reports it
void TestObservatoryProcess::testShutterStatusLog()
{
    QFETCH(ISD::Dome::ShutterStatus, status);
    QFETCH(QString, log);

    FakeDome dome(&m_ClientManager, true);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QSignalSpy logSpy(&process, &Ekos::ObservatoryProcess::newLog);

    Q_EMIT dome.dome->newShutterStatus(status);
    QCOMPARE(logSpy.count(), log.isEmpty() ? 0 : 1);
    if (!log.isEmpty())
        QCOMPARE(logSpy.first().first().toString(), log);
}

// A dome that disconnects is ready again once its properties are known, and only then, and logs its state again
void TestObservatoryProcess::testDomeReconnects()
{
    FakeDome dome(&m_ClientManager, true);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QSignalSpy readySpy(&process, &Ekos::ObservatoryProcess::domeReady);
    QSignalSpy disconnectedSpy(&process, &Ekos::ObservatoryProcess::domeDisconnected);

    // A ready signal without a disconnection before it changes nothing
    Q_EMIT dome.dome->ready();
    QCOMPARE(readySpy.count(), 0);

    // The device cannot really connect without the KStars main window, so send its signals
    Q_EMIT dome.dome->Disconnected();
    QCOMPARE(disconnectedSpy.count(), 1);
    Q_EMIT dome.dome->Connected();
    QCOMPARE(readySpy.count(), 0);

    // Once ready again, the dome's state is logged as when it was set
    dome.setSwitch("DOME_SHUTTER", "SHUTTER_OPEN", IPS_OK);
    QSignalSpy logSpy(&process, &Ekos::ObservatoryProcess::newLog);
    Q_EMIT dome.dome->ready();
    QCOMPARE(readySpy.count(), 1);
    QCOMPARE(logSpy.count(), 1);
    QCOMPARE(logSpy.first().first().toString(), QString("Shutter is open."));
    Q_EMIT dome.dome->ready();
    QCOMPARE(readySpy.count(), 1);
    QCOMPARE(logSpy.count(), 1);
}

void TestObservatoryProcess::testDomeForgotten_data()
{
    QTest::addColumn<bool>("removed");

    QTest::newRow("dome removed") << true;
    QTest::newRow("no dome set") << false;
}

// A dome that is removed, or replaced by no dome, is no longer followed, and the weather does not park it
void TestObservatoryProcess::testDomeForgotten()
{
    QFETCH(bool, removed);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    QSignalSpy disconnectedSpy(&process, &Ekos::ObservatoryProcess::domeDisconnected);
    QSignalSpy statusSpy(&process, &Ekos::ObservatoryProcess::newDomeStatus);

    if (removed)
        process.removeDevice(dome.generic);
    else
        QVERIFY(process.setDome(nullptr));
    QCOMPARE(process.dome(), nullptr);
    QCOMPARE(disconnectedSpy.count(), 1);
    QVERIFY(!process.setDome(nullptr));

    Q_EMIT dome.dome->newStatus(ISD::Dome::DOME_IDLE);
    QCOMPARE(statusSpy.count(), 0);
    weather.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QVERIFY(!dome.parkSent());
    QVERIFY(weather.weather.get() == process.weatherSource());
}

// Removing another device leaves the dome in use
void TestObservatoryProcess::testOtherDeviceRemoved()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::ObservatoryProcess process;
    QVERIFY(process.setDome(dome.dome.get()));
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    QSignalSpy disconnectedSpy(&process, &Ekos::ObservatoryProcess::domeDisconnected);

    process.removeDevice(weather.generic);
    QCOMPARE(process.dome(), dome.dome.get());
    QCOMPARE(disconnectedSpy.count(), 0);
}

// The readings of each sensor are kept, oldest first, with the KStars time they came, and are in the history when
// they are passed on
void TestObservatoryProcess::testSensorHistory()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE, WIND});
    Ekos::ObservatoryProcess process;
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    QVERIFY(!process.hasSensorHistory(TEMPERATURE));
    QVERIFY(process.sensorHistory(TEMPERATURE).isEmpty());

    QList<int> sizesWhenPassedOn;
    connect(&process, &Ekos::ObservatoryProcess::newWeatherData, this, [&]()
    {
        sizesWhenPassedOn << process.sensorHistory(WIND).size();
    });
    weather.reportValues({12, 3});
    weather.reportValues({13, 4});

    QCOMPARE(sizesWhenPassedOn, QList<int>({1, 2}));
    QVERIFY(process.hasSensorHistory(TEMPERATURE));
    const auto history = process.sensorHistory(TEMPERATURE);
    QCOMPARE(history.size(), 2);
    QCOMPARE(history.at(0).value, 12.0);
    QCOMPARE(history.at(1).value, 13.0);
    QVERIFY(history.at(0).time <= history.at(1).time);
    const qint64 now = KStarsData::Instance()->lt().toSecsSinceEpoch();
    QVERIFY2(qAbs(now - history.at(1).time) <= 2, qPrintable(QString("%1 %2").arg(now).arg(history.at(1).time)));
    QCOMPARE(process.sensorHistory(WIND).last().value, 4.0);

    // Each status report adds the current readings again
    weather.report(ISD::Weather::WEATHER_WARNING);
    QCOMPARE(process.sensorHistory(TEMPERATURE).size(), 3);
    QCOMPARE(process.sensorHistory(TEMPERATURE).last().value, 13.0);
}

void TestObservatoryProcess::testSensorRange_data()
{
    QTest::addColumn<QList<double>>("values");
    QTest::addColumn<Ekos::SensorRange>("range");

    QTest::newRow("above 0") << QList<double> {10, 12} << Ekos::SensorRange::AboveZero;
    QTest::newRow("below 0") << QList<double> {-12, -10} << Ekos::SensorRange::BelowZero;
    QTest::newRow("from above to below") << QList<double> {5, -2} << Ekos::SensorRange::BothSides;
    QTest::newRow("from below to above") << QList<double> {-5, 2} << Ekos::SensorRange::BothSides;
    QTest::newRow("back above") << QList<double> {5, -2, 3} << Ekos::SensorRange::BothSides;
    QTest::newRow("0 first") << QList<double> {0, 3} << Ekos::SensorRange::BothSides;
    QTest::newRow("0 later") << QList<double> {3, 0} << Ekos::SensorRange::AboveZero;
}

// On which side of 0 a sensor's readings have been
void TestObservatoryProcess::testSensorRange()
{
    QFETCH(QList<double>, values);
    QFETCH(Ekos::SensorRange, range);

    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE});
    Ekos::ObservatoryProcess process;
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    QCOMPARE(process.sensorRange(TEMPERATURE), Ekos::SensorRange::BothSides);

    for (const double value : values)
        weather.reportValues({value});
    QCOMPARE(process.sensorRange(TEMPERATURE), range);
}

// Clearing the history keeps the last reading of each sensor, and the range it had
void TestObservatoryProcess::testClearSensorHistory()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE, WIND});
    Ekos::ObservatoryProcess process;
    QVERIFY(process.addWeatherSource(weather.weather.get()));
    weather.reportValues({-1, 3});
    weather.reportValues({13, 4});
    weather.reportValues({14, 5});
    QSignalSpy clearedSpy(&process, &Ekos::ObservatoryProcess::sensorHistoryCleared);

    process.clearSensorHistory();
    QCOMPARE(clearedSpy.count(), 1);
    QCOMPARE(process.sensorHistory(TEMPERATURE).size(), 1);
    QCOMPARE(process.sensorHistory(TEMPERATURE).first().value, 14.0);
    QCOMPARE(process.sensorHistory(WIND).size(), 1);
    QCOMPARE(process.sensorHistory(WIND).first().value, 5.0);
    QCOMPARE(process.sensorRange(TEMPERATURE), Ekos::SensorRange::BothSides);

    weather.reportValues({15, 6});
    QCOMPARE(process.sensorHistory(WIND).size(), 2);
}

// The readings of a source do not carry over to the next one, even for sensors of the same name
void TestObservatoryProcess::testNewSourceForgetsReadings()
{
    FakeWeather first("Weather A", &m_ClientManager);
    first.addSensors({TEMPERATURE, WIND});
    FakeWeather second("Weather B", &m_ClientManager);
    second.addSensors({TEMPERATURE});
    Ekos::ObservatoryProcess process;
    QVERIFY(process.addWeatherSource(first.weather.get()));
    QVERIFY(process.addWeatherSource(second.weather.get()));
    first.reportValues({-12, 3});
    // Not followed while the first source is in use
    second.reportValues({7});
    QCOMPARE(process.sensorHistory(TEMPERATURE).size(), 1);

    process.setWeatherSource("Weather B");
    QVERIFY(!process.hasSensorHistory(WIND));
    // Nor the range of a sensor the new source does not have
    QCOMPARE(process.sensorRange(WIND), Ekos::SensorRange::BothSides);
    // The new source's readings, taken in when it is chosen
    QCOMPARE(process.sensorHistory(TEMPERATURE).size(), 1);
    QCOMPARE(process.sensorHistory(TEMPERATURE).first().value, 7.0);
    QCOMPARE(process.sensorRange(TEMPERATURE), Ekos::SensorRange::AboveZero);
}

// The log keeps the newest entry first, with its time, and can be cleared
void TestObservatoryProcess::testLog()
{
    Ekos::ObservatoryProcess process;
    QSignalSpy logSpy(&process, &Ekos::ObservatoryProcess::newLog);

    process.appendLogText("first");
    process.appendLogText("second");
    QCOMPARE(logSpy.count(), 2);
    QCOMPARE(logSpy.at(1).at(0).toString(), QString("second"));
    QCOMPARE(process.logText().size(), 2);
    QVERIFY(process.logText().at(0).endsWith(" second"));
    QVERIFY(process.logText().at(1).endsWith(" first"));
    QVERIFY(process.logText().at(0).contains(QRegularExpression("^\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d ")));
    QCOMPARE(process.getLogText(), process.logText().join("\n"));

    process.clearLog();
    QVERIFY(process.logText().isEmpty());
    QCOMPARE(logSpy.count(), 3);
    QVERIFY(logSpy.at(2).at(0).toString().isEmpty());
}

// The settings of the observatory status start off and are saved when changed
void TestObservatoryProcess::testStatusControl()
{
    Options::setObservatoryStatusUseDome(false);
    Options::setObservatoryStatusUseShutter(false);
    Options::setObservatoryStatusUseWeather(false);
    Ekos::ObservatoryProcess process;
    QVERIFY(!process.statusControl().useDome);
    QVERIFY(!process.statusControl().useShutter);
    QVERIFY(!process.statusControl().useWeather);

    process.setStatusControl({true, false, true});
    QVERIFY(process.statusControl().useDome);
    QVERIFY(!process.statusControl().useShutter);
    QVERIFY(process.statusControl().useWeather);
    QVERIFY(Options::observatoryStatusUseDome());
    QVERIFY(!Options::observatoryStatusUseShutter());
    QVERIFY(Options::observatoryStatusUseWeather());

    process.setStatusControl({false, true, false});
    QVERIFY(process.statusControl().useShutter);
    QVERIFY(!Options::observatoryStatusUseDome());
    QVERIFY(Options::observatoryStatusUseShutter());
    QVERIFY(!Options::observatoryStatusUseWeather());
}

// As QTEST_MAIN, but with a QGuiApplication, so that a widget cannot be created
int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    app.setAttribute(Qt::AA_Use96Dpi, true);
    TestObservatoryProcess test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}

#include "test_observatoryprocess.moc"
