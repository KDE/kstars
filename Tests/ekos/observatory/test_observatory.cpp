/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/observatory/observatory.h"
#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indidome.h"
#include "indi/indistd.h"
#include "indi/indiweather.h"
#include "kstarsdata.h"
#include "Options.h"

#include <parentdevice.h>

#include "../../testhelpers.h"

#include <QCheckBox>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QIcon>
#include <QImage>
#include <QLineEdit>
#include <QPushButton>
#include <QMap>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QSignalSpy>
#include <QTest>

#include <memory>

namespace
{
// An INDI device that is not connected to any server. Commands sent to it only change its own properties,
// where the tests read them back.
struct FakeDevice
{
    FakeDevice(const QString &name, ClientManager *manager) : base(INDI::ParentDevice::Valid)
    {
        base.setDeviceName(name.toLatin1().constData());
        QSharedPointer<DriverInfo> driver(new DriverInfo(name));
        QSharedPointer<DeviceInfo> info(new DeviceInfo(driver, base));
        generic.reset(new ISD::GenericDevice(info, manager));
    }

    void addSwitch(const char *property, const char *first, const char *second)
    {
        INDI::PropertySwitch sp(2);
        sp[0].fill(first, first, ISS_OFF);
        sp[1].fill(second, second, ISS_OFF);
        sp.fill(base.getDeviceName(), property, property, "Main", IP_RW, ISR_ATMOST1, 0, IPS_IDLE);
        base.registerProperty(sp);
    }

    bool isOn(const char *property, const char *element) const
    {
        auto sp = base.getSwitch(property);
        auto widget = sp.isValid() ? sp.findWidgetByName(element) : nullptr;
        return widget != nullptr && widget->getState() == ISS_ON;
    }

    // Puts a switch into the state its driver reports, without telling KStars
    void setSwitch(const char *property, const char *element, IPState state)
    {
        auto sp = base.getSwitch(property);
        sp.reset();
        sp.findWidgetByName(element)->setState(ISS_ON);
        sp.setState(state);
    }

    INDI::ParentDevice base;
    QSharedPointer<ISD::GenericDevice> generic;
};

struct FakeDome : FakeDevice
{
    FakeDome(ClientManager *manager, bool withShutter, bool rolloffRoof = false, bool withMotion = false,
             bool withPark = true)
        : FakeDevice("Fake Dome", manager)
    {
        if (withPark)
            addSwitch("DOME_PARK", "PARK", "UNPARK");
        // A roll-off roof opens and closes with DOME_MOTION too, but has no position
        if (withMotion || rolloffRoof)
            addSwitch("DOME_MOTION", "DOME_CW", "DOME_CCW");
        if (withMotion)
        {
            INDI::PropertySwitch abort(1);
            abort[0].fill("ABORT", "Abort", ISS_OFF);
            abort.fill(base.getDeviceName(), "DOME_ABORT_MOTION", "Abort", "Main", IP_RW, ISR_ATMOST1, 0, IPS_IDLE);
            base.registerProperty(abort);
            INDI::PropertyNumber relative(1);
            relative[0].fill("DOME_RELATIVE_POSITION", "Degrees", "%6.2f", -180, 180, 1, 0);
            relative.fill(base.getDeviceName(), "REL_DOME_POSITION", "Relative Position", "Main", IP_RW, 0, IPS_IDLE);
            base.registerProperty(relative);
        }
        if (withShutter)
            addSwitch("DOME_SHUTTER", "SHUTTER_OPEN", "SHUTTER_CLOSE");
        if (!rolloffRoof)
        {
            addSwitch("DOME_AUTOSYNC", "DOME_AUTOSYNC_ENABLE", "DOME_AUTOSYNC_DISABLE");
            INDI::PropertyNumber position(1);
            position[0].fill("DOME_ABSOLUTE_POSITION", "Degrees", "%6.2f", 0, 360, 1, 0);
            position.fill(base.getDeviceName(), "ABS_DOME_POSITION", "Absolute Position", "Main", IP_RW, 0, IPS_IDLE);
            base.registerProperty(position);
        }
        dome.reset(new ISD::Dome(generic.get()));
        dome->registeProperties();
    }

    bool parkSent() const
    {
        return isOn("DOME_PARK", "PARK");
    }
    bool closeShutterSent() const
    {
        return isOn("DOME_SHUTTER", "SHUTTER_CLOSE");
    }

    std::unique_ptr<ISD::Dome> dome;
};

struct FakeWeather : FakeDevice
{
    FakeWeather(const QString &name, ClientManager *manager, ISD::Weather::Status status = ISD::Weather::WEATHER_OK)
        : FakeDevice(name, manager)
    {
        INDI::PropertyLight lp(1);
        lp[0].fill("WEATHER_FORECAST", "Weather", IPS_IDLE);
        lp.fill(base.getDeviceName(), "WEATHER_STATUS", "Status", "Main", static_cast<IPState>(status));
        base.registerProperty(lp);
        weather.reset(new ISD::Weather(generic.get()));
    }

    // The INDI client changes the property first, and KStars hears about it afterwards
    void changeProperty(ISD::Weather::Status status)
    {
        base.getLight("WEATHER_STATUS").setState(static_cast<IPState>(status));
    }
    void notify()
    {
        generic->updateProperty(base.getLight("WEATHER_STATUS"));
    }
    void report(ISD::Weather::Status status)
    {
        changeProperty(status);
        notify();
    }

    // The readings of a weather station are the numbers of WEATHER_PARAMETERS, with the sensor as label
    void addSensors(const QStringList &labels)
    {
        INDI::PropertyNumber np(labels.size());
        for (int i = 0; i < labels.size(); i++)
        {
            const QByteArray name = QString("SENSOR_%1").arg(i).toLatin1(), label = labels.at(i).toLatin1();
            np[i].fill(name.constData(), label.constData(), "%.2f", -1000, 1000, 0, 0);
        }
        np.fill(base.getDeviceName(), "WEATHER_PARAMETERS", "Parameters", "Main", IP_RO, 0, IPS_OK);
        base.registerProperty(np);
    }
    void reportValues(const QList<double> &values)
    {
        auto np = base.getNumber("WEATHER_PARAMETERS");
        for (int i = 0; i < values.size(); i++)
            np[i].setValue(values.at(i));
        generic->updateProperty(np);
    }

    std::unique_ptr<ISD::Weather> weather;
};

// Stands in for an INDI server and records the commands KStars sends to it
struct RecordingServer
{
    bool start(ClientManager *manager)
    {
        if (!server.listen(QHostAddress::LocalHost))
            return false;
        manager->setServer("127.0.0.1", server.serverPort());
        return manager->connectServer() && server.waitForNewConnection(5000)
               && (socket = server.nextPendingConnection()) != nullptr;
    }

    // How many commands for each property arrived since the last call
    QMap<QString, int> commands()
    {
        while (socket->waitForReadyRead(200))
            received += socket->readAll();
        QMap<QString, int> counts;
        static const QRegularExpression command("<new\\w+Vector[^>]*\\sname=[\"']([A-Z_]+)[\"']");
        auto matches = command.globalMatch(QString::fromLatin1(received));
        while (matches.hasNext())
            counts[matches.next().captured(1)]++;
        received.clear();
        return counts;
    }

    QTcpServer server;
    QTcpSocket *socket {nullptr};
    QByteArray received;
};

// Long enough for a zero delay to expire
constexpr int SETTLE_MS = 100;

const QString TEMPERATURE = "Temperature (C)";
const QString WIND = "Wind (kph)";

// The name button of a sensor in the readings box
QAbstractButton *sensorButton(Ekos::Observatory &observatory, const QString &label)
{
    return observatory.sensorData->findChild<QPushButton *>(label);
}

// The value box next to the name button of a sensor
QString sensorValue(Ekos::Observatory &observatory, const QString &label)
{
    auto layout = qobject_cast<QGridLayout *>(observatory.sensorData->layout());
    auto button = sensorButton(observatory, label);
    if (layout == nullptr || button == nullptr)
        return QString();
    int row, column, rowSpan, columnSpan;
    layout->getItemPosition(layout->indexOf(button), &row, &column, &rowSpan, &columnSpan);
    auto item = layout->itemAtPosition(row, 1);
    auto value = item ? qobject_cast<QLineEdit *>(item->widget()) : nullptr;
    return value ? value->text() : QString();
}

// Whether the widget itself is disabled, whatever the state of the box it sits in
bool disabledItself(const QWidget *widget)
{
    return widget->testAttribute(Qt::WA_ForceDisabled);
}

// The values the graph shows
QList<double> graphValues(Ekos::Observatory &observatory)
{
    QList<double> values;
    auto data = observatory.sensorGraphs->graph()->data();
    for (auto it = data->constBegin(); it != data->constEnd(); ++it)
        values << it->value;
    return values;
}
}

/**
 * The reaction of the Ekos observatory module to the weather, and the dome controls.
 *
 * The thresholds of the weather sensors belong to the INDI weather drivers. KStars only sees the
 * resulting status: idle, OK, warning or alert.
 */
class TestObservatory : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void init();

        void testWeatherActions_data();
        void testWeatherActions();
        void testActionWaitsForDelay();
        void testCountdownCancelled_data();
        void testCountdownCancelled();
        void testActionsDeactivated();
        void testAlertBeforeModuleStarts();
        void testDelayChangedDuringCountdown_data();
        void testDelayChangedDuringCountdown();
        void testActionsClearedDuringCountdown_data();
        void testActionsClearedDuringCountdown();

        void testSecondWeatherSource();
        void testDefaultWeatherSource();
        void testChosenWeatherSourceSaved();
        void testSavedWeatherSettingsShown_data();
        void testSavedWeatherSettingsShown();
        void testWeatherStatusShown_data();
        void testWeatherStatusShown();
        void testUnknownWeatherSource();
        void testRemoveActiveWeatherSource();
        void testRemovalKeepsSavedSource_data();
        void testRemovalKeepsSavedSource();
        void testRemoveWeatherSource_data();
        void testRemoveWeatherSource();
        void testStatusReadBeforeUpdate();
        void testWeatherReconnects_data();
        void testWeatherReconnects();

        void testWeatherBeforeDome();
        void testAlertWithoutDome();

        void testDomeButtons();
        void testDomeWithoutPark();
        void testDomeReplaced();
        void testDomeCleared();
        void testDomeInitialState();
        void testDomeDisconnects_data();
        void testDomeDisconnects();
        void testDomeButtonsAfterReconnection_data();
        void testDomeButtonsAfterReconnection();
        void testParkStatus_data();
        void testParkStatus();
        void testDomeStatus_data();
        void testDomeStatus();
        void testTurnAfterTurn_data();
        void testTurnAfterTurn();
        void testParkError_data();
        void testParkError();
        void testShutterStatus_data();
        void testShutterStatus();
        void testSlaving();

        // Settings
        void testStatusControlSettings_data();
        void testStatusControlSettings();
        void testWarningActionsBox();
        void testAutoScaleSetting();
        void testClearLog();
        void testStopSchedulerHidden();

        // Sensor readings and their graph
        void testSensorReadings();
        void testFirstSensorShown();
        void testSelectSensor();
        void testGraphScaling_data();
        void testGraphScaling();
        void testGraphScalingOfHiddenSensor();
        void testClearHistory();
        void testSensorsOfNewSource();

    private:
        ClientManager m_ClientManager;
};

void TestObservatory::initTestCase()
{
    KTEST_BEGIN();
    // INDI devices follow the KStars clock
    QVERIFY(KStarsData::Create() != nullptr);
}

void TestObservatory::cleanupTestCase()
{
    KTEST_END();
}

void TestObservatory::init()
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

void TestObservatory::testWeatherActions_data()
{
    QTest::addColumn<ISD::Weather::Status>("status");
    QTest::addColumn<bool>("closeDome");
    QTest::addColumn<bool>("closeShutter");
    QTest::addColumn<bool>("hasShutter");

    QTest::newRow("alert, dome and shutter") << ISD::Weather::WEATHER_ALERT << true << true << true;
    QTest::newRow("alert, dome only") << ISD::Weather::WEATHER_ALERT << true << false << true;
    QTest::newRow("alert, shutter only") << ISD::Weather::WEATHER_ALERT << false << true << true;
    QTest::newRow("alert, nothing selected") << ISD::Weather::WEATHER_ALERT << false << false << true;
    QTest::newRow("alert, dome without shutter") << ISD::Weather::WEATHER_ALERT << true << true << false;
    QTest::newRow("warning, dome and shutter") << ISD::Weather::WEATHER_WARNING << true << true << true;
    QTest::newRow("warning, dome only") << ISD::Weather::WEATHER_WARNING << true << false << true;
    QTest::newRow("warning, shutter only") << ISD::Weather::WEATHER_WARNING << false << true << true;
}

// The selected actions run for their own status only
void TestObservatory::testWeatherActions()
{
    QFETCH(ISD::Weather::Status, status);
    QFETCH(bool, closeDome);
    QFETCH(bool, closeShutter);
    QFETCH(bool, hasShutter);

    // Select the opposite actions for the other status, to notice if the two are mixed up
    const bool alert = (status == ISD::Weather::WEATHER_ALERT);
    Options::setWeatherAlertCloseDome(alert ? closeDome : !closeDome);
    Options::setWeatherAlertCloseShutter(alert ? closeShutter : !closeShutter);
    Options::setWeatherWarningCloseDome(alert ? !closeDome : closeDome);
    Options::setWeatherWarningCloseShutter(alert ? !closeShutter : closeShutter);

    FakeDome dome(&m_ClientManager, hasShutter);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    QTest::qWait(SETTLE_MS);
    QVERIFY(!dome.parkSent());
    QVERIFY(!dome.closeShutterSent());

    QSignalSpy statusSpy(&observatory, &Ekos::Observatory::newStatus);
    weather.report(status);
    QCOMPARE(statusSpy.count(), 1);
    QCOMPARE(statusSpy.at(0).at(0).value<ISD::Weather::Status>(), status);
    QCOMPARE(observatory.status(), status);

    QTest::qWait(SETTLE_MS);
    QCOMPARE(dome.parkSent(), closeDome);
    QCOMPARE(dome.closeShutterSent(), closeShutter && hasShutter);
}

void TestObservatory::testActionWaitsForDelay()
{
    Options::setWeatherAlertDelay(1);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    QElapsedTimer elapsed;
    elapsed.start();
    weather.report(ISD::Weather::WEATHER_ALERT);
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 5000);
    // Qt's coarse timers may fire up to 5% early
    QVERIFY2(elapsed.elapsed() >= 950, qPrintable(QString("Parked after %1 ms").arg(elapsed.elapsed())));
    QVERIFY(dome.closeShutterSent());
}

void TestObservatory::testCountdownCancelled_data()
{
    QTest::addColumn<ISD::Weather::Status>("bad");
    QTest::addColumn<ISD::Weather::Status>("better");

    QTest::newRow("alert, then OK") << ISD::Weather::WEATHER_ALERT << ISD::Weather::WEATHER_OK;
    QTest::newRow("alert, then warning") << ISD::Weather::WEATHER_ALERT << ISD::Weather::WEATHER_WARNING;
    QTest::newRow("warning, then OK") << ISD::Weather::WEATHER_WARNING << ISD::Weather::WEATHER_OK;
}

// Weather that improves during the delay leaves the dome alone
void TestObservatory::testCountdownCancelled()
{
    QFETCH(ISD::Weather::Status, bad);
    QFETCH(ISD::Weather::Status, better);

    Options::setWeatherAlertDelay(1);
    Options::setWeatherWarningDelay(better == ISD::Weather::WEATHER_WARNING ? 600 : 1);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.report(bad);
    QTest::qWait(SETTLE_MS);
    weather.report(better);
    QTest::qWait(1500);
    QVERIFY(!dome.parkSent());
    QVERIFY(!dome.closeShutterSent());
}

// Unchecking the alert box stops a running countdown, checking it starts the countdown again
void TestObservatory::testActionsDeactivated()
{
    Options::setWeatherAlertDelay(1);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.report(ISD::Weather::WEATHER_ALERT);
    // The box is disabled while the dome is not connected, so send the signal of a click
    Q_EMIT observatory.weatherAlertBox->clicked(false);
    QVERIFY(!Options::alertActionsActive());
    QTest::qWait(1500);
    QVERIFY(!dome.parkSent());

    Q_EMIT observatory.weatherAlertBox->clicked(true);
    QVERIFY(Options::alertActionsActive());
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 5000);
}

// Ekos may start while the weather is already bad
void TestObservatory::testAlertBeforeModuleStarts()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager, ISD::Weather::WEATHER_ALERT);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 5000);
    QVERIFY(dome.closeShutterSent());
}

void TestObservatory::testDelayChangedDuringCountdown_data()
{
    QTest::addColumn<ISD::Weather::Status>("status");

    QTest::newRow("alert") << ISD::Weather::WEATHER_ALERT;
    QTest::newRow("warning") << ISD::Weather::WEATHER_WARNING;
}

// A delay that is changed during a countdown must apply to the next alert or warning at the latest
void TestObservatory::testDelayChangedDuringCountdown()
{
    QFETCH(ISD::Weather::Status, status);
    const bool alert = (status == ISD::Weather::WEATHER_ALERT);
    Options::setWeatherAlertDelay(600);
    Options::setWeatherWarningDelay(600);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.report(status);
    (alert ? observatory.weatherAlertDelaySB : observatory.weatherWarningDelaySB)->setValue(0);
    QCOMPARE(alert ? Options::weatherAlertDelay() : Options::weatherWarningDelay(), 0U);
    weather.report(ISD::Weather::WEATHER_OK);
    QVERIFY(!dome.parkSent());

    weather.report(status);
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 2000);
}

void TestObservatory::testActionsClearedDuringCountdown_data()
{
    QTest::addColumn<ISD::Weather::Status>("status");

    QTest::newRow("alert") << ISD::Weather::WEATHER_ALERT;
    QTest::newRow("warning") << ISD::Weather::WEATHER_WARNING;
}

// Clearing both actions during a countdown stops it, so the panel no longer counts down, and nothing is done when the
// delay ends. Choosing an action again while the weather is still bad starts a new countdown.
void TestObservatory::testActionsClearedDuringCountdown()
{
    QFETCH(ISD::Weather::Status, status);
    const bool alert = (status == ISD::Weather::WEATHER_ALERT);
    Options::setWeatherAlertDelay(10);
    Options::setWeatherWarningDelay(10);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    // The panel updates the countdown once a second
    auto countdown = alert ? observatory.weatherAlertStatusLabel : observatory.weatherWarningStatusLabel;

    weather.report(status);
    QTRY_VERIFY_WITH_TIMEOUT(countdown->text().endsWith("seconds remaining"), 2500);

    // The boxes are disabled while the dome is not connected, so set them and send the signal of a click
    for (auto box : alert ? QList<QCheckBox *> {observatory.weatherAlertDomeCB, observatory.weatherAlertShutterCB}
            : QList<QCheckBox *> {observatory.weatherWarningDomeCB, observatory.weatherWarningShutterCB})
    {
        box->setChecked(false);
        Q_EMIT box->clicked(false);
    }
    QVERIFY(!(alert ? Options::weatherAlertCloseDome() : Options::weatherWarningCloseDome()));
    QVERIFY(!(alert ? Options::weatherAlertCloseShutter() : Options::weatherWarningCloseShutter()));
    QTRY_COMPARE_WITH_TIMEOUT(countdown->text(), QString("Status: inactive"), 2500);
    QVERIFY(!dome.parkSent());
    QVERIFY(!dome.closeShutterSent());

    (alert ? observatory.weatherAlertDelaySB : observatory.weatherWarningDelaySB)->setValue(1);
    QTest::qWait(1500);
    QVERIFY(!dome.parkSent());
    auto parkBox = alert ? observatory.weatherAlertDomeCB : observatory.weatherWarningDomeCB;
    parkBox->setChecked(true);
    Q_EMIT parkBox->clicked(true);
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 5000);
    QVERIFY(!dome.closeShutterSent());
}

// A second weather source must not stop KStars from listening to the one in use
void TestObservatory::testSecondWeatherSource()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather first("Weather A", &m_ClientManager);
    FakeWeather second("Weather B", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(first.weather.get()));
    QVERIFY(observatory.addWeatherSource(second.weather.get()));
    QVERIFY(!observatory.addWeatherSource(second.weather.get()));
    QCOMPARE(observatory.weatherSourceCombo->count(), 2);
    QCOMPARE(observatory.weatherSourceCombo->currentText(), QString("Weather A"));

    // The source that is not selected is ignored
    second.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_OK);
    QVERIFY(!dome.parkSent());

    first.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QVERIFY(dome.parkSent());
}

// The saved default source takes over from the one that happened to connect first
void TestObservatory::testDefaultWeatherSource()
{
    Options::setDefaultObservatoryWeatherSource("Weather B");

    FakeDome dome(&m_ClientManager, true);
    FakeWeather first("Weather A", &m_ClientManager);
    FakeWeather second("Weather B", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(first.weather.get()));
    QVERIFY(observatory.addWeatherSource(second.weather.get()));
    QCOMPARE(observatory.weatherSourceCombo->currentText(), QString("Weather B"));
    QCOMPARE(Options::defaultObservatoryWeatherSource(), QString("Weather B"));

    first.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_OK);
    QVERIFY(!dome.parkSent());

    second.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QVERIFY(dome.parkSent());
}

// The source chosen in the list is saved, to be used the next time. Sources that merely connect save nothing.
void TestObservatory::testChosenWeatherSourceSaved()
{
    FakeWeather first("Weather A", &m_ClientManager);
    FakeWeather second("Weather B", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(first.weather.get()));
    QVERIFY(observatory.addWeatherSource(second.weather.get()));
    QCOMPARE(Options::defaultObservatoryWeatherSource(), QString());

    observatory.weatherSourceCombo->setCurrentText("Weather B");
    QCOMPARE(Options::defaultObservatoryWeatherSource(), QString("Weather B"));
}

void TestObservatory::testSavedWeatherSettingsShown_data()
{
    QTest::addColumn<bool>("warningActive");
    QTest::addColumn<bool>("alertActive");
    QTest::addColumn<bool>("warningShutter");

    QTest::newRow("warning actions off") << false << true << true;
    QTest::newRow("alert actions off") << true << false << false;
}

// The weather boxes show the settings saved earlier, and showing them changes none of them
void TestObservatory::testSavedWeatherSettingsShown()
{
    QFETCH(bool, warningActive);
    QFETCH(bool, alertActive);
    QFETCH(bool, warningShutter);

    Options::setWarningActionsActive(warningActive);
    Options::setAlertActionsActive(alertActive);
    Options::setWeatherWarningCloseShutter(warningShutter);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    QCOMPARE(observatory.weatherWarningBox->isChecked(), warningActive);
    QCOMPARE(observatory.weatherAlertBox->isChecked(), alertActive);
    QCOMPARE(observatory.weatherWarningShutterCB->isChecked(), warningShutter);
    QCOMPARE(Options::warningActionsActive(), warningActive);
    QCOMPARE(Options::alertActionsActive(), alertActive);
    QCOMPARE(Options::weatherWarningCloseShutter(), warningShutter);
}

void TestObservatory::testWeatherStatusShown_data()
{
    QTest::addColumn<ISD::Weather::Status>("status");
    QTest::addColumn<QString>("icon");
    QTest::addColumn<QString>("log");

    QTest::newRow("OK") << ISD::Weather::WEATHER_OK << "security-high" << "Weather is OK";
    QTest::newRow("warning") << ISD::Weather::WEATHER_WARNING << "security-medium" << "Weather Warning";
    QTest::newRow("alert") << ISD::Weather::WEATHER_ALERT << "security-low" << "Weather Alert";
}

// Each weather status has its own icon and log entry. A disconnected source shows none.
void TestObservatory::testWeatherStatusShown()
{
    QFETCH(ISD::Weather::Status, status);
    QFETCH(QString, icon);
    QFETCH(QString, log);

    const QImage expected = QIcon::fromTheme(icon).pixmap(QSize(28, 28)).toImage();
    if (expected.isNull())
        QSKIP(qPrintable(QString("The icon theme \"%1\" has no %2 icon").arg(QIcon::themeName(), icon)));

    FakeWeather weather("Weather A", &m_ClientManager, ISD::Weather::WEATHER_IDLE);
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    QVERIFY(observatory.weatherStatusLabel->pixmap().isNull());
    QSignalSpy logSpy(&observatory, &Ekos::Observatory::newLog);

    weather.report(status);
    QCOMPARE(observatory.status(), status);
    QVERIFY(!logSpy.isEmpty());
    QCOMPARE(logSpy.first().at(0).toString(), log);
    QCOMPARE(observatory.weatherStatusLabel->pixmap().toImage(), expected);

    Q_EMIT weather.weather->Disconnected();
    QVERIFY(observatory.weatherStatusLabel->pixmap().isNull());
}

// A name that is not one of the weather sources leaves the one in use
void TestObservatory::testUnknownWeatherSource()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    observatory.setWeatherSource("Weather X");
    QCOMPARE(observatory.weatherSourceCombo->currentText(), QString("Weather A"));
    weather.report(ISD::Weather::WEATHER_ALERT);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 2000);
}

// When the source in use goes away, the remaining one takes over
void TestObservatory::testRemoveActiveWeatherSource()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather first("Weather A", &m_ClientManager);
    FakeWeather second("Weather B", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(first.weather.get()));
    QVERIFY(observatory.addWeatherSource(second.weather.get()));

    observatory.removeDevice(first.generic);
    QCOMPARE(observatory.weatherSourceCombo->count(), 1);
    QCOMPARE(observatory.weatherSourceCombo->currentText(), QString("Weather B"));

    second.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QVERIFY(dome.parkSent());
}

void TestObservatory::testRemovalKeepsSavedSource_data()
{
    QTest::addColumn<bool>("withSecond");

    QTest::newRow("another source takes over") << true;
    QTest::newRow("no source left") << false;
}

// A source that goes away, for example when Ekos stops, stays the saved default, and is used again when it comes back
void TestObservatory::testRemovalKeepsSavedSource()
{
    QFETCH(bool, withSecond);
    Options::setDefaultObservatoryWeatherSource("Weather A");

    FakeDome dome(&m_ClientManager, true);
    FakeWeather first("Weather A", &m_ClientManager);
    FakeWeather second("Weather B", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(first.weather.get()));
    if (withSecond)
        QVERIFY(observatory.addWeatherSource(second.weather.get()));

    observatory.removeDevice(first.generic);
    QCOMPARE(observatory.weatherSourceCombo->currentText(), withSecond ? QString("Weather B") : QString());
    QCOMPARE(Options::defaultObservatoryWeatherSource(), QString("Weather A"));

    QVERIFY(observatory.addWeatherSource(first.weather.get()));
    QCOMPARE(observatory.weatherSourceCombo->currentText(), QString("Weather A"));
    QCOMPARE(Options::defaultObservatoryWeatherSource(), QString("Weather A"));
    first.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QVERIFY(dome.parkSent());
}

void TestObservatory::testRemoveWeatherSource_data()
{
    QTest::addColumn<QString>("removed");
    QTest::addColumn<QStringList>("remaining");

    QTest::newRow("first") << "Weather A" << QStringList{"Weather B", "Weather C"};
    QTest::newRow("middle") << "Weather B" << QStringList{"Weather A", "Weather C"};
    QTest::newRow("last") << "Weather C" << QStringList{"Weather A", "Weather B"};
    QTest::newRow("not a weather source") << "Fake Dome" << QStringList{"Weather A", "Weather B", "Weather C"};
}

// Removing one of several weather sources leaves the others listed and usable
void TestObservatory::testRemoveWeatherSource()
{
    QFETCH(QString, removed);
    QFETCH(QStringList, remaining);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather a("Weather A", &m_ClientManager);
    FakeWeather b("Weather B", &m_ClientManager);
    FakeWeather c("Weather C", &m_ClientManager);
    QMap<QString, FakeWeather *> sources{{"Weather A", &a}, {"Weather B", &b}, {"Weather C", &c}};
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    for (auto source : sources)
        QVERIFY(observatory.addWeatherSource(source->weather.get()));

    observatory.removeDevice(removed == "Fake Dome" ? dome.generic : sources[removed]->generic);

    QStringList listed;
    for (int i = 0; i < observatory.weatherSourceCombo->count(); i++)
        listed << observatory.weatherSourceCombo->itemText(i);
    QCOMPARE(listed, remaining);

    // Each remaining source can still be selected, and the observatory follows it
    for (const auto &name : remaining)
    {
        observatory.weatherSourceCombo->setCurrentText(name);
        sources[name]->report(ISD::Weather::WEATHER_WARNING);
        QCOMPARE(observatory.status(), ISD::Weather::WEATHER_WARNING);
        sources[name]->report(ISD::Weather::WEATHER_OK);
        QCOMPARE(observatory.status(), ISD::Weather::WEATHER_OK);
    }

    // A removed source is no longer held, so it can be added again when it comes back
    if (sources.contains(removed))
        QVERIFY(observatory.addWeatherSource(sources[removed]->weather.get()));
}

// The INDI client changes the property in its own thread before KStars is notified. Reading the status in
// between, for example over D-Bus, must not hide the change.
void TestObservatory::testStatusReadBeforeUpdate()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.changeProperty(ISD::Weather::WEATHER_ALERT);
    QCOMPARE(weather.weather->status(), ISD::Weather::WEATHER_ALERT);
    weather.notify();
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QVERIFY(dome.parkSent());
}

void TestObservatory::testWeatherReconnects_data()
{
    QTest::addColumn<ISD::Weather::Status>("before");
    QTest::addColumn<ISD::Weather::Status>("after");
    QTest::addColumn<bool>("delayed");

    QTest::newRow("still OK") << ISD::Weather::WEATHER_OK << ISD::Weather::WEATHER_OK << false;
    QTest::newRow("still OK, reported later") << ISD::Weather::WEATHER_OK << ISD::Weather::WEATHER_OK << true;
    QTest::newRow("alert") << ISD::Weather::WEATHER_OK << ISD::Weather::WEATHER_ALERT << false;
    QTest::newRow("alert, reported later") << ISD::Weather::WEATHER_OK << ISD::Weather::WEATHER_ALERT << true;
}

// KStars must pick up the weather again after the device was disconnected, whether the device reports
// its status as soon as it is ready or with its next update
void TestObservatory::testWeatherReconnects()
{
    QFETCH(ISD::Weather::Status, before);
    QFETCH(ISD::Weather::Status, after);
    QFETCH(bool, delayed);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    weather.report(before);
    QCOMPARE(observatory.status(), before);
    QVERIFY(observatory.weatherBox->isEnabled());

    // The device cannot really connect without the KStars main window, so send its signals
    Q_EMIT weather.weather->Disconnected();
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_IDLE);
    QVERIFY(!observatory.weatherBox->isEnabled());

    weather.changeProperty(delayed ? ISD::Weather::WEATHER_IDLE : after);
    Q_EMIT weather.weather->ready();
    QVERIFY(observatory.weatherBox->isEnabled());
    if (delayed)
        weather.report(after);
    QCOMPARE(observatory.status(), after);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(dome.parkSent(), after == ISD::Weather::WEATHER_ALERT);
}

// The devices connect in any order. The alert actions must stay as saved, and be shown as such.
void TestObservatory::testWeatherBeforeDome()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    QVERIFY(observatory.setDome(dome.dome.get()));

    QVERIFY(observatory.weatherWarningDomeCB->isChecked());
    QVERIFY(observatory.weatherWarningShutterCB->isChecked());
    QVERIFY(observatory.weatherAlertDomeCB->isChecked());
    QVERIFY(observatory.weatherAlertShutterCB->isChecked());

    // Changing the delay saves all alert actions
    observatory.weatherAlertDelaySB->setValue(1);
    QCOMPARE(Options::weatherAlertDelay(), 1U);
    QVERIFY(Options::weatherAlertCloseDome());
    QVERIFY(Options::weatherAlertCloseShutter());

    weather.report(ISD::Weather::WEATHER_ALERT);
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 5000);
    QVERIFY(dome.closeShutterSent());
}

void TestObservatory::testAlertWithoutDome()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    observatory.removeDevice(dome.generic);
    weather.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QVERIFY(!dome.parkSent());
}

void TestObservatory::testDomeButtons()
{
    FakeDome dome(&m_ClientManager, true);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(!observatory.setDome(dome.dome.get()));

    observatory.domePark->click();
    QVERIFY(dome.isOn("DOME_PARK", "PARK"));
    QVERIFY(!dome.isOn("DOME_PARK", "UNPARK"));
    observatory.domeUnpark->click();
    QVERIFY(!dome.isOn("DOME_PARK", "PARK"));
    QVERIFY(dome.isOn("DOME_PARK", "UNPARK"));

    observatory.shutterOpen->click();
    QVERIFY(dome.isOn("DOME_SHUTTER", "SHUTTER_OPEN"));
    QVERIFY(!dome.isOn("DOME_SHUTTER", "SHUTTER_CLOSE"));
    observatory.shutterClosed->click();
    QVERIFY(!dome.isOn("DOME_SHUTTER", "SHUTTER_OPEN"));
    QVERIFY(dome.isOn("DOME_SHUTTER", "SHUTTER_CLOSE"));
}

// A dome whose driver has no DOME_PARK cannot be parked from the panel
void TestObservatory::testDomeWithoutPark()
{
    FakeDome dome(&m_ClientManager, false, false, false, false);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(!dome.dome->canPark());

    QVERIFY(!observatory.domePark->isEnabled());
    QVERIFY(!observatory.domeUnpark->isEnabled());
}

// Once another dome is set, the panel follows that one only, and sends its commands to it
void TestObservatory::testDomeReplaced()
{
    FakeDome first(&m_ClientManager, false);
    FakeDome second(&m_ClientManager, false);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(first.dome.get()));
    QVERIFY(observatory.setDome(second.dome.get()));

    Q_EMIT second.dome->newParkStatus(ISD::PARK_UNPARKED);
    Q_EMIT second.dome->positionChanged(90);
    QSignalSpy logSpy(&observatory, &Ekos::Observatory::newLog);

    Q_EMIT first.dome->newParkStatus(ISD::PARK_PARKED);
    Q_EMIT first.dome->newStatus(ISD::Dome::DOME_PARKED);
    Q_EMIT first.dome->positionChanged(180);
    QCOMPARE(observatory.domePark->text(), QString("Park"));
    QVERIFY(observatory.domePark->isEnabled());
    QCOMPARE(observatory.domeAzimuthPosition->text(), QString("90.00"));
    QVERIFY(logSpy.isEmpty());

    observatory.domePark->click();
    QVERIFY(second.parkSent());
    QVERIFY(!first.parkSent());
}

// Setting no dome forgets the dome, as removing it does: its controls are off, and the weather no longer parks it
void TestObservatory::testDomeCleared()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    QVERIFY(observatory.setDome(nullptr));
    QVERIFY(!observatory.setDome(nullptr));
    QVERIFY(!observatory.domeBox->isEnabled());
    QVERIFY(!observatory.domePark->isEnabled());
    QVERIFY(!observatory.shutterBox->isVisible());

    weather.report(ISD::Weather::WEATHER_ALERT);
    QTest::qWait(SETTLE_MS);
    QCOMPARE(observatory.status(), ISD::Weather::WEATHER_ALERT);
    QVERIFY(!dome.parkSent());

    // The dome can be set again
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.domeBox->isEnabled());
    QVERIFY(observatory.domePark->isEnabled());
}

// A dome that already has a position, slaving, an open shutter and a failed park when it is set shows all of them
// at once, without waiting for the driver's next update
void TestObservatory::testDomeInitialState()
{
    FakeDome dome(&m_ClientManager, true, false, true);
    dome.base.getNumber("ABS_DOME_POSITION")[0].setValue(123.4);
    dome.setSwitch("DOME_AUTOSYNC", "DOME_AUTOSYNC_ENABLE", IPS_OK);
    dome.setSwitch("DOME_SHUTTER", "SHUTTER_OPEN", IPS_OK);
    // ISD::Dome learns the park status from the driver's updates only. A failed park is the one it can take in here:
    // the others also change the actions of the KStars main window.
    dome.setSwitch("DOME_PARK", "PARK", IPS_ALERT);
    dome.generic->updateProperty(dome.base.getSwitch("DOME_PARK"));
    QCOMPARE(dome.dome->parkStatus(), ISD::PARK_ERROR);

    Ekos::Observatory observatory;
    QVERIFY(!observatory.motionAbortButton->isEnabled());
    QSignalSpy logSpy(&observatory, &Ekos::Observatory::newLog);
    QVERIFY(observatory.setDome(dome.dome.get()));

    QCOMPARE(observatory.domeAzimuthPosition->text(), QString("123.40"));
    QVERIFY(observatory.slavingEnableButton->isChecked());
    QVERIFY(!observatory.slavingDisableButton->isChecked());
    QCOMPARE(observatory.shutterOpen->text(), QString("Opened"));
    QVERIFY(!observatory.shutterOpen->isEnabled());
    QVERIFY(observatory.shutterClosed->isEnabled());
    QVERIFY(observatory.motionAbortButton->isEnabled());

    QStringList logs;
    for (const auto &entry : logSpy)
        logs << entry.at(0).toString();
    QVERIFY2(logs.contains("Shutter is open."), qPrintable(logs.join(" | ")));
    QVERIFY2(logs.contains("Dome parking or unparking failed. See INDI log for details."), qPrintable(logs.join(" | ")));
}

void TestObservatory::testDomeDisconnects_data()
{
    QTest::addColumn<bool>("withShutter");
    QTest::addColumn<bool>("withPark");

    QTest::newRow("dome with shutter and park") << true << true;
    QTest::newRow("dome without shutter or park") << false << false;
}

// The dome controls are disabled while the dome is disconnected, and come back as setDome() left them once the dome
// is ready again. A driver defines its properties again only after it reports the connection, and ISD::Dome forgets
// that the dome can park when it disconnects, so until then the panel cannot know what the dome can do.
void TestObservatory::testDomeDisconnects()
{
    QFETCH(bool, withShutter);
    QFETCH(bool, withPark);

    FakeDome dome(&m_ClientManager, withShutter, false, false, withPark);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.domeBox->isEnabled());
    QVERIFY(!observatory.statusDefinitionBox->isHidden());
    QCOMPARE(!observatory.shutterBox->isHidden(), withShutter);
    QCOMPARE(observatory.domePark->isEnabled(), withPark);

    // The device cannot really connect without the KStars main window, so send its signals
    Q_EMIT dome.dome->Disconnected();
    QVERIFY(!observatory.domeBox->isEnabled());
    QVERIFY(observatory.statusDefinitionBox->isHidden());
    QVERIFY(observatory.shutterBox->isHidden());
    // Each is disabled itself, not only through the box it sits in
    QVERIFY(disabledItself(observatory.shutterBox));
    QVERIFY(disabledItself(observatory.domePark));
    QVERIFY(disabledItself(observatory.domeUnpark));
    QVERIFY(disabledItself(observatory.shutterOpen));
    QVERIFY(disabledItself(observatory.shutterClosed));

    Q_EMIT dome.dome->Connected();
    QVERIFY(!observatory.domeBox->isEnabled());
    Q_EMIT dome.dome->ready();
    QVERIFY(observatory.domeBox->isEnabled());
    QVERIFY(!observatory.statusDefinitionBox->isHidden());
    QCOMPARE(!observatory.shutterBox->isHidden(), withShutter);
    if (withShutter)
    {
        QVERIFY(observatory.shutterBox->isEnabled());
        QVERIFY(observatory.shutterOpen->isEnabled());
        QVERIFY(observatory.shutterClosed->isEnabled());
    }
    QCOMPARE(observatory.domePark->isEnabled(), withPark);
    QCOMPARE(observatory.domeUnpark->isEnabled(), withPark);
}

void TestObservatory::testDomeButtonsAfterReconnection_data()
{
    QTest::addColumn<int>("connections");

    QTest::newRow("set, not yet connected") << 0;
    QTest::newRow("connected") << 1;
    QTest::newRow("reconnected twice") << 3;
}

// Each click sends its command once, however often the dome has connected. A relative move sent twice turns the dome
// twice as far.
void TestObservatory::testDomeButtonsAfterReconnection()
{
    QFETCH(int, connections);

    ClientManager manager;
    RecordingServer server;
    QVERIFY(server.start(&manager));
    FakeDome dome(&manager, true, false, true);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));

    // The device cannot really connect without the KStars main window, so send its signals
    for (int i = 0; i < connections; i++)
    {
        if (i > 0)
            Q_EMIT dome.dome->Disconnected();
        Q_EMIT dome.dome->Connected();
        Q_EMIT dome.dome->ready();
    }
    server.commands();

    const QList<QPair<QAbstractButton *, QString>> buttons
    {
        {observatory.motionMoveAbsButton, "ABS_DOME_POSITION"},
        {observatory.motionMoveRelButton, "REL_DOME_POSITION"},
        {observatory.motionCWButton, "DOME_MOTION"},
        {observatory.motionCCWButton, "DOME_MOTION"},
        {observatory.motionAbortButton, "DOME_ABORT_MOTION"},
        {observatory.domePark, "DOME_PARK"},
        {observatory.domeUnpark, "DOME_PARK"},
        {observatory.shutterOpen, "DOME_SHUTTER"},
        {observatory.shutterClosed, "DOME_SHUTTER"},
        {observatory.slavingEnableButton, "DOME_AUTOSYNC"},
        {observatory.slavingDisableButton, "DOME_AUTOSYNC"},
    };
    for (const auto &button : buttons)
    {
        Q_EMIT button.first->clicked(false);
        const QMap<QString, int> expected{{button.second, 1}};
        QCOMPARE(server.commands(), expected);
    }

    manager.disconnectServer();
}

void TestObservatory::testParkStatus_data()
{
    QTest::addColumn<bool>("rolloffRoof");

    QTest::newRow("dome") << false;
    QTest::newRow("rolloff roof") << true;
}

// Only the action that makes sense for the park status is offered
void TestObservatory::testParkStatus()
{
    QFETCH(bool, rolloffRoof);

    FakeDome dome(&m_ClientManager, false, rolloffRoof);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QCOMPARE(dome.dome->isRolloffRoof(), rolloffRoof);

    Q_EMIT dome.dome->newParkStatus(ISD::PARK_PARKED);
    QVERIFY(!observatory.domePark->isEnabled());
    QVERIFY(observatory.domeUnpark->isEnabled());
    if (rolloffRoof)
        QCOMPARE(observatory.domeAzimuthPosition->text(), QString("Closed"));
    else
        QVERIFY(!observatory.motionMoveAbsButton->isEnabled());

    Q_EMIT dome.dome->newParkStatus(ISD::PARK_UNPARKED);
    QVERIFY(observatory.domePark->isEnabled());
    QVERIFY(!observatory.domeUnpark->isEnabled());
    if (rolloffRoof)
        QCOMPARE(observatory.domeAzimuthPosition->text(), QString("Open"));
    else
        QVERIFY(observatory.motionMoveAbsButton->isEnabled());
}

void TestObservatory::testDomeStatus_data()
{
    QTest::addColumn<bool>("rolloffRoof");
    QTest::addColumn<ISD::ParkStatus>("before");
    QTest::addColumn<ISD::ParkStatus>("parkStatus");
    QTest::addColumn<QList<ISD::Dome::Status>>("statuses");
    QTest::addColumn<QString>("checkedButton");
    QTest::addColumn<QString>("parkText");
    QTest::addColumn<bool>("parkEnabled");
    QTest::addColumn<QString>("unparkText");
    QTest::addColumn<bool>("unparkEnabled");
    QTest::addColumn<QString>("position");
    QTest::addColumn<bool>("canMove");
    QTest::addColumn<QString>("log");

    using S = ISD::Dome;
    const auto parked = ISD::PARK_PARKED, unparked = ISD::PARK_UNPARKED, none = ISD::PARK_UNKNOWN;

    // A roll-off roof opens and closes. "Unchanged" means the dome keeps showing its azimuth.
    // ISD::Dome reports a new park status just before the dome status that goes with it. A roof moved with DOME_MOTION
    // reports the dome status first and then parking or unparking, which the panel does not show.
    // canMove only applies to a dome.
    QTest::newRow("roof unparks") << true << parked << none << QList<S::Status> {S::DOME_UNPARKING}
                                  << "open" << "Park" << true << "Unparking" << false << "Opening"
                                  << true << "Rolloff roof is unparking...";
    QTest::newRow("roof is open") << true << parked << unparked << QList<S::Status> {S::DOME_UNPARKING, S::DOME_IDLE}
                                  << "" << "Park" << true << "Unparked" << false << "Open" << true << "Rolloff roof is idle.";
    QTest::newRow("roof parks") << true << unparked << none << QList<S::Status> {S::DOME_PARKING}
                                << "close" << "Parking" << false << "Unpark" << true << "Closing"
                                << true << "Rolloff roof is parking...";
    QTest::newRow("roof is closed") << true << unparked << parked << QList<S::Status> {S::DOME_PARKING, S::DOME_PARKED}
                                    << "" << "Parked" << false << "Unpark" << true << "Closed"
                                    << true << "Rolloff roof is parked.";
    QTest::newRow("roof opened with Open") << true << parked << none << QList<S::Status> {S::DOME_MOVING_CW}
                                           << "open" << "Park" << true << "Unparking" << false << "Opening"
                                           << true << "Rolloff roof opening...";
    QTest::newRow("roof closed with Close") << true << unparked << none << QList<S::Status> {S::DOME_MOVING_CCW}
                                            << "close" << "Parking" << false << "Unpark" << true << "Closing"
                                            << true << "Rolloff roof is closing...";
    QTest::newRow("roof error") << true << unparked << none << QList<S::Status> {S::DOME_ERROR}
                                << "" << "Park" << true << "Unparked" << false << "Open"
                                << true << "Rolloff roof error. See INDI log for details.";

    // A dome turns, and parks at its park position
    QTest::newRow("dome turns clockwise") << false << unparked << none << QList<S::Status> {S::DOME_MOVING_CW}
                                          << "open" << "Park" << true << "Unparked" << false << "unchanged"
                                          << true << "Dome is moving clockwise...";
    QTest::newRow("dome turns counter clockwise") << false << unparked << none << QList<S::Status> {S::DOME_MOVING_CCW}
            << "close" << "Park" << true << "Unparked" << false << "unchanged"
            << true << "Dome is moving counter clockwise...";
    QTest::newRow("dome parks") << false << unparked << none << QList<S::Status> {S::DOME_PARKING}
                                << "skip" << "Parking" << false << "Unpark" << true << "unchanged" << false << "Dome is parking...";
    QTest::newRow("dome unparks") << false << parked << none << QList<S::Status> {S::DOME_UNPARKING}
                                  << "skip" << "Park" << true << "Unparking" << false << "unchanged" << false << "Dome is unparking...";
    QTest::newRow("dome is parked") << false << unparked << parked << QList<S::Status> {S::DOME_PARKING, S::DOME_PARKED}
                                    << "" << "Parked" << false << "Unpark" << true << "unchanged" << false << "Dome is parked.";
    QTest::newRow("dome is unparked") << false << parked << unparked << QList<S::Status> {S::DOME_UNPARKING, S::DOME_IDLE}
                                      << "" << "Park" << true << "Unparked" << false << "unchanged" << true << "Dome is idle.";
    // DOME_MOTION going back to OK after a turn makes ISD::Dome report tracking
    QTest::newRow("dome stops turning") << false << unparked << none << QList<S::Status> {S::DOME_MOVING_CW, S::DOME_TRACKING}
                                        << "" << "Park" << true << "Unparked" << false << "unchanged"
                                        << true << "Dome is tracking.";
    QTest::newRow("dome error") << false << unparked << none << QList<S::Status> {S::DOME_MOVING_CW, S::DOME_ERROR}
                                << "" << "Park" << true << "Unparked" << false << "unchanged"
                                << true << "Dome error. See INDI log for details.";
}

// The panel shows what the roof or dome is doing, and offers the actions that make sense
void TestObservatory::testDomeStatus()
{
    QFETCH(bool, rolloffRoof);
    QFETCH(ISD::ParkStatus, before);
    QFETCH(ISD::ParkStatus, parkStatus);
    QFETCH(QList<ISD::Dome::Status>, statuses);
    QFETCH(QString, checkedButton);
    QFETCH(QString, parkText);
    QFETCH(bool, parkEnabled);
    QFETCH(QString, unparkText);
    QFETCH(bool, unparkEnabled);
    QFETCH(QString, position);
    QFETCH(bool, canMove);
    QFETCH(QString, log);

    // Only a dome can turn and so has relative motion, which makes it no roll-off roof
    FakeDome dome(&m_ClientManager, false, rolloffRoof, !rolloffRoof);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QCOMPARE(dome.dome->isRolloffRoof(), rolloffRoof);
    // The roof's motion buttons open and close it
    if (rolloffRoof)
    {
        QCOMPARE(observatory.motionCWButton->text(), QString("Open"));
        QCOMPARE(observatory.motionCCWButton->text(), QString("Close"));
    }

    Q_EMIT dome.dome->newParkStatus(before);
    const QString azimuth = observatory.domeAzimuthPosition->text();
    QSignalSpy logSpy(&observatory, &Ekos::Observatory::newLog);

    for (int i = 0; i < statuses.size(); i++)
    {
        if (i == statuses.size() - 1 && parkStatus != ISD::PARK_UNKNOWN)
            Q_EMIT dome.dome->newParkStatus(parkStatus);
        Q_EMIT dome.dome->newStatus(statuses.at(i));
    }

    if (checkedButton != "skip")
    {
        QCOMPARE(observatory.motionCWButton->isChecked(), checkedButton == "open");
        QCOMPARE(observatory.motionCCWButton->isChecked(), checkedButton == "close");
    }
    QCOMPARE(observatory.domePark->text(), parkText);
    QCOMPARE(observatory.domePark->isEnabled(), parkEnabled);
    QCOMPARE(observatory.domeUnpark->text(), unparkText);
    QCOMPARE(observatory.domeUnpark->isEnabled(), unparkEnabled);
    QCOMPARE(observatory.domeAzimuthPosition->text(), position == "unchanged" ? azimuth : position);
    // A dome cannot be moved while it parks, unparks or is parked
    if (!rolloffRoof)
    {
        QCOMPARE(observatory.motionMoveRelButton->isEnabled(), canMove);
        QCOMPARE(observatory.motionMoveAbsButton->isEnabled(), canMove);
    }
    QVERIFY(!logSpy.isEmpty());
    QCOMPARE(logSpy.last().at(0).toString(), log);
}

void TestObservatory::testTurnAfterTurn_data()
{
    QTest::addColumn<bool>("rolloffRoof");
    QTest::addColumn<ISD::ParkStatus>("before");

    QTest::newRow("dome") << false << ISD::PARK_UNPARKED;
    QTest::newRow("roof") << true << ISD::PARK_PARKED;
}

// Once a turn clockwise, or a roof's opening, has ended, one click on the other button starts the motion back
void TestObservatory::testTurnAfterTurn()
{
    QFETCH(bool, rolloffRoof);
    QFETCH(ISD::ParkStatus, before);

    FakeDome dome(&m_ClientManager, false, rolloffRoof, !rolloffRoof);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    Q_EMIT dome.dome->newParkStatus(before);

    Q_EMIT dome.dome->newStatus(ISD::Dome::DOME_MOVING_CW);
    Q_EMIT dome.dome->newStatus(ISD::Dome::DOME_TRACKING);
    QVERIFY(!observatory.motionCWButton->isChecked());
    QVERIFY(!observatory.motionCCWButton->isChecked());
    QVERIFY(observatory.motionCCWButton->isEnabled());

    observatory.motionCCWButton->click();
    QVERIFY(dome.isOn("DOME_MOTION", "DOME_CCW"));
}

void TestObservatory::testParkError_data()
{
    QTest::addColumn<bool>("rolloffRoof");
    QTest::addColumn<bool>("parking");
    QTest::addColumn<QString>("log");

    QTest::newRow("dome parking fails") << false << true << "Dome parking or unparking failed. See INDI log for details.";
    QTest::newRow("dome unparking fails") << false << false << "Dome parking or unparking failed. See INDI log for details.";
    QTest::newRow("roof parking fails") << true << true
                                        << "Rolloff roof parking or unparking failed. See INDI log for details.";
    QTest::newRow("roof unparking fails") << true << false
                                          << "Rolloff roof parking or unparking failed. See INDI log for details.";
}

// After a failed park or unpark both can be tried again. ISD::Dome reports the failure as a park error only.
void TestObservatory::testParkError()
{
    QFETCH(bool, rolloffRoof);
    QFETCH(bool, parking);
    QFETCH(QString, log);

    FakeDome dome(&m_ClientManager, false, rolloffRoof, !rolloffRoof);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    Q_EMIT dome.dome->newParkStatus(parking ? ISD::PARK_UNPARKED : ISD::PARK_PARKED);
    const QString azimuth = observatory.domeAzimuthPosition->text();

    Q_EMIT dome.dome->newParkStatus(parking ? ISD::PARK_PARKING : ISD::PARK_UNPARKING);
    Q_EMIT dome.dome->newStatus(parking ? ISD::Dome::DOME_PARKING : ISD::Dome::DOME_UNPARKING);
    QSignalSpy logSpy(&observatory, &Ekos::Observatory::newLog);
    Q_EMIT dome.dome->newParkStatus(ISD::PARK_ERROR);

    QCOMPARE(observatory.domePark->text(), QString("Park"));
    QVERIFY(observatory.domePark->isEnabled());
    QCOMPARE(observatory.domeUnpark->text(), QString("Unpark"));
    QVERIFY(observatory.domeUnpark->isEnabled());
    QVERIFY(!observatory.motionCWButton->isChecked());
    QVERIFY(!observatory.motionCCWButton->isChecked());
    // A roof may have stopped part-way
    if (rolloffRoof)
        QCOMPARE(observatory.domeAzimuthPosition->text(), QString("Unknown"));
    else
    {
        QCOMPARE(observatory.domeAzimuthPosition->text(), azimuth);
        QVERIFY(observatory.motionMoveRelButton->isEnabled());
        QVERIFY(observatory.motionMoveAbsButton->isEnabled());
    }
    QVERIFY(!logSpy.isEmpty());
    QCOMPARE(logSpy.last().at(0).toString(), log);

    // The same action can be sent again
    (parking ? observatory.domePark : observatory.domeUnpark)->click();
    QVERIFY(dome.isOn("DOME_PARK", parking ? "PARK" : "UNPARK"));
}

void TestObservatory::testShutterStatus_data()
{
    QTest::addColumn<QList<ISD::Dome::ShutterStatus>>("statuses");
    QTest::addColumn<QString>("openText");
    QTest::addColumn<bool>("openEnabled");
    QTest::addColumn<QString>("closeText");
    QTest::addColumn<bool>("closeEnabled");
    QTest::addColumn<QString>("log");

    using S = ISD::Dome;
    QTest::newRow("opening") << QList<S::ShutterStatus> {S::SHUTTER_OPENING}
                             << "Opening" << false << "Close" << true << "Shutter is opening...";
    QTest::newRow("open") << QList<S::ShutterStatus> {S::SHUTTER_OPENING, S::SHUTTER_OPEN}
                          << "Opened" << false << "Close" << true << "Shutter is open.";
    QTest::newRow("closing") << QList<S::ShutterStatus> {S::SHUTTER_OPEN, S::SHUTTER_CLOSING}
                             << "Open" << true << "Closing" << false << "Shutter is closing...";
    QTest::newRow("closed") << QList<S::ShutterStatus> {S::SHUTTER_CLOSING, S::SHUTTER_CLOSED}
                            << "Open" << true << "Closed" << false << "Shutter is closed.";
    // On an alert ISD::Dome reports an error, and then the state the shutter was in before it moved
    QTest::newRow("opening fails") << QList<S::ShutterStatus> {S::SHUTTER_OPENING, S::SHUTTER_ERROR, S::SHUTTER_CLOSED}
                                   << "Open" << true << "Closed" << false << "Shutter is closed.";
    QTest::newRow("closing fails") << QList<S::ShutterStatus> {S::SHUTTER_CLOSING, S::SHUTTER_ERROR, S::SHUTTER_OPEN}
                                   << "Opened" << false << "Close" << true << "Shutter is open.";
}

// The opening and closing of a dome is that of its shutter, shown on the shutter buttons. The dome's position keeps
// showing its azimuth.
void TestObservatory::testShutterStatus()
{
    QFETCH(QList<ISD::Dome::ShutterStatus>, statuses);
    QFETCH(QString, openText);
    QFETCH(bool, openEnabled);
    QFETCH(QString, closeText);
    QFETCH(bool, closeEnabled);
    QFETCH(QString, log);

    FakeDome dome(&m_ClientManager, true);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(!dome.dome->isRolloffRoof());
    QVERIFY(!observatory.shutterBox->isHidden());
    const QString azimuth = observatory.domeAzimuthPosition->text();
    QSignalSpy logSpy(&observatory, &Ekos::Observatory::newLog);

    for (const auto status : statuses)
        Q_EMIT dome.dome->newShutterStatus(status);

    QCOMPARE(observatory.shutterOpen->text(), openText);
    QCOMPARE(observatory.shutterOpen->isEnabled(), openEnabled);
    QCOMPARE(observatory.shutterClosed->text(), closeText);
    QCOMPARE(observatory.shutterClosed->isEnabled(), closeEnabled);
    QCOMPARE(observatory.domeAzimuthPosition->text(), azimuth);
    QVERIFY(!logSpy.isEmpty());
    QCOMPARE(logSpy.last().at(0).toString(), log);
}

void TestObservatory::testSlaving()
{
    FakeDome dome(&m_ClientManager, false);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));

    observatory.slavingEnableButton->click();
    QVERIFY(dome.dome->isAutoSync());
    QVERIFY(observatory.slavingEnableButton->isChecked());
    observatory.slavingDisableButton->click();
    QVERIFY(!dome.dome->isAutoSync());
    QVERIFY(!observatory.slavingEnableButton->isChecked());
}

void TestObservatory::testStatusControlSettings_data()
{
    QTest::addColumn<QString>("box");

    QTest::newRow("dome") << "dome";
    QTest::newRow("shutter") << "shutter";
    QTest::newRow("weather") << "weather";
}

// Each box of the observatory status is saved on its own
void TestObservatory::testStatusControlSettings()
{
    QFETCH(QString, box);

    Options::setObservatoryStatusUseDome(false);
    Options::setObservatoryStatusUseShutter(false);
    Options::setObservatoryStatusUseWeather(false);

    FakeDome dome(&m_ClientManager, true);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));

    QCheckBox *checkBox = (box == "dome") ? observatory.useDomeCB :
                          (box == "shutter") ? observatory.useShutterCB : observatory.useWeatherCB;
    QVERIFY(checkBox->isEnabled());

    const QList<bool> clicks {true, false};
    for (const bool checked : clicks)
    {
        checkBox->click();
        QCOMPARE(checkBox->isChecked(), checked);
        QCOMPARE(Options::observatoryStatusUseDome(), box == "dome" && checked);
        QCOMPARE(Options::observatoryStatusUseShutter(), box == "shutter" && checked);
        QCOMPARE(Options::observatoryStatusUseWeather(), box == "weather" && checked);
        QCOMPARE(observatory.statusControl().useDome, box == "dome" && checked);
        QCOMPARE(observatory.statusControl().useShutter, box == "shutter" && checked);
        QCOMPARE(observatory.statusControl().useWeather, box == "weather" && checked);
    }
}

// Switching the warning actions off stops their countdown, and switching them on during a warning starts it
void TestObservatory::testWarningActionsBox()
{
    Options::setWeatherWarningDelay(1);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    QVERIFY(observatory.weatherWarningBox->isChecked());

    // Without a warning, the setting changes and nothing else happens. The box is disabled while the dome is not
    // connected, so send the signal of a click.
    Q_EMIT observatory.weatherWarningBox->clicked(false);
    QVERIFY(!Options::warningActionsActive());
    Q_EMIT observatory.weatherWarningBox->clicked(true);
    QVERIFY(Options::warningActionsActive());
    QTest::qWait(1500);
    QVERIFY(!dome.parkSent());

    weather.report(ISD::Weather::WEATHER_WARNING);
    Q_EMIT observatory.weatherWarningBox->clicked(false);
    QVERIFY(!Options::warningActionsActive());
    QTest::qWait(1500);
    QVERIFY(!dome.parkSent());
    QVERIFY(!dome.closeShutterSent());

    Q_EMIT observatory.weatherWarningBox->clicked(true);
    QVERIFY(Options::warningActionsActive());
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 5000);
    QVERIFY(dome.closeShutterSent());
}

// The sensor graphs scale to their values if the box is checked, and the box shows the saved setting
void TestObservatory::testAutoScaleSetting()
{
    const QList<bool> settings {true, false};
    for (const bool saved : settings)
    {
        Options::setWeatherAutoScaleValues(saved);

        FakeWeather weather("Weather A", &m_ClientManager);
        Ekos::Observatory observatory;
        QVERIFY(observatory.addWeatherSource(weather.weather.get()));
        QCOMPARE(observatory.autoscaleValuesCB->isChecked(), saved);

        observatory.autoscaleValuesCB->click();
        QCOMPARE(observatory.autoscaleValuesCB->isChecked(), !saved);
        QCOMPARE(Options::weatherAutoScaleValues(), !saved);
    }
}

// The Clear button of the Ekos log empties the observatory's log
void TestObservatory::testClearLog()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    weather.report(ISD::Weather::WEATHER_WARNING);
    QVERIFY(!observatory.logText().isEmpty());
    QVERIFY(observatory.getLogText().contains("Weather Warning"));

    QSignalSpy logSpy(&observatory, &Ekos::Observatory::newLog);
    observatory.clearLog();
    QVERIFY(observatory.logText().isEmpty());
    QVERIFY(observatory.getLogText().isEmpty());
    QCOMPARE(logSpy.count(), 1);
    QCOMPARE(logSpy.at(0).at(0).toString(), QString());
}

// Stopping the scheduler on a warning or an alert is not implemented, so its boxes are not shown
void TestObservatory::testStopSchedulerHidden()
{
    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.weatherWarningSchedulerCB->isHidden());
    QVERIFY(observatory.weatherAlertSchedulerCB->isHidden());

    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));
    QVERIFY(observatory.weatherWarningSchedulerCB->isHidden());
    QVERIFY(observatory.weatherAlertSchedulerCB->isHidden());
}

// Each sensor gets a name button and a value box, which follows its readings
void TestObservatory::testSensorReadings()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE, WIND});
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.reportValues({12.345, 3});
    QVERIFY(sensorButton(observatory, TEMPERATURE) != nullptr);
    QVERIFY(sensorButton(observatory, WIND) != nullptr);
    QCOMPARE(sensorValue(observatory, TEMPERATURE), QString("12.35"));
    QCOMPARE(sensorValue(observatory, WIND), QString("3.00"));

    weather.reportValues({-1.5, 20});
    QCOMPARE(observatory.sensorData->findChildren<QPushButton *>().size(), 2);
    QCOMPARE(sensorValue(observatory, TEMPERATURE), QString("-1.50"));
    QCOMPARE(sensorValue(observatory, WIND), QString("20.00"));
}

// Before any sensor is clicked, the graph shows the first sensor that has a unit
void TestObservatory::testFirstSensorShown()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({"Forecast", TEMPERATURE, WIND});
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.reportValues({0, 12, 3});
    weather.reportValues({0, 13, 4});
    QVERIFY(sensorButton(observatory, TEMPERATURE) != nullptr);
    QVERIFY(sensorButton(observatory, TEMPERATURE)->isChecked());
    QCOMPARE(graphValues(observatory), QList<double>({12, 13}));
}

// The graph shows the readings of the sensor clicked, including those from before the click
void TestObservatory::testSelectSensor()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE, WIND});
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.reportValues({12, 3});
    weather.reportValues({13, 4});
    sensorButton(observatory, WIND)->click();
    QVERIFY(sensorButton(observatory, WIND)->isChecked());
    QCOMPARE(graphValues(observatory), QList<double>({3, 4}));

    weather.reportValues({14, 5});
    QCOMPARE(graphValues(observatory), QList<double>({3, 4, 5}));

    sensorButton(observatory, TEMPERATURE)->click();
    QVERIFY(sensorButton(observatory, TEMPERATURE)->isChecked());
    QVERIFY(!sensorButton(observatory, WIND)->isChecked());
    QCOMPARE(graphValues(observatory), QList<double>({12, 13, 14}));
}

void TestObservatory::testGraphScaling_data()
{
    QTest::addColumn<bool>("autoScale");
    QTest::addColumn<QList<double>>("values");
    QTest::addColumn<double>("lower");
    QTest::addColumn<double>("upper");

    // Without auto-scaling the graph keeps 0 in view, unless the values are on both sides of it
    QTest::newRow("above 0") << false << QList<double> {10, 12} << 0.0 << 12.0;
    QTest::newRow("below 0") << false << QList<double> {-12, -10} << -12.0 << 0.0;
    QTest::newRow("both sides of 0") << false << QList<double> {-2, 5} << -2.0 << 5.0;
    QTest::newRow("auto-scaled") << true << QList<double> {10, 12} << 10.0 << 12.0;
}

void TestObservatory::testGraphScaling()
{
    QFETCH(bool, autoScale);
    QFETCH(QList<double>, values);
    QFETCH(double, lower);
    QFETCH(double, upper);

    Options::setWeatherAutoScaleValues(autoScale);
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE});
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.reportValues({values.first()});
    sensorButton(observatory, TEMPERATURE)->click();
    for (int i = 1; i < values.size(); i++)
        weather.reportValues({values.at(i)});

    QCOMPARE(graphValues(observatory), values);
    QCOMPARE(observatory.sensorGraphs->yAxis->range().lower, lower);
    QCOMPARE(observatory.sensorGraphs->yAxis->range().upper, upper);
}

// A sensor whose readings cross 0 while another one is shown keeps both sides of 0 in view once it is shown
void TestObservatory::testGraphScalingOfHiddenSensor()
{
    Options::setWeatherAutoScaleValues(false);
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE, WIND});
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.reportValues({12, 5});
    sensorButton(observatory, TEMPERATURE)->click();
    weather.reportValues({13, -3});
    sensorButton(observatory, WIND)->click();

    QCOMPARE(graphValues(observatory), QList<double>({5, -3}));
    QCOMPARE(observatory.sensorGraphs->yAxis->range().lower, -3.0);
    QCOMPARE(observatory.sensorGraphs->yAxis->range().upper, 5.0);
}

// Clearing the history keeps the last reading of each sensor
void TestObservatory::testClearHistory()
{
    FakeWeather weather("Weather A", &m_ClientManager);
    weather.addSensors({TEMPERATURE, WIND});
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.reportValues({12, 3});
    weather.reportValues({13, 4});
    weather.reportValues({14, 5});
    sensorButton(observatory, TEMPERATURE)->click();
    QCOMPARE(graphValues(observatory), QList<double>({12, 13, 14}));

    QVERIFY(observatory.clearGraphHistory->isEnabled());
    observatory.clearGraphHistory->click();
    QCOMPARE(graphValues(observatory), QList<double>({14}));
    sensorButton(observatory, WIND)->click();
    QCOMPARE(graphValues(observatory), QList<double>({5}));

    weather.reportValues({15, 6});
    QCOMPARE(graphValues(observatory), QList<double>({5, 6}));
    QCOMPARE(sensorValue(observatory, WIND), QString("6.00"));
}

// Another weather source replaces the readings and the graph of the one before
void TestObservatory::testSensorsOfNewSource()
{
    FakeWeather first("Weather A", &m_ClientManager);
    first.addSensors({TEMPERATURE, WIND});
    FakeWeather second("Weather B", &m_ClientManager);
    second.addSensors({TEMPERATURE});
    Ekos::Observatory observatory;
    QVERIFY(observatory.addWeatherSource(first.weather.get()));
    QVERIFY(observatory.addWeatherSource(second.weather.get()));
    QCOMPARE(observatory.weatherSourceCombo->currentText(), QString("Weather A"));

    first.reportValues({12, 3});
    first.reportValues({13, 4});
    sensorButton(observatory, TEMPERATURE)->click();
    QCOMPARE(graphValues(observatory), QList<double>({12, 13}));

    observatory.weatherSourceCombo->setCurrentText("Weather B");
    // The old widgets are deleted later
    QTest::qWait(SETTLE_MS);
    QVERIFY(sensorButton(observatory, WIND) == nullptr);
    QVERIFY(sensorButton(observatory, TEMPERATURE) == nullptr);
    QVERIFY(observatory.sensorData->findChildren<QLineEdit *>().isEmpty());

    // Readings of the source no longer in use do not show
    first.reportValues({20, 9});
    QVERIFY(sensorButton(observatory, WIND) == nullptr);

    second.reportValues({-5});
    QVERIFY(sensorButton(observatory, TEMPERATURE) != nullptr);
    QCOMPARE(sensorValue(observatory, TEMPERATURE), QString("-5.00"));
    QCOMPARE(observatory.sensorData->findChildren<QLineEdit *>().size(), 1);
    // The new source's sensors start with an empty history, and the first one with a unit is shown
    QVERIFY(sensorButton(observatory, TEMPERATURE)->isChecked());
    QCOMPARE(graphValues(observatory), QList<double>({-5}));
    sensorButton(observatory, TEMPERATURE)->click();
    QCOMPARE(graphValues(observatory), QList<double>({-5}));
}

QTEST_MAIN(TestObservatory)

#include "test_observatory.moc"
