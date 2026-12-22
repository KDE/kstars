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

#include <QElapsedTimer>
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

    INDI::ParentDevice base;
    QSharedPointer<ISD::GenericDevice> generic;
};

struct FakeDome : FakeDevice
{
    FakeDome(ClientManager *manager, bool withShutter, bool rolloffRoof = false, bool withMotion = false)
        : FakeDevice("Fake Dome", manager)
    {
        addSwitch("DOME_PARK", "PARK", "UNPARK");
        if (withMotion)
        {
            addSwitch("DOME_MOTION", "DOME_CW", "DOME_CCW");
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
        void testDelayChangedDuringCountdown();

        void testSecondWeatherSource();
        void testDefaultWeatherSource();
        void testRemoveActiveWeatherSource();
        void testRemoveWeatherSource_data();
        void testRemoveWeatherSource();
        void testStatusReadBeforeUpdate();
        void testWeatherReconnects_data();
        void testWeatherReconnects();

        void testWeatherBeforeDome();
        void testAlertWithoutDome();

        void testDomeButtons();
        void testDomeButtonsAfterReconnection_data();
        void testDomeButtonsAfterReconnection();
        void testParkStatus_data();
        void testParkStatus();
        void testSlaving();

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

// A delay that is changed during a countdown must apply to the next alert at the latest
void TestObservatory::testDelayChangedDuringCountdown()
{
    Options::setWeatherAlertDelay(600);

    FakeDome dome(&m_ClientManager, true);
    FakeWeather weather("Weather A", &m_ClientManager);
    Ekos::Observatory observatory;
    QVERIFY(observatory.setDome(dome.dome.get()));
    QVERIFY(observatory.addWeatherSource(weather.weather.get()));

    weather.report(ISD::Weather::WEATHER_ALERT);
    observatory.weatherAlertDelaySB->setValue(0);
    QCOMPARE(Options::weatherAlertDelay(), 0U);
    weather.report(ISD::Weather::WEATHER_OK);
    QVERIFY(!dome.parkSent());

    weather.report(ISD::Weather::WEATHER_ALERT);
    QTRY_VERIFY_WITH_TIMEOUT(dome.parkSent(), 2000);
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

QTEST_MAIN(TestObservatory)

#include "test_observatory.moc"
