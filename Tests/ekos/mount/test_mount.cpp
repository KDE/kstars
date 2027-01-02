/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/align/polaralignmentassistant.h"
#include "ekos/manager/meridianflipstate.h"
#include "ekos/mount/mount.h"
#include "ekos/mount/mountcontrolpanel.h"
#include "indi/indimount.h"
#include "kstarsdata.h"
#include "Options.h"
#include "simclock.h"
#include "skycomponents/skymapcomposite.h"
#include "skyobjects/skyobject.h"
#include "timezonerule.h"

#include "../observatory/observatory_fakes.h"
#include "../../testhelpers.h"

#include <KMessageBox>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QTest>
#include <QTimer>

#include <cmath>

Q_DECLARE_METATYPE(IPState)

using ObservatoryTest::FakeDevice;

namespace
{
// An INDI mount without a server. Commands sent to it only change its own properties.
struct FakeMount : FakeDevice
{
    explicit FakeMount(ClientManager *manager, bool withPark = true, bool parked = false, bool withExtras = false)
        : FakeDevice("Fake Mount", manager)
    {
        // The connection is known before the mount exists, as with a driver that is already running
        addSwitch("CONNECTION", "CONNECT", "DISCONNECT");
        setSwitch("CONNECTION", "CONNECT", IPS_OK);
        generic->registerProperty(base.getSwitch("CONNECTION"));

        INDI::PropertyNumber position(2);
        position[0].fill("RA", "RA", "%.6f", 0, 24, 0, 0);
        position[1].fill("DEC", "DEC", "%.6f", -90, 90, 0, 0);
        position.fill(base.getDeviceName(), "EQUATORIAL_EOD_COORD", "Position", "Main", IP_RW, 60, IPS_IDLE);
        base.registerProperty(position);

        INDI::PropertySwitch action(3);
        action[0].fill("TRACK", "Track", ISS_OFF);
        action[1].fill("SYNC", "Sync", ISS_OFF);
        action[2].fill("FLIP", "Flip", ISS_OFF);
        action.fill(base.getDeviceName(), "ON_COORD_SET", "On Set", "Main", IP_RW, ISR_ATMOST1, 60, IPS_IDLE);
        base.registerProperty(action);
        addSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON", "TRACK_OFF");
        addSwitch("TELESCOPE_PIER_SIDE", "PIER_WEST", "PIER_EAST");
        INDI::PropertySwitch abort(1);
        abort[0].fill("ABORT", "Abort", ISS_OFF);
        abort.fill(base.getDeviceName(), "TELESCOPE_ABORT_MOTION", "Abort", "Main", IP_RW, ISR_ATMOST1, 60, IPS_IDLE);
        base.registerProperty(abort);
        if (withPark)
        {
            addSwitch("TELESCOPE_PARK", "PARK", "UNPARK");
            setSwitch("TELESCOPE_PARK", parked ? "PARK" : "UNPARK", IPS_OK);
        }
        if (withExtras)
        {
            addSwitch("TELESCOPE_MOTION_NS", "MOTION_NORTH", "MOTION_SOUTH");
            addSwitch("TELESCOPE_MOTION_WE", "MOTION_WEST", "MOTION_EAST");
            addSwitch("TELESCOPE_REVERSE_MOTION", "REVERSE_NS", "REVERSE_WE");
            addSwitch("TELESCOPE_SLEW_RATE", "GUIDE", "MAX");
            addSwitch("TELESCOPE_PARK_OPTION", "PARK_CURRENT", "PARK_PURGE_DATA");
            addSwitch("CONFIG_PROCESS", "CONFIG_LOAD", "CONFIG_PURGE");
            addSwitch("ALIGNLIST", "ALIGNLISTADD", "ALIGNLISTCLEAR");
            addSwitch("GPS_REFRESH", "REFRESH", "UNUSED");
            addPulse("TELESCOPE_TIMED_GUIDE_NS", "TIMED_GUIDE_N", "TIMED_GUIDE_S");
            addPulse("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_W", "TIMED_GUIDE_E");
        }

        mount.reset(new ISD::Mount(generic.get()));
        mount->registeProperties();
    }

    void addPulse(const char *property, const char *first, const char *second)
    {
        INDI::PropertyNumber np(2);
        np[0].fill(first, first, "%.0f", 0, 60000, 0, 0);
        np[1].fill(second, second, "%.0f", 0, 60000, 0, 0);
        np.fill(base.getDeviceName(), property, property, "Main", IP_RW, 60, IPS_IDLE);
        base.registerProperty(np);
    }

    double number(const char *property, const char *element) const
    {
        return base.getNumber(property).findWidgetByName(element)->getValue();
    }

    void disconnectDevice()
    {
        setSwitch("CONNECTION", "DISCONNECT", IPS_IDLE);
        generic->updateProperty(base.getSwitch("CONNECTION"));
    }

    void connectDevice()
    {
        setSwitch("CONNECTION", "CONNECT", IPS_OK);
        generic->updateProperty(base.getSwitch("CONNECTION"));
    }

    // Connects again. The mount is ready a moment after the driver has defined its last property.
    void reconnect()
    {
        disconnectDevice();
        connectDevice();
        generic->registerProperty(base.getSwitch("ON_COORD_SET"));
    }

    // Waits until KStars takes the device as ready, as Ekos does before it uses a mount
    bool waitUntilReady()
    {
        return QTest::qWaitFor([this]()
        {
            return mount->isReady();
        }, 5000);
    }

    // The mount reports where it points. OK means tracking, busy means slewing, idle means not moving.
    void report(double hourAngle, double declination, IPState state)
    {
        auto data = KStarsData::Instance();
        const double lst = data->geo()->GSTtoLST(data->clock()->utc().gst()).Hours();
        auto position = base.getNumber("EQUATORIAL_EOD_COORD");
        position[0].setValue(std::fmod(lst - hourAngle + 48, 24));
        position[1].setValue(declination);
        position.setState(state);
        generic->updateProperty(position);
        // KStars reports the last position each second: only the positions of the test count here
        mount->stopTimers();
        // The module acts on the coordinates that KStars sends out
        Q_EMIT mount->newCoords(point(), mount->pierSide(), mount->hourAngle());
    }

    // The mount reports a position on the meridian at the given altitude, away from the pole
    void reportAltitude(double altitude, IPState state)
    {
        report(0, KStarsData::Instance()->geo()->lat()->Degrees() - 90 + altitude, state);
    }

    SkyPoint point()
    {
        SkyPoint position(mount->currentCoordinates());
        position.EquatorialToHorizontal(KStarsData::Instance()->lst(), KStarsData::Instance()->geo()->lat());
        return position;
    }

    void setPierSide(ISD::Mount::PierSide side)
    {
        auto sp = base.getSwitch("TELESCOPE_PIER_SIDE");
        sp.reset();
        if (side != ISD::Mount::PIER_UNKNOWN)
            sp[side].setState(ISS_ON);
        generic->updateProperty(sp);
    }

    void reportPark(const char *element, IPState state)
    {
        setSwitch("TELESCOPE_PARK", element, state);
        generic->updateProperty(base.getSwitch("TELESCOPE_PARK"));
    }

    // Whether KStars stopped the motion and turned tracking off since the last call
    bool stopped()
    {
        const bool aborted = isOn("TELESCOPE_ABORT_MOTION", "ABORT"), trackingOff = isOn("TELESCOPE_TRACK_STATE", "TRACK_OFF");
        base.getSwitch("TELESCOPE_ABORT_MOTION").reset();
        base.getSwitch("TELESCOPE_TRACK_STATE").reset();
        if (aborted != trackingOff)
            qWarning() << "Only half stopped: abort" << aborted << "tracking off" << trackingOff;
        return aborted && trackingOff;
    }

    std::unique_ptr<ISD::Mount> mount;
};

// The separate mount control window of the module
Ekos::MountControlPanel *controlPanel()
{
    for (auto widget : QApplication::topLevelWidgets())
        if (auto panel = qobject_cast<Ekos::MountControlPanel *>(widget))
            return panel;
    return nullptr;
}

// Accepts or rejects the next question KStars asks
void answer(bool accept)
{
    auto timer = new QTimer(qApp);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, accept]()
    {
        auto dialog = QApplication::activeModalWidget();
        auto box = dialog ? dialog->findChild<QDialogButtonBox *>() : nullptr;
        if (box == nullptr)
            return;
        for (auto button : box->buttons())
        {
            const auto role = box->buttonRole(button);
            if (accept == (role != QDialogButtonBox::RejectRole && role != QDialogButtonBox::NoRole))
            {
                timer->deleteLater();
                timer->stop();
                button->click();
                return;
            }
        }
    });
    timer->start(20);
}
}

/**
 * The Ekos mount module with a fake INDI mount: what stops the mount at its limits, and parking.
 */
class TestMount : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void init();

        void testAltitudeLimit_data();
        void testAltitudeLimit();
        void testAltitudeLimitAgain();
        void testAltitudeLimitSuspended();
        void testSlewOutsideAltitudeLimits_data();
        void testSlewOutsideAltitudeLimits();
        void testAltitudeLimitsChangedWhileOff();

        void testHourAngleLimit_data();
        void testHourAngleLimit();
        void testHourAngleLimitAgain();
        void testHourAngleLimitTrackingResumed();
        void testHourAngleLimitAfterIdle();
        void testHourAngleLimitSuspended_data();
        void testHourAngleLimitSuspended();

        void testLimitSettings();

        void testMountSetUp_data();
        void testMountSetUp();
        void testConnection();
        void testPositionDisplay();
        void testCaptureModule_data();
        void testCaptureModule();
        void testTimeAndLocationSources();

        void testWithoutMount();
        void testSlewAndSync();
        void testGotoTarget();
        void testSentCommands();
        void testAbort();
        void testMotionCommands_data();
        void testMotionCommands();
        void testSlewRate();
        void testGuidePulses();
        void testReversedAxes();
        void testHourAngle();

        void testParkButtons_data();
        void testParkButtons();
        void testParkCommands();
        void testMountWithoutPark();
        void testTrackingCommands();
        void testTrackingOffQuestion_data();
        void testTrackingOffQuestion();
        void testClearAlignmentModel();
        void testPurgeConfiguration_data();
        void testPurgeConfiguration();

        void testMeridianFlipCountdown();
        void testMeridianFlipStarts();
        void testMeridianFlipCommand_data();
        void testMeridianFlipCommand();
        void testMeridianFlipLog();
        void testPolarAlignmentStopsMeridianFlip();

        void testAutoPark();
        void testAutoParkStopped();
        void testAutoParkWhenParked();
        void testAutoParkWhileMoving_data();
        void testAutoParkWhileMoving();
        void testAutoParkEveryDay_data();
        void testAutoParkEveryDay();
        void testAutoParkEveryDayStarts_data();
        void testAutoParkEveryDayStarts();
        void testAutoParkMountRemoved();
        void testAutoParkWarnings_data();
        void testAutoParkWarnings();

        void testSettings();
        void testSavedSettings();
        void testLog();

    private:
        ClientManager m_ClientManager;
        TimeZoneRule m_NoDST;
};

void TestMount::initTestCase()
{
    KTEST_BEGIN();
    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
    data->clock()->stop();
}

void TestMount::cleanupTestCase()
{
    KTEST_END();
}

void TestMount::init()
{
    // Noon at a fixed place, far from the end of the day
    KStarsData::Instance()->setLocation(GeoLocation(dms(0), dms(45), "Observatory", "", "", 0, &m_NoDST));
    KStarsData::Instance()->changeDateTime(KStarsDateTime(QDate(2026, 3, 1), QTime(12, 0), QTimeZone::utc()));
    Options::setEnableAltitudeLimits(false);
    Options::setEnableAltitudeLimitsTrackingOnly(false);
    Options::setMinimumAltLimit(20);
    Options::setMaximumAltLimit(80);
    Options::setEnableHaLimit(false);
    Options::setMaximumHaLimit(1);
    Options::setParkEveryDay(false);
    Options::setExecuteMeridianFlip(false);
}

void TestMount::testAltitudeLimit_data()
{
    QTest::addColumn<bool>("enabled");
    QTest::addColumn<bool>("trackingOnly");
    QTest::addColumn<IPState>("state");
    QTest::addColumn<double>("from");
    QTest::addColumn<double>("to");
    QTest::addColumn<bool>("stopped");

    QTest::newRow("tracks below the minimum") << true << false << IPS_OK << 21.0 << 19.0 << true;
    QTest::newRow("tracks above the maximum") << true << false << IPS_OK << 79.0 << 81.0 << true;
    QTest::newRow("slews below the minimum") << true << false << IPS_BUSY << 21.0 << 19.0 << true;
    QTest::newRow("slews above the maximum") << true << false << IPS_BUSY << 79.0 << 81.0 << true;
    QTest::newRow("tracking only, tracks below") << true << true << IPS_OK << 21.0 << 19.0 << true;
    QTest::newRow("tracking only, slews below") << true << true << IPS_BUSY << 21.0 << 19.0 << false;
    QTest::newRow("tracks within the limits") << true << false << IPS_OK << 23.0 << 21.0 << false;
    QTest::newRow("rises within the limits") << true << false << IPS_OK << 30.0 << 31.0 << false;
    QTest::newRow("rises towards the minimum") << true << false << IPS_OK << 18.0 << 19.0 << false;
    QTest::newRow("sets towards the maximum") << true << false << IPS_OK << 82.0 << 81.0 << false;
    QTest::newRow("not moving") << true << false << IPS_IDLE << 21.0 << 19.0 << false;
    QTest::newRow("limits off") << false << false << IPS_OK << 21.0 << 19.0 << false;
}

// The mount is stopped when it moves further out of the altitude limits, but may return into them
void TestMount::testAltitudeLimit()
{
    QFETCH(bool, enabled);
    QFETCH(bool, trackingOnly);
    QFETCH(IPState, state);
    QFETCH(double, from);
    QFETCH(double, to);
    QFETCH(bool, stopped);

    Options::setEnableAltitudeLimits(enabled);
    Options::setEnableAltitudeLimitsTrackingOnly(trackingOnly);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    // Not moving yet, so the starting point itself is not judged
    fake.reportAltitude(from, IPS_IDLE);
    QVERIFY(!fake.stopped());
    fake.reportAltitude(to, state);
    QCOMPARE(fake.stopped(), stopped);
    const QString reason = to < from ? "below minimum altitude limit of 20." : "above maximum altitude limit of 80.";
    QCOMPARE(module.getLogText().contains(reason), stopped);
}

// The limit works again after it has stopped the mount once
void TestMount::testAltitudeLimitAgain()
{
    Options::setEnableAltitudeLimits(true);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    fake.reportAltitude(21, IPS_OK);
    fake.reportAltitude(19.5, IPS_OK);
    QVERIFY(fake.stopped());
    fake.reportAltitude(19.4, IPS_IDLE);
    QVERIFY(!fake.stopped());

    // The next target sets below the limit too
    fake.reportAltitude(50, IPS_BUSY);
    fake.reportAltitude(21, IPS_OK);
    QVERIFY(!fake.stopped());
    fake.reportAltitude(19.5, IPS_OK);
    QVERIFY(fake.stopped());
}

// A meridian flip suspends the limits, and switches them on again only if they were on
void TestMount::testAltitudeLimitSuspended()
{
    Options::setEnableAltitudeLimits(true);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    module.suspendAltLimits();
    fake.reportAltitude(21, IPS_BUSY);
    fake.reportAltitude(19, IPS_BUSY);
    QVERIFY(!fake.stopped());
    module.resumeAltLimits();
    fake.reportAltitude(18, IPS_BUSY);
    QVERIFY(fake.stopped());

    // Limits that are off stay off
    fake.reportAltitude(18, IPS_IDLE);
    module.setAltitudeLimitsEnabled(false);
    module.suspendAltLimits();
    module.resumeAltLimits();
    fake.reportAltitude(17.5, IPS_BUSY);
    fake.reportAltitude(17, IPS_BUSY);
    QVERIFY(!fake.stopped());
}

void TestMount::testSlewOutsideAltitudeLimits_data()
{
    QTest::addColumn<bool>("changeWhileConnected");

    QTest::newRow("limits set before the mount connects") << false;
    QTest::newRow("limits changed with the mount connected") << true;
}

// KStars does not start a slew to a target outside the limits
void TestMount::testSlewOutsideAltitudeLimits()
{
    QFETCH(bool, changeWhileConnected);

    Options::setEnableAltitudeLimits(true);
    Options::setMinimumAltLimit(changeWhileConnected ? 5 : 20);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    fake.reportAltitude(50, IPS_OK);
    if (changeWhileConnected)
        module.setAltitudeLimits({20, 80});

    const double ra = module.equatorialCoords().at(0);
    const double equator = KStarsData::Instance()->geo()->lat()->Degrees() - 90;
    QVERIFY(module.slew(ra, equator + 30));
    QVERIFY(module.slew(ra, equator + 70));
    QVERIFY(!module.slew(ra, equator + 15));
    QVERIFY(!module.slew(ra, equator + 85));

    // With "Tracking only", and with the limits off, every target is allowed
    module.enableAltitudeLimitsTrackingOnly->setChecked(true);
    QVERIFY(module.slew(ra, equator + 15));
    module.setAltitudeLimits({25, 75});
    QVERIFY(module.slew(ra, equator + 15));
    module.enableAltitudeLimitsTrackingOnly->setChecked(false);
    QVERIFY(!module.slew(ra, equator + 23));
    QVERIFY(!module.slew(ra, equator + 77));
    QVERIFY(module.slew(ra, equator + 73));
    module.setAltitudeLimits({30, 70});
    QVERIFY(!module.slew(ra, equator + 28));
    QVERIFY(module.slew(ra, equator + 68));
    module.setAltitudeLimitsEnabled(false);
    QVERIFY(module.slew(ra, equator + 15));
    module.setAltitudeLimitsEnabled(true);
    QVERIFY(!module.slew(ra, equator + 15));
    QVERIFY(module.slew(ra, equator + 32));
}

// Changing the limits does not switch them on
void TestMount::testAltitudeLimitsChangedWhileOff()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    fake.reportAltitude(50, IPS_OK);
    module.setAltitudeLimits({30, 70});

    const double ra = module.equatorialCoords().at(0);
    const double equator = KStarsData::Instance()->geo()->lat()->Degrees() - 90;
    QVERIFY(module.slew(ra, equator + 15));
    QVERIFY(module.slew(ra, equator + 85));
}

void TestMount::testHourAngleLimit_data()
{
    QTest::addColumn<bool>("enabled");
    QTest::addColumn<ISD::Mount::PierSide>("pierSide");
    QTest::addColumn<IPState>("state");
    QTest::addColumn<double>("from");
    QTest::addColumn<double>("to");
    QTest::addColumn<bool>("stopped");

    // The limit is one hour past the meridian
    const auto west = ISD::Mount::PIER_WEST, east = ISD::Mount::PIER_EAST, unknown = ISD::Mount::PIER_UNKNOWN;
    QTest::newRow("pier west, tracks past the limit") << true << west << IPS_OK << 0.9 << 1.1 << true;
    QTest::newRow("pier west, slews past the limit") << true << west << IPS_BUSY << 0.9 << 1.1 << true;
    QTest::newRow("pier west, before the limit") << true << west << IPS_OK << 0.7 << 0.9 << false;
    QTest::newRow("pier west, moves back") << true << west << IPS_OK << 1.3 << 1.1 << false;
    QTest::newRow("pier east, tracks past the limit") << true << east << IPS_OK << -11.1 << -10.9 << true;
    QTest::newRow("pier east, normal side of the meridian") << true << east << IPS_OK << 0.9 << 1.1 << false;
    QTest::newRow("unknown pier side") << true << unknown << IPS_OK << 0.9 << 1.1 << false;
    QTest::newRow("not moving") << true << west << IPS_IDLE << 0.9 << 1.1 << false;
    QTest::newRow("limit off") << false << west << IPS_OK << 0.9 << 1.1 << false;
}

// A mount that has not flipped is stopped when it moves past the hour angle limit
void TestMount::testHourAngleLimit()
{
    QFETCH(bool, enabled);
    QFETCH(ISD::Mount::PierSide, pierSide);
    QFETCH(IPState, state);
    QFETCH(double, from);
    QFETCH(double, to);
    QFETCH(bool, stopped);

    Options::setEnableHaLimit(enabled);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    fake.setPierSide(ISD::Mount::PIER_UNKNOWN);
    fake.report(from, 40, IPS_IDLE);
    fake.setPierSide(pierSide);
    QVERIFY(!fake.stopped());
    fake.report(to, 40, state);
    QCOMPARE(fake.stopped(), stopped);
    QCOMPARE(module.getLogText().contains("more than the maximum hour angle of 1."), stopped);
}

// The limit works again for the next target after it has stopped the mount once
void TestMount::testHourAngleLimitAgain()
{
    Options::setEnableHaLimit(true);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    fake.setPierSide(ISD::Mount::PIER_WEST);

    fake.report(0.9, 40, IPS_OK);
    QVERIFY(!fake.stopped());
    fake.report(1.1, 40, IPS_OK);
    QVERIFY(fake.stopped());
    fake.report(1.2, 40, IPS_IDLE);
    QVERIFY(!fake.stopped());

    fake.report(-2, 40, IPS_BUSY);
    fake.report(0.9, 40, IPS_OK);
    QVERIFY(!fake.stopped());
    fake.report(1.1, 40, IPS_OK);
    QVERIFY(fake.stopped());
}

// Turning tracking on again past the limit stops the mount again, as past an altitude limit
void TestMount::testHourAngleLimitTrackingResumed()
{
    Options::setEnableHaLimit(true);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    fake.setPierSide(ISD::Mount::PIER_WEST);

    fake.report(0.9, 40, IPS_OK);
    fake.report(1.1, 40, IPS_OK);
    QVERIFY(fake.stopped());
    // Only one command while the mount has not stopped yet
    fake.report(1.11, 40, IPS_OK);
    QVERIFY(!fake.stopped());
    // But a slew further past the limit is stopped
    fake.report(1.12, 40, IPS_BUSY);
    QVERIFY(fake.stopped());
    fake.report(1.2, 40, IPS_IDLE);
    QVERIFY(!fake.stopped());
    fake.report(1.21, 40, IPS_OK);
    QVERIFY(fake.stopped());
}

// A mount that stands still past the limit, such as before the first target, does not use the limit up
void TestMount::testHourAngleLimitAfterIdle()
{
    Options::setEnableHaLimit(true);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    fake.setPierSide(ISD::Mount::PIER_WEST);

    fake.report(5, 40, IPS_IDLE);
    fake.stopped();

    fake.report(0.9, 40, IPS_OK);
    QVERIFY(!fake.stopped());
    fake.report(1.1, 40, IPS_OK);
    QVERIFY(fake.stopped());
}

void TestMount::testHourAngleLimitSuspended_data()
{
    QTest::addColumn<bool>("enabled");

    QTest::newRow("limit on") << true;
    QTest::newRow("limit off") << false;
}

// The limit can be suspended and resumed, although nothing in KStars does so yet. A limit that was off before stays off.
void TestMount::testHourAngleLimitSuspended()
{
    QFETCH(bool, enabled);

    Options::setEnableHaLimit(enabled);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    fake.setPierSide(ISD::Mount::PIER_WEST);

    module.disableHaLimits();
    fake.report(0.9, 40, IPS_OK);
    fake.report(1.1, 40, IPS_OK);
    QVERIFY(!fake.stopped());

    module.enableHaLimits();
    fake.report(1.2, 40, IPS_OK);
    QCOMPARE(fake.stopped(), enabled);
}

// The boxes of a limit can be changed only while the limit is on
void TestMount::testLimitSettings()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    module.setEnabled(true);
    QVERIFY(module.setMount(fake.mount.get()));
    const QList<QWidget *> altitude {module.minimumAltLimit, module.maximumAltLimit, module.minAltLabel,
                                     module.maxAltLabel, module.enableAltitudeLimitsTrackingOnly};
    const QList<QWidget *> hourAngle {module.maximumHaLimit, module.maxHaLabel};
    const QList<bool> onOff {true, false};
    for (bool enabled : onOff)
    {
        module.setAltitudeLimitsEnabled(enabled);
        QCOMPARE(module.altitudeLimitsEnabled(), enabled);
        for (auto widget : altitude)
            QCOMPARE(widget->isEnabledTo(&module), enabled);
        module.setHourAngleLimitEnabled(enabled);
        QCOMPARE(module.hourAngleLimitEnabled(), enabled);
        for (auto widget : hourAngle)
            QCOMPARE(widget->isEnabledTo(&module), enabled);
    }

    module.setAltitudeLimits({15, 75});
    QCOMPARE(module.altitudeLimits(), QList<double>({15, 75}));
    module.setHourAngleLimit(0.5);
    QCOMPARE(module.hourAngleLimit(), 0.5);
    module.setMeridianFlipValues(false, 3);
    QVERIFY(!module.meridianFlipEnabled());
    module.setMeridianFlipValues(true, 3);
    QVERIFY(module.meridianFlipEnabled());
    QCOMPARE(module.meridianFlipValue(), 3.0);
    QCOMPARE(module.meridianFlipStatus(), int(Ekos::MeridianFlipState::MOUNT_FLIP_NONE));
    module.getMeridianFlipState()->updateMFMountState(Ekos::MeridianFlipState::MOUNT_FLIP_PLANNED);
    QCOMPARE(module.meridianFlipStatus(), int(Ekos::MeridianFlipState::MOUNT_FLIP_PLANNED));
}

void TestMount::testMountSetUp_data()
{
    QTest::addColumn<bool>("readyFirst");
    QTest::addColumn<bool>("limits");

    QTest::newRow("ready") << true << true;
    QTest::newRow("ready, limits off") << true << false;
    QTest::newRow("ready later") << false << true;
    QTest::newRow("ready later, limits off") << false << false;
}

// A mount gets the altitude limits, and the other modules get its status, once it is ready
void TestMount::testMountSetUp()
{
    QFETCH(bool, readyFirst);
    QFETCH(bool, limits);

    Options::setEnableAltitudeLimits(limits);
    FakeMount fake(&m_ClientManager);
    fake.reportPark("PARK", IPS_OK);
    // Limits from before, which the module has to replace
    fake.mount->setAltLimits(limits ? 0 : 40, limits ? 90 : 50, false);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    if (!readyFirst)
        fake.reconnect();
    QCOMPARE(fake.mount->isReady(), readyFirst);
    QSignalSpy ready(&module, &Ekos::Mount::ready);
    QSignalSpy status(&module, &Ekos::Mount::newStatus);
    QSignalSpy parkStatus(&module, &Ekos::Mount::newParkStatus);
    QVERIFY(module.setMount(fake.mount.get()));
    QCOMPARE(ready.count(), readyFirst ? 1 : 0);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 2000);
    QCOMPARE(status.count(), 1);
    QCOMPARE(status.at(0).at(0).value<ISD::Mount::Status>(), ISD::Mount::MOUNT_PARKED);
    QCOMPARE(module.status(), ISD::Mount::MOUNT_PARKED);
    QCOMPARE(parkStatus.count(), 1);
    QCOMPARE(parkStatus.at(0).at(0).value<ISD::ParkStatus>(), ISD::PARK_PARKED);
    QCOMPARE(module.parkStatus(), ISD::PARK_PARKED);
    QVERIFY(module.unparkB->isEnabled());

    fake.reportPark("UNPARK", IPS_OK);
    fake.reportAltitude(50, IPS_OK);
    const double ra = module.equatorialCoords().at(0);
    const double equator = KStarsData::Instance()->geo()->lat()->Degrees() - 90;
    QVERIFY(module.slew(ra, equator + 30));
    QVERIFY(module.slew(ra, equator + 70));
    QCOMPARE(module.slew(ra, equator + 15), !limits);
    QCOMPARE(module.slew(ra, equator + 85), !limits);

    // "Tracking only" is set up too
    Options::setEnableAltitudeLimitsTrackingOnly(true);
    Ekos::Mount trackingOnly;
    if (!readyFirst)
        fake.reconnect();
    QSignalSpy readyAgain(&trackingOnly, &Ekos::Mount::ready);
    QVERIFY(trackingOnly.setMount(fake.mount.get()));
    QTRY_COMPARE_WITH_TIMEOUT(readyAgain.count(), 1, 2000);
    QVERIFY(trackingOnly.slew(ra, equator + 15));
}

// The module can be used only while the mount is connected, but the optical train can always be changed
void TestMount::testConnection()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    FakeDevice other("Other Device", &m_ClientManager);
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    auto panel = controlPanel();
    QVERIFY(panel != nullptr);
    panel->show();

    fake.disconnectDevice();
    QVERIFY(!module.isEnabled());
    QVERIFY(!panel->isVisible());
    fake.connectDevice();
    QVERIFY(module.isEnabled());

    panel->show();
    module.removeDevice(other.generic);
    QVERIFY(panel->isVisible());
    QVERIFY(module.canPark());
    // The same mount again is no new mount
    QVERIFY(!module.setMount(fake.mount.get()));

    // The module does not follow a removed mount
    module.removeDevice(fake.generic);
    QVERIFY(!panel->isVisible());
    QSignalSpy spy(&module, &Ekos::Mount::newParkStatus);
    fake.reportPark("PARK", IPS_OK);
    QCOMPARE(spy.count(), 0);

    // Nor a mount that was replaced
    QVERIFY(module.setMount(fake.mount.get()));
    QVERIFY(!module.setMount(nullptr));
    spy.clear();
    fake.reportPark("UNPARK", IPS_OK);
    QCOMPARE(spy.count(), 0);
}

void TestMount::testPositionDisplay()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    auto panel = controlPanel();
    QVERIFY(panel != nullptr);

    module.setJ2000Enabled(false);
    fake.setPierSide(ISD::Mount::PIER_EAST);
    fake.report(1, 25, IPS_OK);
    const auto position = fake.point();
    QCOMPARE(module.equatorialCoords(), QList<double>({position.ra().Hours(), position.dec().Degrees()}));
    QCOMPARE(module.pierSideLabel->text(), QString("Pier Side: East (pointing West)"));
    QCOMPARE(panel->statusTextObject->text(), fake.mount->statusString(ISD::Mount::MOUNT_TRACKING));
    const QList<Ekos::MountPositionWidget *> displays {module.mountPosition, panel->mountPosition};
    for (auto display : displays)
    {
        QVERIFY(!display->isJ2000Enabled());
        QCOMPARE(display->raValueObject->text(), position.ra().toHMSString());
        QCOMPARE(display->deValueObject->text(), position.dec().toDMSString());
    }

    module.setJ2000Enabled(true);
    QVERIFY(module.mountPosition->isJ2000Enabled());
    QVERIFY(panel->mountPosition->isJ2000Enabled());

    module.setTargetName("M 31");
    QCOMPARE(module.mountTarget->targetTextObject->text(), QString("M 31"));
    QCOMPARE(panel->mountTarget->targetTextObject->text(), QString("M 31"));
}

void TestMount::testCaptureModule_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<bool>("waits");

    QTest::newRow("with Capture") << "Capture" << true;
    QTest::newRow("without Capture") << "Focus" << false;
}

// A planned meridian flip waits for the Capture module, if there is one
void TestMount::testCaptureModule()
{
    QFETCH(QString, name);
    QFETCH(bool, waits);

    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    module.setMeridianFlipValues(true, 0);
    module.registerNewModule(name);
    fake.setPierSide(ISD::Mount::PIER_WEST);
    fake.report(-1, 40, IPS_OK);
    QVERIFY(module.slew(module.equatorialCoords().at(0), 40));

    module.getMeridianFlipState()->updateMFMountState(Ekos::MeridianFlipState::MOUNT_FLIP_PLANNED);
    fake.report(0.1, 40, IPS_OK);
    fake.report(0.1, 40, IPS_OK);
    QCOMPARE(module.meridianFlipStatus() == Ekos::MeridianFlipState::MOUNT_FLIP_PLANNED, waits);
}

// A device that sets the time or the location of KStars is asked for new values
void TestMount::testTimeAndLocationSources()
{
    FakeMount fake(&m_ClientManager, true, false, true);
    FakeDevice other("Other Device", &m_ClientManager);
    const QStringList one {"KStars", "Fake Mount"}, both {"KStars", "Fake Mount", "Other Device"};
    auto refreshed = [&fake]()
    {
        const bool on = fake.isOn("GPS_REFRESH", "REFRESH");
        fake.base.getSwitch("GPS_REFRESH").reset();
        return on;
    };
    auto items = [](QComboBox * box)
    {
        QStringList texts;
        for (int i = 0; i < box->count(); i++)
            texts << box->itemText(i);
        return texts;
    };

    Options::setTimeSource("KStars");
    Options::setLocationSource("KStars");
    {
        Ekos::Mount module;
        QVERIFY(module.addTimeSource(fake.generic));
        QVERIFY(module.addLocationSource(fake.generic));
        QVERIFY(!refreshed());
        QCOMPARE(items(module.timeSource), one);
        QCOMPARE(items(module.locationSource), one);
        QVERIFY(!module.addTimeSource(fake.generic));
        QVERIFY(!module.addLocationSource(fake.generic));
        QVERIFY(module.addTimeSource(other.generic));
        QVERIFY(module.addLocationSource(other.generic));
        QCOMPARE(items(module.timeSource), both);
        QCOMPARE(items(module.locationSource), both);
        QCOMPARE(module.timeSources(), both);
        QCOMPARE(module.locationSources(), both);
        QCOMPARE(module.timeSource->currentText(), QString("KStars"));
        QCOMPARE(module.locationSource->currentText(), QString("KStars"));

        // Only the chosen device is asked
        Options::setLocationSource("Other Device");
        QVERIFY(!refreshed());
        QVERIFY(!module.getLogText().contains("Updating master location source"));
        Options::setLocationSource("Fake Mount");
        QVERIFY(refreshed());
        QVERIFY(module.getLogText().contains("Updating master location source to Fake Mount. Updating GPS..."));
        Options::setTimeSource("Fake Mount");
        QVERIFY(module.getLogText().contains("Updating master time source"));

        // A removed device may come back
        module.removeDevice(fake.generic);
        QVERIFY(!module.addTimeSource(other.generic));
        QVERIFY(!module.addLocationSource(other.generic));
        refreshed();
        QVERIFY(module.addTimeSource(fake.generic));
        QVERIFY(refreshed());
        QVERIFY(module.addLocationSource(fake.generic));
        QVERIFY(refreshed());
        QCOMPARE(module.timeSource->currentText(), QString("Fake Mount"));
        QCOMPARE(module.locationSource->currentText(), QString("Fake Mount"));
    }
    Options::setTimeSource("KStars");
    Options::setLocationSource("KStars");
}

// Commands without a mount, or with a mount that is not connected, are refused
void TestMount::testWithoutMount()
{
    FakeMount fake(&m_ClientManager, true, false, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;

    QVERIFY(!module.slew(3, 40));
    QVERIFY(!module.sync(3, 40));
    QVERIFY(!module.abort());
    QVERIFY(!module.canPark());
    QVERIFY(!module.resetModel());
    QVERIFY(!module.setSlewRate(1));
    QCOMPARE(module.slewRate(), -1);
    QCOMPARE(module.equatorialCoords(), QList<double>({0, 0}));
    QCOMPARE(module.slewStatus(), IPS_ALERT);
    QVERIFY(module.alignmentModel().isEmpty());
    module.updateLog(0);
    module.motionCommand(ISD::Mount::MOTION_START, ISD::Mount::MOTION_NORTH, ISD::Mount::MOTION_WEST);
    module.doPulse(RA_INC_DIR, 100, DEC_INC_DIR, 200);

    QVERIFY(module.setMount(fake.mount.get()));
    QVERIFY(module.canPark());
    fake.disconnectDevice();
    QVERIFY(!module.setTracking(true));
    QVERIFY(!module.slew(3, 40));
    QVERIFY(!module.sync(3, 40));
    module.motionCommand(ISD::Mount::MOTION_START, ISD::Mount::MOTION_NORTH, ISD::Mount::MOTION_WEST);
    QVERIFY(!fake.isOn("TELESCOPE_MOTION_NS", "MOTION_NORTH"));
    QVERIFY(!fake.isOn("TELESCOPE_MOTION_WE", "MOTION_WEST"));
    module.doPulse(RA_INC_DIR, 100, DEC_INC_DIR, 200);
    QCOMPARE(fake.number("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_W"), 0.0);
    QCOMPARE(fake.number("TELESCOPE_TIMED_GUIDE_NS", "TIMED_GUIDE_N"), 0.0);
}

void TestMount::testSlewAndSync()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    // Without a target, the module answers with the position of the mount
    fake.report(1, 25, IPS_OK);
    QCOMPARE(module.currentTarget().dec().Degrees(), 25.0);

    // A signal spy cannot copy the target, which the signal passes as a reference
    QList<SkyPoint> targets;
    connect(&module, &Ekos::Mount::newTarget, this, [&targets](SkyPoint & target)
    {
        targets << target;
    });
    QVERIFY(module.slew(3, 40));
    QVERIFY(fake.isOn("ON_COORD_SET", "TRACK"));
    QCOMPARE(targets.size(), 1);
    QCOMPARE(targets.at(0).ra().Hours(), 3.0);
    QCOMPARE(targets.at(0).dec().Degrees(), 40.0);
    QCOMPARE(module.currentTarget().ra().Hours(), 3.0);
    QCOMPARE(module.currentTarget().dec().Degrees(), 40.0);
    // The target has its J2000 coordinates too, and its hour angle counts for the meridian flip
    SkyPoint j2000(dms(3.0 * 15), dms(40));
    j2000.catalogueCoord(KStarsData::Instance()->ut().djd());
    QCOMPARE(module.currentTarget().ra0().Hours(), j2000.ra().Hours());
    QCOMPARE(module.currentTarget().dec0().Degrees(), j2000.dec().Degrees());
    dms hourAngle(KStarsData::Instance()->lst()->Degrees() - 45);
    QVERIFY(std::abs(module.initialHA() - hourAngle.HoursHa()) < 0.01);

    // A sync is no new target
    QVERIFY(module.sync(5, 50));
    QVERIFY(fake.isOn("ON_COORD_SET", "SYNC"));
    QCOMPARE(targets.size(), 1);
    QCOMPARE(module.currentTarget().ra().Hours(), 3.0);

    fake.report(1, 25, IPS_BUSY);
    QCOMPARE(module.slewStatus(), IPS_BUSY);
}

// The scheduler and D-Bus clients send the mount to an object by its name
void TestMount::testGotoTarget()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    const QString name("Vega");
    auto object = KStarsData::Instance()->skyComposite()->findByName(name, false);
    QVERIFY(object != nullptr);
    QVERIFY(object->ra().Hours() != 0);

    QVERIFY(module.gotoTarget(name));
    QVERIFY(fake.isOn("ON_COORD_SET", "TRACK"));
    QCOMPARE(module.currentTarget().ra().Hours(), object->ra().Hours());
    QCOMPARE(module.currentTarget().dec().Degrees(), object->dec().Degrees());

    QVERIFY(module.gotoTarget(SkyPoint(3.0, 40.0)));
    QCOMPARE(module.currentTarget().ra().Hours(), 3.0);
    QCOMPARE(module.currentTarget().dec().Degrees(), 40.0);

    QVERIFY(module.syncTarget(name));
    QVERIFY(fake.isOn("ON_COORD_SET", "SYNC"));

    fake.base.getSwitch("ON_COORD_SET").reset();
    QVERIFY(!module.gotoTarget("No such object"));
    QVERIFY(!module.syncTarget("No such object"));
    QVERIFY(!fake.isOn("ON_COORD_SET", "TRACK"));
    QVERIFY(!fake.isOn("ON_COORD_SET", "SYNC"));
}

// What arrives at the INDI server for commands whose effect the mount does not show
void TestMount::testSentCommands()
{
    ClientManager manager;
    ObservatoryTest::RecordingServer server;
    QVERIFY(server.start(&manager));
    FakeMount fake(&manager, true, false, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    server.commands();

    // A sync to an object
    auto object = KStarsData::Instance()->skyComposite()->findByName("Vega", false);
    QVERIFY(object != nullptr);
    QVERIFY(module.syncTarget("Vega"));
    while (server.socket->waitForReadyRead(200))
        server.received += server.socket->readAll();
    static const QRegularExpression number("<oneNumber[^>]*name=[\"'](RA|DEC)[\"'][^>]*>\\s*([-+.0-9eE]+)");
    QMap<QString, double> sent;
    auto matches = number.globalMatch(QString::fromLatin1(server.received));
    while (matches.hasNext())
    {
        const auto match = matches.next();
        sent[match.captured(1)] = match.captured(2).toDouble();
    }
    QCOMPARE(sent.keys(), QStringList({"DEC", "RA"}));
    QVERIFY(std::abs(sent["RA"] - object->ra().Hours()) < 0.0001);
    QVERIFY(std::abs(sent["DEC"] - object->dec().Degrees()) < 0.0001);

    // New values from the device that sets the time and the location
    server.commands();
    Options::setTimeSource("Fake Mount");
    QVERIFY(module.addTimeSource(fake.generic));
    QCOMPARE(server.commands().value("GPS_REFRESH"), 1);
    Options::setLocationSource("Fake Mount");
    QVERIFY(module.addLocationSource(fake.generic));
    QCOMPARE(server.commands().value("GPS_REFRESH"), 1);
    Options::setLocationSource("KStars");
    Options::setLocationSource("Fake Mount");
    QCOMPARE(server.commands().value("GPS_REFRESH"), 1);
    Options::setTimeSource("KStars");
    Options::setLocationSource("KStars");
}

void TestMount::testAbort()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    QVERIFY(module.abort());
    QVERIFY(fake.isOn("TELESCOPE_ABORT_MOTION", "ABORT"));
}

void TestMount::testMotionCommands_data()
{
    QTest::addColumn<int>("northSouth");
    QTest::addColumn<int>("westEast");
    QTest::addColumn<QStringList>("moving");

    QTest::newRow("north") << int(ISD::Mount::MOTION_NORTH) << -1 << QStringList{"MOTION_NORTH"};
    QTest::newRow("south") << int(ISD::Mount::MOTION_SOUTH) << -1 << QStringList{"MOTION_SOUTH"};
    QTest::newRow("west") << -1 << int(ISD::Mount::MOTION_WEST) << QStringList{"MOTION_WEST"};
    QTest::newRow("east") << -1 << int(ISD::Mount::MOTION_EAST) << QStringList{"MOTION_EAST"};
    QTest::newRow("north-west") << int(ISD::Mount::MOTION_NORTH) << int(ISD::Mount::MOTION_WEST)
                                << QStringList{"MOTION_NORTH", "MOTION_WEST"};
}

// The arrow buttons move the mount in their own direction only, until they are released
void TestMount::testMotionCommands()
{
    QFETCH(int, northSouth);
    QFETCH(int, westEast);
    QFETCH(QStringList, moving);

    FakeMount fake(&m_ClientManager, true, false, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    auto motion = [&fake]()
    {
        QStringList on;
        const QStringList northSouth {"MOTION_NORTH", "MOTION_SOUTH"}, westEast {"MOTION_WEST", "MOTION_EAST"};
        for (auto &name : northSouth)
            if (fake.isOn("TELESCOPE_MOTION_NS", name.toLatin1()))
                on << name;
        for (auto &name : westEast)
            if (fake.isOn("TELESCOPE_MOTION_WE", name.toLatin1()))
                on << name;
        return on;
    };

    module.motionCommand(ISD::Mount::MOTION_START, northSouth, westEast);
    QCOMPARE(motion(), moving);
    module.motionCommand(ISD::Mount::MOTION_STOP, northSouth, westEast);
    QCOMPARE(motion(), QStringList());
}

void TestMount::testSlewRate()
{
    FakeMount fake(&m_ClientManager, true, false, true);
    fake.setSwitch("TELESCOPE_SLEW_RATE", "GUIDE", IPS_OK);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    auto panel = controlPanel();
    QVERIFY(panel != nullptr);
    const QList<QSlider *> sliders {module.mountMotion->speedSliderObject, panel->mountMotion->speedSliderObject};
    for (auto slider : sliders)
    {
        QCOMPARE(slider->maximum(), 1);
        QCOMPARE(slider->value(), 0);
    }
    QCOMPARE(module.slewRate(), 0);
    QVERIFY(!module.setSlewRate(-1));
    QSignalSpy spy(&module, &Ekos::Mount::slewRateChanged);
    QVERIFY(module.setSlewRate(1));
    QVERIFY(fake.isOn("TELESCOPE_SLEW_RATE", "MAX"));
    QCOMPARE(module.slewRate(), 1);
    fake.generic->updateProperty(fake.base.getSwitch("TELESCOPE_SLEW_RATE"));
    QCOMPARE(spy.count(), 1);
    for (auto slider : sliders)
        QCOMPARE(slider->value(), 1);
}

void TestMount::testGuidePulses()
{
    FakeMount fake(&m_ClientManager, true, false, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    module.doPulse(RA_INC_DIR, 100, DEC_DEC_DIR, 200);
    QCOMPARE(fake.number("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_W"), 100.0);
    QCOMPARE(fake.number("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_E"), 0.0);
    QCOMPARE(fake.number("TELESCOPE_TIMED_GUIDE_NS", "TIMED_GUIDE_N"), 0.0);
    QCOMPARE(fake.number("TELESCOPE_TIMED_GUIDE_NS", "TIMED_GUIDE_S"), 200.0);
}

// The boxes for reversed motion and the mount follow each other
void TestMount::testReversedAxes()
{
    FakeMount fake(&m_ClientManager, true, false, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    auto panel = controlPanel();
    QVERIFY(panel != nullptr);
    auto leftRight = panel->mountMotion->leftRightCheckObject, upDown = panel->mountMotion->upDownCheckObject;

    module.setLeftRightReversed(true);
    QVERIFY(fake.isOn("TELESCOPE_REVERSE_MOTION", "REVERSE_WE"));
    QVERIFY(!fake.isOn("TELESCOPE_REVERSE_MOTION", "REVERSE_NS"));
    fake.generic->updateProperty(fake.base.getSwitch("TELESCOPE_REVERSE_MOTION"));
    QVERIFY(leftRight->isChecked());
    QVERIFY(!upDown->isChecked());
    QVERIFY(Options::leftRightReversed());

    module.setLeftRightReversed(false);
    module.setUpDownReversed(true);
    QVERIFY(!fake.isOn("TELESCOPE_REVERSE_MOTION", "REVERSE_WE"));
    QVERIFY(fake.isOn("TELESCOPE_REVERSE_MOTION", "REVERSE_NS"));
    fake.generic->updateProperty(fake.base.getSwitch("TELESCOPE_REVERSE_MOTION"));
    QVERIFY(!leftRight->isChecked());
    QVERIFY(upDown->isChecked());
    QVERIFY(!Options::leftRightReversed());
    QVERIFY(Options::upDownReversed());
    module.setUpDownReversed(false);
    QVERIFY(!Options::upDownReversed());
}

void TestMount::testHourAngle()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    const QList<double> hourAngles {2, -3, 11};
    for (double hourAngle : hourAngles)
    {
        fake.report(hourAngle, 40, IPS_OK);
        QVERIFY2(std::abs(module.hourAngle() - hourAngle) < 0.001, qPrintable(QString::number(module.hourAngle())));
    }
}

void TestMount::testParkButtons_data()
{
    QTest::addColumn<QString>("element");
    QTest::addColumn<IPState>("state");
    QTest::addColumn<ISD::ParkStatus>("status");
    QTest::addColumn<QString>("label");
    QTest::addColumn<bool>("canPark");
    QTest::addColumn<bool>("canUnpark");

    QTest::newRow("parking") << "PARK" << IPS_BUSY << ISD::PARK_PARKING << "Parking" << false << false;
    QTest::newRow("parked") << "PARK" << IPS_OK << ISD::PARK_PARKED << "Parked" << false << true;
    QTest::newRow("unparking") << "UNPARK" << IPS_BUSY << ISD::PARK_UNPARKING << "Unparking" << false << false;
}

// The park buttons and the status follow the mount
void TestMount::testParkButtons()
{
    QFETCH(QString, element);
    QFETCH(IPState, state);
    QFETCH(ISD::ParkStatus, status);
    QFETCH(QString, label);
    QFETCH(bool, canPark);
    QFETCH(bool, canUnpark);

    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    QCOMPARE(module.parkStatus(), ISD::PARK_UNPARKED);
    QCOMPARE(module.parkingLabel->text(), QString("Unparked"));
    QVERIFY(module.parkB->isEnabled());
    QVERIFY(!module.unparkB->isEnabled());
    auto panel = controlPanel();
    QVERIFY(panel != nullptr);
    QVERIFY(panel->parkButtonObject->isEnabled());
    QVERIFY(!panel->unparkButtonObject->isEnabled());

    QSignalSpy spy(&module, &Ekos::Mount::newParkStatus);
    fake.reportPark(element.toLatin1(), state);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).value<ISD::ParkStatus>(), status);
    QCOMPARE(module.parkStatus(), status);
    QCOMPARE(module.parkingLabel->text(), label);
    QCOMPARE(module.parkB->isEnabled(), canPark);
    QCOMPARE(module.unparkB->isEnabled(), canUnpark);

    // The control window follows with the next position
    fake.report(0, 40, IPS_IDLE);
    QCOMPARE(panel->parkButtonObject->isEnabled(), status != ISD::PARK_PARKED);
    QCOMPARE(panel->unparkButtonObject->isEnabled(), status == ISD::PARK_PARKED);
}

void TestMount::testParkCommands()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(!module.park());
    QVERIFY(module.setMount(fake.mount.get()));

    module.parkB->click();
    QVERIFY(fake.isOn("TELESCOPE_PARK", "PARK"));
    fake.reportPark("PARK", IPS_OK);
    module.unparkB->click();
    QVERIFY(fake.isOn("TELESCOPE_PARK", "UNPARK"));
    fake.reportPark("UNPARK", IPS_OK);

    // The commands of the scheduler and of D-Bus clients
    QVERIFY(module.park());
    QVERIFY(fake.isOn("TELESCOPE_PARK", "PARK"));
    QVERIFY(module.unpark());
    QVERIFY(fake.isOn("TELESCOPE_PARK", "UNPARK"));

    module.removeDevice(fake.generic);
    QVERIFY(!module.park());
    QVERIFY(!module.unpark());
}

void TestMount::testMountWithoutPark()
{
    FakeMount fake(&m_ClientManager, false);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    QVERIFY(!module.canPark());
    QVERIFY(!module.park());
    QVERIFY(!module.unpark());
    QVERIFY(!module.parkB->isEnabled());
    QVERIFY(!module.unparkB->isEnabled());
    QCOMPARE(module.parkingLabel->text(), QString());
}

void TestMount::testTrackingCommands()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(!module.setTracking(true));
    QVERIFY(module.setMount(fake.mount.get()));
    auto panel = controlPanel();
    QVERIFY(panel != nullptr);

    QVERIFY(module.setTracking(true));
    QVERIFY(fake.isOn("TELESCOPE_TRACK_STATE", "TRACK_ON"));
    QVERIFY(module.setTracking(false));
    QVERIFY(fake.isOn("TELESCOPE_TRACK_STATE", "TRACK_OFF"));
    module.setTrackEnabled(true);
    QVERIFY(fake.isOn("TELESCOPE_TRACK_STATE", "TRACK_ON"));
    KMessageBox::saveDontShowAgainTwoActions("turn_off_mount_tracking_dialog", KMessageBox::PrimaryAction);
    module.setTrackEnabled(false);
    KMessageBox::enableMessage("turn_off_mount_tracking_dialog");
    QVERIFY(fake.isOn("TELESCOPE_TRACK_STATE", "TRACK_OFF"));

    QSignalSpy spy(&module, &Ekos::Mount::newStatus);
    fake.report(0, 40, IPS_OK);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(module.status(), ISD::Mount::MOUNT_TRACKING);
    QVERIFY(module.trackOnB->isChecked());
    QVERIFY(!module.trackOffB->isChecked());
    QVERIFY(panel->parkButtonObject->isEnabled());
    QVERIFY(!panel->unparkButtonObject->isEnabled());
    fake.report(0, 40, IPS_IDLE);
    QCOMPARE(spy.count(), 2);
    QCOMPARE(module.status(), ISD::Mount::MOUNT_IDLE);
    QVERIFY(module.trackOffB->isChecked());
}

void TestMount::testTrackingOffQuestion_data()
{
    QTest::addColumn<bool>("yes");

    QTest::newRow("yes") << true;
    QTest::newRow("no") << false;
}

// The button asks before it turns tracking off
void TestMount::testTrackingOffQuestion()
{
    QFETCH(bool, yes);

    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    module.trackOnB->click();
    QVERIFY(fake.isOn("TELESCOPE_TRACK_STATE", "TRACK_ON"));
    KMessageBox::saveDontShowAgainTwoActions("turn_off_mount_tracking_dialog",
            yes ? KMessageBox::PrimaryAction : KMessageBox::SecondaryAction);
    module.trackOffB->click();
    KMessageBox::enableMessage("turn_off_mount_tracking_dialog");
    QCOMPARE(fake.isOn("TELESCOPE_TRACK_STATE", "TRACK_OFF"), yes);

    // The buttons show what the mount does, not what was clicked last
    fake.report(0, 40, yes ? IPS_IDLE : IPS_OK);
    QCOMPARE(module.trackOnB->isChecked(), !yes);
    QCOMPARE(module.trackOffB->isChecked(), yes);
}

void TestMount::testClearAlignmentModel()
{
    FakeMount plain(&m_ClientManager);
    QVERIFY(plain.waitUntilReady());
    FakeMount fake(&m_ClientManager, true, false, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;

    QVERIFY(module.setMount(plain.mount.get()));
    QVERIFY(!module.resetModel());
    QVERIFY(module.getLogText().isEmpty());

    QVERIFY(module.setMount(fake.mount.get()));
    module.clearAlignmentModelB->click();
    QVERIFY(fake.isOn("ALIGNLIST", "ALIGNLISTCLEAR"));
    QVERIFY(module.getLogText().contains("Alignment Model cleared."));
    QVERIFY(module.alignmentModel().isEmpty());
}

void TestMount::testPurgeConfiguration_data()
{
    QTest::addColumn<bool>("yes");

    QTest::newRow("continue") << true;
    QTest::newRow("cancel") << false;
}

// All settings of the mount are deleted only after a warning
void TestMount::testPurgeConfiguration()
{
    QFETCH(bool, yes);

    FakeMount fake(&m_ClientManager, true, false, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    answer(yes);
    module.purgeConfigB->click();
    QCOMPARE(fake.isOn("CONFIG_PROCESS", "CONFIG_PURGE"), yes);
    QCOMPARE(fake.isOn("TELESCOPE_PARK_OPTION", "PARK_PURGE_DATA"), yes);
    QCOMPARE(fake.isOn("ALIGNLIST", "ALIGNLISTCLEAR"), yes);
}

// The meridian flip is counted down as soon as there is a mount with a target
void TestMount::testMeridianFlipCountdown()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    module.setMeridianFlipValues(true, 0);
    fake.setPierSide(ISD::Mount::PIER_WEST);
    auto state = module.getMeridianFlipState();

    fake.report(-1, 40, IPS_OK);
    QVERIFY2(state->getMeridianStatusText().contains("no target"), qPrintable(state->getMeridianStatusText()));
    QVERIFY(module.slew(3, 40));
    fake.report(-1, 40, IPS_OK);
    QVERIFY2(state->getMeridianStatusText().startsWith("Meridian flip in "), qPrintable(state->getMeridianStatusText()));
}

// The flip counts as running as soon as the mount slews
void TestMount::testMeridianFlipStarts()
{
    using Ekos::MeridianFlipState;
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    auto state = module.getMeridianFlipState();

    fake.report(0.1, 40, IPS_BUSY);
    QCOMPARE(state->getMeridianFlipStage(), MeridianFlipState::MF_NONE);
    state->updateMeridianFlipStage(MeridianFlipState::MF_INITIATED);
    fake.report(0.1, 40, IPS_OK);
    QCOMPARE(state->getMeridianFlipStage(), MeridianFlipState::MF_INITIATED);
    fake.report(0.1, 40, IPS_BUSY);
    QCOMPARE(state->getMeridianFlipStage(), MeridianFlipState::MF_FLIPPING);
}

void TestMount::testMeridianFlipCommand_data()
{
    QTest::addColumn<bool>("forced");

    QTest::newRow("slew") << false;
    QTest::newRow("forced flip") << true;
}

// For a flip, the mount slews to the same target again, or gets a flip command if the user wants that
void TestMount::testMeridianFlipCommand()
{
    QFETCH(bool, forced);

    const bool before = Options::forcedFlip();
    Options::setForcedFlip(forced);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    QList<SkyPoint> targets;
    connect(&module, &Ekos::Mount::newTarget, this, [&targets](SkyPoint & newTarget)
    {
        targets << newTarget;
    });
    SkyPoint target(3.0, 40.0);
    Q_EMIT module.getMeridianFlipState()->slewTelescope(target);
    Options::setForcedFlip(before);
    QCOMPARE(fake.isOn("ON_COORD_SET", "FLIP"), forced);
    QCOMPARE(fake.isOn("ON_COORD_SET", "TRACK"), !forced);
    QCOMPARE(targets.size(), 1);
    QCOMPARE(targets.at(0).ra().Hours(), 3.0);
    QCOMPARE(targets.at(0).dec().Degrees(), 40.0);
}

// The log shows what becomes of a flip, but not that one is planned
void TestMount::testMeridianFlipLog()
{
    using Ekos::MeridianFlipState;
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    auto state = module.getMeridianFlipState();
    QSignalSpy spy(state.get(), &MeridianFlipState::newMeridianFlipMountStatusText);

    state->updateMFMountState(MeridianFlipState::MOUNT_FLIP_PLANNED);
    QCOMPARE(spy.count(), 1);
    QVERIFY2(module.getLogText().isEmpty(), qPrintable(module.getLogText()));
    state->updateMFMountState(MeridianFlipState::MOUNT_FLIP_WAITING);
    state->updateMFMountState(MeridianFlipState::MOUNT_FLIP_ERROR);
    QVERIFY2(module.getLogText().contains("Meridian flip failed."), qPrintable(module.getLogText()));
}

// A polar alignment moves the mount across the sky: no flip until its last rotation is done
void TestMount::testPolarAlignmentStopsMeridianFlip()
{
    using Ekos::PolarAlignmentAssistant;
    Options::setExecuteMeridianFlip(true);
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    auto state = module.getMeridianFlipState();
    module.setMeridianFlipValues(true, 0);
    QVERIFY(state->isEnabled());

    module.paaStageChanged(PolarAlignmentAssistant::PAH_FIRST_CAPTURE);
    QVERIFY(!state->isEnabled());
    module.paaStageChanged(PolarAlignmentAssistant::PAH_SECOND_CAPTURE);
    QVERIFY(!state->isEnabled());
    module.paaStageChanged(PolarAlignmentAssistant::PAH_THIRD_CAPTURE);
    QVERIFY(state->isEnabled());

    // A flip that the user has switched off stays off
    module.setMeridianFlipValues(false, 0);
    QVERIFY(!state->isEnabled());
    QVERIFY(module.getLogText().contains("Meridian flip set inactive during polar alignment."));
    QVERIFY(module.getLogText().contains("Polar alignment motions finished, meridian flip activated."));
    module.clearLog();
    module.paaStageChanged(PolarAlignmentAssistant::PAH_FIRST_CAPTURE);
    module.paaStageChanged(PolarAlignmentAssistant::PAH_IDLE);
    QVERIFY2(module.getLogText().isEmpty(), qPrintable(module.getLogText()));
    QVERIFY(!state->isEnabled());

    // The target from before the polar alignment does not count any more
    module.setMeridianFlipValues(true, 0);
    QVERIFY(module.slew(3, 40));
    module.paaStageChanged(PolarAlignmentAssistant::PAH_IDLE);
    fake.report(-1, 40, IPS_OK);
    QVERIFY2(!state->getMeridianStatusText().contains("no target"), qPrintable(state->getMeridianStatusText()));
    module.paaStageChanged(PolarAlignmentAssistant::PAH_FIND_CP);
    fake.report(-1, 40, IPS_OK);
    QVERIFY2(state->getMeridianStatusText().contains("no target"), qPrintable(state->getMeridianStatusText()));
}

// The mount parks when the countdown ends, and not before
void TestMount::testAutoPark()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(2));
    module.setAutoParkEnabled(true);
    QSignalSpy spy(&module, &Ekos::Mount::autoParkCountdownUpdated);
    QVERIFY(module.autoParkEnabled());
    QVERIFY(!module.startTimerB->isEnabled());
    QVERIFY(module.stopTimerB->isEnabled());
    fake.report(0, 40, IPS_OK);
    QVERIFY(module.countdownLabel->text() != "00:00:00");
    spy.clear();
    QTest::qWait(1000);
    QVERIFY(!fake.isOn("TELESCOPE_PARK", "PARK"));

    QTRY_VERIFY_WITH_TIMEOUT(fake.isOn("TELESCOPE_PARK", "PARK"), 5000);
    QVERIFY(!module.autoParkEnabled());
    QVERIFY(module.startTimerB->isEnabled());
    QVERIFY(!module.stopTimerB->isEnabled());
    QCOMPARE(module.countdownLabel->text(), QString("00:00:00"));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QString("00:00:00"));
    QVERIFY(module.getLogText().contains("Parking timer is up."));
    QVERIFY(module.getLogText().contains("Starting auto park..."));
}

void TestMount::testAutoParkStopped()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(3600));
    module.startTimerB->click();
    QVERIFY(module.autoParkEnabled());
    fake.report(0, 40, IPS_OK);
    QVERIFY(module.countdownLabel->text() != "00:00:00");
    QSignalSpy spy(&module, &Ekos::Mount::autoParkCountdownUpdated);
    module.stopTimerB->click();
    QVERIFY(!module.autoParkEnabled());
    QVERIFY(module.startTimerB->isEnabled());
    QVERIFY(!module.stopTimerB->isEnabled());
    QCOMPARE(module.countdownLabel->text(), QString("00:00:00"));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QString("00:00:00"));

    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(1));
    module.startTimerB->click();
    module.stopTimerB->click();
    // The command for D-Bus clients, and what Ekos does when it disconnects the devices
    module.setAutoParkEnabled(true);
    module.setAutoParkEnabled(false);
    QVERIFY(!module.autoParkEnabled());
    module.setAutoParkEnabled(true);
    module.stopTimers();
    QVERIFY(!module.autoParkEnabled());
    fake.report(0, 40, IPS_OK);
    QCOMPARE(module.countdownLabel->text(), QString("00:00:00"));
    QTest::qWait(1500);
    QVERIFY(!fake.isOn("TELESCOPE_PARK", "PARK"));
}

void TestMount::testAutoParkWhenParked()
{
    FakeMount fake(&m_ClientManager, true, true);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    module.setAutoParkEnabled(true);
    QVERIFY(!module.autoParkEnabled());
    QVERIFY(module.setMount(fake.mount.get()));
    module.setAutoParkEnabled(true);
    QVERIFY(!module.autoParkEnabled());
    QVERIFY(module.getLogText().contains("Mount already parked."));

    // With "Every day", the countdown is for the next parking time
    module.setAutoParkDailyEnabled(true);
    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(1));
    module.setAutoParkEnabled(true);
    QVERIFY(module.autoParkEnabled());
    // A mount that is parked when the countdown ends gets no park command: it might unpark
    fake.base.getSwitch("TELESCOPE_PARK").reset();
    QSignalSpy spy(&module, &Ekos::Mount::autoParkCountdownUpdated);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 5000);
    QVERIFY(!fake.isOn("TELESCOPE_PARK", "PARK"));
}

void TestMount::testAutoParkWhileMoving_data()
{
    QTest::addColumn<QString>("element");
    QTest::addColumn<IPState>("state");
    QTest::addColumn<bool>("everyDay");
    QTest::addColumn<bool>("parkSent");

    QTest::newRow("parking") << "PARK" << IPS_BUSY << false << false;
    QTest::newRow("parking, every day") << "PARK" << IPS_BUSY << true << false;
    QTest::newRow("unparking") << "UNPARK" << IPS_BUSY << false << true;
    QTest::newRow("parking aborted") << "UNPARK" << IPS_OK << false << true;
    QTest::newRow("parking failed") << "UNPARK" << IPS_ALERT << false << true;
}

// Something else, such as the scheduler, parks the mount during the countdown. A second park command would abort that.
// A mount that is not on its way to the parking position still gets the command.
void TestMount::testAutoParkWhileMoving()
{
    QFETCH(QString, element);
    QFETCH(IPState, state);
    QFETCH(bool, everyDay);
    QFETCH(bool, parkSent);

    ClientManager manager;
    ObservatoryTest::RecordingServer server;
    QVERIFY(server.start(&manager));
    FakeMount fake(&manager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    module.setAutoParkDailyEnabled(everyDay);
    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(1));
    module.setAutoParkEnabled(true);
    QVERIFY(module.autoParkEnabled());

    fake.reportPark("PARK", IPS_BUSY);
    if (element != "PARK")
        fake.reportPark(element.toLatin1().constData(), state);
    server.commands();
    QTRY_VERIFY_WITH_TIMEOUT(module.getLogText().contains("Parking timer is up."), 5000);
    QCOMPARE(server.commands().value("TELESCOPE_PARK"), parkSent ? 1 : 0);
    QCOMPARE(module.getLogText().contains("Starting auto park..."), parkSent);
    // The countdown for the next day runs in any case
    QCOMPARE(module.autoParkEnabled(), everyDay);
    if (!parkSent)
    {
        fake.reportPark("PARK", IPS_OK);
        QVERIFY(fake.mount->isParked());
    }
}

void TestMount::testAutoParkEveryDay_data()
{
    QTest::addColumn<int>("clockAhead");

    // Qt ends a timer of more than 20 s up to half a second early or late
    QTest::newRow("countdown ends late") << 1300;
    QTest::newRow("countdown ends on time") << 1000;
    QTest::newRow("countdown ends early") << 700;
}

// With "Every day", the mount parks once, and the countdown for the next day starts.
// A second park command while the mount parks would abort parking.
void TestMount::testAutoParkEveryDay()
{
    QFETCH(int, clockAhead);

    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));

    auto data = KStarsData::Instance();
    module.setAutoParkDailyEnabled(true);
    module.setAutoParkStartup(data->lt().time().addSecs(1));
    module.setAutoParkEnabled(true);
    // The clock of the test stands still: set it to what it shows when the countdown ends
    data->changeDateTime(KStarsDateTime(data->ut().addMSecs(clockAhead)));
    QTRY_VERIFY_WITH_TIMEOUT(fake.isOn("TELESCOPE_PARK", "PARK"), 5000);

    fake.base.getSwitch("TELESCOPE_PARK").reset();
    QTest::qWait(1500);
    QVERIFY(!fake.isOn("TELESCOPE_PARK", "PARK"));
    QVERIFY(module.autoParkEnabled());

    // The next countdown takes about a day
    QSignalSpy spy(&module, &Ekos::Mount::autoParkCountdownUpdated);
    fake.report(0, 40, IPS_OK);
    QCOMPARE(spy.count(), 1);
    const QString left = spy.at(0).at(0).toString();
    QVERIFY2(left.startsWith("23:59:"), qPrintable(left));
}

void TestMount::testAutoParkEveryDayStarts_data()
{
    QTest::addColumn<bool>("parked");
    QTest::addColumn<bool>("readyFirst");

    QTest::newRow("mount is unparked later") << true << true;
    QTest::newRow("mount is already unparked") << false << true;
    QTest::newRow("mount is already unparked, ready later") << false << false;
}

// With "Every day", the countdown starts by itself as soon as there is an unparked mount
void TestMount::testAutoParkEveryDayStarts()
{
    QFETCH(bool, parked);
    QFETCH(bool, readyFirst);

    Options::setParkEveryDay(true);
    FakeMount fake(&m_ClientManager, true, parked);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    // The module tries to start the countdown when it is created, before it has a mount
    QTest::qWait(300);
    QVERIFY(!module.autoParkEnabled());
    if (!readyFirst)
        fake.reconnect();
    QCOMPARE(fake.mount->isReady(), readyFirst);
    QVERIFY(module.setMount(fake.mount.get()));
    // Ekos loads the parking time of the optical train after it has set the mount
    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(3600));
    if (parked)
    {
        QTest::qWait(300);
        QVERIFY(!module.autoParkEnabled());
        fake.reportPark("UNPARK", IPS_OK);
    }
    QTRY_VERIFY_WITH_TIMEOUT(module.autoParkEnabled(), 2000);

    QSignalSpy spy(&module, &Ekos::Mount::autoParkCountdownUpdated);
    fake.report(0, 40, IPS_OK);
    QCOMPARE(spy.count(), 1);
    const QString left = spy.at(0).at(0).toString();
    QVERIFY2(left.startsWith("00:59:") || left == "01:00:00", qPrintable(left));
}

// Nothing is left to park, and nothing crashes, when the mount is gone at the parking time
void TestMount::testAutoParkMountRemoved()
{
    auto fake = std::make_unique<FakeMount>(&m_ClientManager);
    QVERIFY(fake->waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake->mount.get()));
    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(1));
    module.setAutoParkEnabled(true);
    module.removeDevice(fake->generic);
    fake.reset();
    QTRY_VERIFY_WITH_TIMEOUT(!module.autoParkEnabled(), 5000);
}

void TestMount::testAutoParkWarnings_data()
{
    QTest::addColumn<bool>("everyDay");
    QTest::addColumn<int>("hours");
    QTest::addColumn<bool>("caution");
    QTest::addColumn<bool>("farAway");

    QTest::newRow("in an hour") << false << 1 << true << false;
    QTest::newRow("in 13 hours") << false << 13 << true << true;
    QTest::newRow("every day, in 13 hours") << true << 13 << false << false;
}

// The log warns about a parking time that is far away, which may be a mistake, and about the scheduler
void TestMount::testAutoParkWarnings()
{
    QFETCH(bool, everyDay);
    QFETCH(int, hours);
    QFETCH(bool, caution);
    QFETCH(bool, farAway);

    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    module.setAutoParkDailyEnabled(everyDay);
    module.setAutoParkStartup(KStarsData::Instance()->lt().time().addSecs(hours * 3600));
    module.setAutoParkEnabled(true);

    QVERIFY(module.autoParkEnabled());
    const QString log = module.getLogText();
    QCOMPARE(log.contains("do not use Auto Park while scheduler is active"), caution);
    QCOMPARE(log.contains("more than 12 hours away"), farAway);
}

// Settings from a profile, a D-Bus client or EkosLive reach the boxes and the options
void TestMount::testSettings()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.addTimeSource(fake.generic));
    QVERIFY(!module.addTimeSource(fake.generic));
    QSignalSpy spy(&module, &Ekos::Mount::settingsUpdated);

    const QVariantMap settings
    {
        {"minimumAltLimit", 33.0}, {"enableHaLimit", true}, {"parkEveryDay", false},
        {"autoParkTime", "05:06:07"}, {"timeSource", "Fake Mount"}
    };
    module.setAllSettings(settings);
    QCOMPARE(module.altitudeLimits().at(0), 33.0);
    QVERIFY(module.hourAngleLimitEnabled());
    QCOMPARE(module.autoParkTime->time(), QTime(5, 6, 7));
    QCOMPARE(module.timeSource->currentText(), QString("Fake Mount"));
    QCOMPARE(Options::minimumAltLimit(), 33.0);
    QVERIFY(Options::enableHaLimit());
    QCOMPARE(Options::timeSource(), QString("Fake Mount"));
    QCOMPARE(spy.count(), 1);
    const auto all = module.getAllSettings();
    for (auto &key : settings.keys())
        QCOMPARE(all.value(key), settings.value(key));

    // The same value again leaves a box as it is, the other value changes it
    module.setAllSettings({{"enableHaLimit", true}});
    QVERIFY(module.hourAngleLimitEnabled());
    module.setAllSettings({{"enableHaLimit", false}});
    QVERIFY(!module.hourAngleLimitEnabled());

    // A change by the user is saved
    spy.clear();
    module.minimumAltLimit->setValue(25);
    Q_EMIT module.minimumAltLimit->editingFinished();
    QCOMPARE(Options::minimumAltLimit(), 25.0);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 3000);
    QCOMPARE(spy.at(0).at(0).toMap().value("minimumAltLimit").toDouble(), 25.0);

    Options::setTimeSource("KStars");
}

// The module starts with the saved settings
void TestMount::testSavedSettings()
{
    Options::setEnableAltitudeLimits(true);
    Options::setMinimumAltLimit(12);
    Options::setMaximumAltLimit(72);
    Options::setMaximumHaLimit(0.5);
    Options::setExecuteMeridianFlip(true);
    Options::setMeridianFlipOffsetDegrees(4);
    Ekos::Mount module;
    Options::setMeridianFlipOffsetDegrees(0);

    QVERIFY(module.altitudeLimitsEnabled());
    QCOMPARE(module.altitudeLimits(), QList<double>({12, 72}));
    QVERIFY(!module.hourAngleLimitEnabled());
    QCOMPARE(module.hourAngleLimit(), 0.5);
    QVERIFY(module.meridianFlipEnabled());
    QCOMPARE(module.meridianFlipValue(), 4.0);
    QVERIFY(module.getMeridianFlipState()->isEnabled());
    QCOMPARE(module.getMeridianFlipState()->getOffset(), 4.0);
    const auto all = module.getAllSettings();
    QCOMPARE(all.value("minimumAltLimit").toDouble(), 12.0);
    QVERIFY(all.value("enableAltitudeLimits").toBool());

    // A change by the user is saved
    module.enableAltitudeLimits->click();
    QVERIFY(!Options::enableAltitudeLimits());
    module.minimumAltLimit->setValue(25);
    Q_EMIT module.minimumAltLimit->editingFinished();
    QCOMPARE(Options::minimumAltLimit(), 25.0);
}

// Messages of the driver are added to the log of the module
void TestMount::testLog()
{
    FakeMount fake(&m_ClientManager);
    QVERIFY(fake.waitUntilReady());
    Ekos::Mount module;
    QVERIFY(module.setMount(fake.mount.get()));
    fake.base.addMessage("Hello from the driver");

    QSignalSpy spy(&module, &Ekos::Mount::newLog);
    module.updateLog(0);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QString("Hello from the driver"));
    QVERIFY(module.getLogText().contains("Hello from the driver"));
    spy.clear();
    module.setMeridianFlipValues(true, 0);
    module.paaStageChanged(Ekos::PolarAlignmentAssistant::PAH_FIRST_CAPTURE);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QString("Meridian flip set inactive during polar alignment."));
    module.clearLog();
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(1).at(0).toString(), QString());
    QVERIFY(module.getLogText().isEmpty());
}

QTEST_MAIN(TestMount)

#include "test_mount.moc"
