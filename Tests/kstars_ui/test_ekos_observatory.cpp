/*  KStars observatory tests with the INDI simulators
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

// These tests start Ekos with the dome and weather simulators and check that the
// observatory module reacts to the weather. The logic is covered in detail by
// Tests/ekos/observatory, with fake devices that cannot connect or disconnect.
// Each test must run in a process of its own. CMake registers one test per function for this.

#include "../testhelpers.h"
#include "test_ekos_observatory.h"

#if defined(HAVE_INDI)

#include "kstars_ui_tests.h"
#include "test_ekos.h"
#include "test_ekos_helper.h"
#include "test_ekos_simulator.h"
#include "ekos/observatory/observatory.h"
#include "indi/indilistener.h"
#include "Options.h"

#include <QDBusInterface>
#include <QSignalSpy>

#include <cmath>

namespace
{
const QString domeName = "Dome Simulator";
const QString weatherName = "Weather Simulator";

QSharedPointer<ISD::GenericDevice> findDevice(const QString &name)
{
    QSharedPointer<ISD::GenericDevice> device;
    INDIListener::findDevice(name, device);
    return device;
}

// The switch is on and the driver has finished the operation
bool switchDone(const char *property, const char *element)
{
    auto device = findDevice(domeName);
    if (device.isNull())
        return false;
    auto prop = device->getProperty(property);
    if (!prop.isValid() || prop.getType() != INDI_SWITCH || prop.getState() == IPS_BUSY || prop.getState() == IPS_ALERT)
        return false;
    auto widget = prop.getSwitch()->findWidgetByName(element);
    return widget != nullptr && widget->getState() == ISS_ON;
}

bool setWeather(bool alert)
{
    const QString control = QString("%1.WEATHER_CONTROL.Weather=%2").arg(weatherName).arg(alert ? 1 : 0);
    const QString refresh = QString("%1.WEATHER_REFRESH.REFRESH=On").arg(weatherName);
    return QProcess::execute("indi_setprop", {"-n", control}) == 0
           && QProcess::execute("indi_setprop", {"-s", refresh}) == 0;
}

Ekos::Observatory *observatory()
{
    return Ekos::Manager::Instance()->findChild<Ekos::Observatory *>();
}

// The dome azimuth, once the simulator has stopped moving; -1 while it moves or is unknown
double settledDomeAzimuth()
{
    auto device = findDevice(domeName);
    if (device.isNull())
        return -1;
    auto prop = device->getProperty("ABS_DOME_POSITION");
    if (!prop.isValid() || prop.getType() != INDI_NUMBER || prop.getState() == IPS_BUSY)
        return -1;
    return prop.getNumber()->at(0)->getValue();
}

// The angle the dome turned by, between -180 and 180 degrees
double turned(double from, double to)
{
    return std::fmod(to - from + 540.0, 360.0) - 180.0;
}
}

// There is no mount in the profile, so KTRY_EKOS_START_PROFILE (which waits for the mount module) is not used.
#define KTRY_START_OBSERVATORY_PROFILE(profile) do { \
    TestEkosHelper helper; \
    helper.m_CCDDevice = "CCD Simulator"; \
    helper.m_DomeDevice = domeName; \
    helper.m_ExtraDevices = QStringList() << weatherName; \
    QVERIFY(helper.setupEkosProfile(profile, false)); \
    KTRY_EKOS_SELECT_PROFILE(profile); \
    KTRY_EKOS_CLICK(processINDIB); \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->indiStatus() == Ekos::Success, 30000); \
    QTRY_VERIFY_WITH_TIMEOUT(observatory() != nullptr, 30000); \
    QVERIFY(setWeather(false)); \
    QTRY_VERIFY_WITH_TIMEOUT(observatory()->status() == ISD::Weather::WEATHER_OK, 30000); } while(false)

// The buttons are disabled if the simulator is unparked or open already
#define KTRY_OPEN_OBSERVATORY() do { \
    QTRY_VERIFY_WITH_TIMEOUT(observatory()->domeBox->isEnabled(), 10000); \
    observatory()->domeUnpark->click(); \
    QTRY_VERIFY_WITH_TIMEOUT(switchDone("DOME_PARK", "UNPARK"), 60000); \
    observatory()->shutterOpen->click(); \
    QTRY_VERIFY_WITH_TIMEOUT(switchDone("DOME_SHUTTER", "SHUTTER_OPEN"), 60000); } while(false)

#define KTRY_ALERT_CLOSES_OBSERVATORY() do { \
    QVERIFY(setWeather(true)); \
    QTRY_COMPARE_WITH_TIMEOUT(observatory()->status(), ISD::Weather::WEATHER_ALERT, 20000); \
    QTRY_VERIFY_WITH_TIMEOUT(switchDone("DOME_SHUTTER", "SHUTTER_CLOSE"), 60000); \
    QTRY_VERIFY_WITH_TIMEOUT(switchDone("DOME_PARK", "PARK"), 60000); } while(false)

TestEkosObservatory::TestEkosObservatory(QObject *parent) : QObject(parent)
{
}

void TestEkosObservatory::init()
{
    Options::setDefaultObservatoryWeatherSource(QString());
    Options::setWarningActionsActive(false);
    Options::setAlertActionsActive(true);
    Options::setWeatherAlertCloseDome(true);
    Options::setWeatherAlertCloseShutter(true);
    Options::setWeatherAlertDelay(1);
}

void TestEkosObservatory::testWeatherAlertSimulator()
{
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    KTRY_START_OBSERVATORY_PROFILE("Simulators+Observatory");
    KTRY_OPEN_OBSERVATORY();

    KTRY_ALERT_CLOSES_OBSERVATORY();

    // The module's D-Bus interface, which the scheduler reads as it does here, reports the same
    QDBusInterface dbus("org.kde.kstars", "/KStars/Ekos/Observatory", "org.kde.kstars.Ekos.Observatory",
                        QDBusConnection::sessionBus());
    QVERIFY(dbus.isValid());
    QCOMPARE(dbus.property("status").toInt(), static_cast<int>(ISD::Weather::WEATHER_ALERT));
    QVERIFY(dbus.property("logText").toStringList().join("\n").contains("Weather Alert"));
    QSignalSpy dbusStatus(&dbus, SIGNAL(newStatus(ISD::Weather::Status)));
    QVERIFY(dbusStatus.isValid());

    // Better weather does not open the observatory
    QVERIFY(setWeather(false));
    QTRY_COMPARE_WITH_TIMEOUT(observatory()->status(), ISD::Weather::WEATHER_OK, 20000);
    QTRY_COMPARE_WITH_TIMEOUT(dbusStatus.count(), 1, 5000);
    QCOMPARE(dbusStatus.first().first().value<ISD::Weather::Status>(), ISD::Weather::WEATHER_OK);
    QCOMPARE(dbus.property("status").toInt(), static_cast<int>(ISD::Weather::WEATHER_OK));
    QTest::qWait(3000);
    QVERIFY(switchDone("DOME_SHUTTER", "SHUTTER_CLOSE"));
    QVERIFY(switchDone("DOME_PARK", "PARK"));

    KTRY_EKOS_STOP_SIMULATORS();
    KTRY_CLOSE_EKOS();
}

void TestEkosObservatory::testReconnectSimulator()
{
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    KTRY_START_OBSERVATORY_PROFILE("Simulators+Observatory");
    KTRY_OPEN_OBSERVATORY();
    QVERIFY(observatory()->weatherBox->isEnabled());
    QVERIFY(observatory()->weatherActionsBox->isEnabled());

    for (const QString &name :
            {
                domeName, weatherName
            })
    {
        auto device = findDevice(name);
        QVERIFY(!device.isNull());
        device->Disconnect();
        QTRY_VERIFY_WITH_TIMEOUT(!device->isConnected(), 10000);
    }
    QTRY_VERIFY_WITH_TIMEOUT(!observatory()->domeBox->isEnabled(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!observatory()->weatherBox->isEnabled(), 10000);

    for (const QString &name :
            {
                domeName, weatherName
            })
    {
        auto device = findDevice(name);
        QVERIFY(!device.isNull());
        device->Connect();
        QTRY_VERIFY_WITH_TIMEOUT(device->isConnected(), 10000);
    }
    QTRY_VERIFY_WITH_TIMEOUT(observatory()->domeBox->isEnabled(), 10000);
    // The Dome Simulator has a shutter, and Park, Unpark and the shutter buttons show its state again
    QVERIFY(!observatory()->shutterBox->isHidden());
    QVERIFY(observatory()->shutterBox->isEnabled());
    QVERIFY(!observatory()->shutterOpen->isEnabled());
    QVERIFY(observatory()->shutterClosed->isEnabled());
    QVERIFY(!observatory()->domeUnpark->isEnabled());
    QVERIFY(observatory()->domePark->isEnabled());
    QTRY_COMPARE_WITH_TIMEOUT(observatory()->status(), ISD::Weather::WEATHER_OK, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(observatory()->weatherBox->isEnabled(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(observatory()->weatherActionsBox->isEnabled(), 10000);

    KTRY_ALERT_CLOSES_OBSERVATORY();

    KTRY_EKOS_STOP_SIMULATORS();
    KTRY_CLOSE_EKOS();
}

void TestEkosObservatory::testRelativeMoveSimulator()
{
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    KTRY_START_OBSERVATORY_PROFILE("Simulators+Observatory");
    KTRY_OPEN_OBSERVATORY();

    auto dome = findDevice(domeName);
    QVERIFY(!dome.isNull());
    for (int connection = 1; connection <= 3; connection++)
    {
        if (connection > 1)
        {
            dome->Disconnect();
            QTRY_VERIFY_WITH_TIMEOUT(!dome->isConnected(), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!observatory()->domeBox->isEnabled(), 10000);
            dome->Connect();
            QTRY_VERIFY_WITH_TIMEOUT(dome->isConnected(), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(observatory()->domeBox->isEnabled(), 10000);
        }

        // Each click sends the relative move once, whatever the number of connections. The simulator answers each
        // command it gets with Busy. It aims a repeated command at the same target, so the angle alone would not show
        // a repeat, but a real dome may turn again.
        QTRY_VERIFY_WITH_TIMEOUT(settledDomeAzimuth() >= 0, 30000);
        const double start = settledDomeAzimuth();
        QTRY_VERIFY_WITH_TIMEOUT(observatory()->motionMoveRelButton->isEnabled(), 10000);
        observatory()->relativeMotionSB->setValue(10);
        QStringList replies;
        // The lambda captures a local: its context object ends the connection on every return, also a failed check's.
        QObject watchContext;
        auto watch = connect(dome.get(), &ISD::GenericDevice::propertyUpdated, &watchContext, [&replies](INDI::Property prop)
        {
            if (prop.isNameMatch("REL_DOME_POSITION"))
                replies << QString(pstateStr(prop.getState()));
        });
        observatory()->motionMoveRelButton->click();
        QTRY_VERIFY_WITH_TIMEOUT(settledDomeAzimuth() >= 0 && std::abs(turned(start, settledDomeAzimuth())) > 1, 60000);
        QTest::qWait(3000);
        QTRY_VERIFY_WITH_TIMEOUT(settledDomeAzimuth() >= 0, 60000);
        const double angle = turned(start, settledDomeAzimuth());
        disconnect(watch);
        qInfo() << "Connection" << connection << ": the dome turned by" << angle << "degrees; REL_DOME_POSITION replies" << replies;
        QVERIFY2(replies.count("Busy") == 1, qPrintable(QString("connection %1: the relative move was sent %2 times")
                 .arg(connection).arg(replies.count("Busy"))));
        QVERIFY2(std::abs(angle - 10) < 1, qPrintable(QString("connection %1: turned by %2 degrees, not 10")
                 .arg(connection).arg(angle)));
    }

    KTRY_EKOS_STOP_SIMULATORS();
    KTRY_CLOSE_EKOS();
}

QTEST_KSTARS_MAIN(TestEkosObservatory)

#endif // HAVE_INDI
