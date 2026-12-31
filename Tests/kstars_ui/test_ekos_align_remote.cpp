/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "auxiliary/profileinfo.h"
#include "ekos/align/align.h"
#include "ekos/align/remoteastrometryparser.h"
#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indistd.h"
#include "kstars.h"
#include "Options.h"

#include <basedevice.h>
#include <parentdevice.h>

#include "../testhelpers.h"

#include <QPointer>
#include <QTest>

/**
 * @brief The remote solver of the Align module, which solves with the INDI Astrometry driver.
 *
 * - The solver options KStars generates must reach the driver. They were set on a copy of the text element, so
 *   the driver got its own options back with every solve.
 * - The detected parity must be sent the way solve-field accepts it: pos or neg.
 * - A failed remote solve must fail Align. With the dynamic threshold on, Align asked the internal solver for its
 *   star count, but the internal solver does not exist when only the remote one was used, and KStars crashed.
 *
 * Align needs the KStars main window, so the test creates its own KStars instance. No INDI server is used: the
 * Astrometry driver is a device that no server sends, and commands to it are dropped.
 */
class TestEkosAlignRemote : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void init();

        void testOptionsReachDriver();
        void testParityOption_data();
        void testParityOption();
        void testFailedSolve_data();
        void testFailedSolve();

    private:
        QString driverText(const char *element) const;

        QSharedPointer<ProfileInfo> m_Profile;
        ClientManager m_ClientManager;
        QSharedPointer<INDI::ParentDevice> m_AstrometryBase;
        QSharedPointer<ISD::GenericDevice> m_AstrometryDevice;
};

void TestEkosAlignRemote::initTestCase()
{
    KTEST_BEGIN();

    // The UI tests use the resources of the application, not a user-customized file
    KStars::setResourceFile(":/kxmlgui5/kstars/kstarsui.rc");
    // The startup wizard is a modal dialog, which this test does not handle
    Options::setRunStartupWizard(false);

    QVERIFY(KStars::createInstance(true, false, QString()) != nullptr);
    QVERIFY(!KStars::Instance()->isLoading());

    m_Profile.reset(new ProfileInfo(0, QStringLiteral("Align remote test")));
}

void TestEkosAlignRemote::cleanupTestCase()
{
    QPointer<KStars> instance(KStars::Instance());
    if (instance)
        instance->close();
    QTRY_VERIFY_WITH_TIMEOUT(instance.isNull(), 30000);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    KTEST_END();
}

// A new Astrometry driver for each test, with the properties the remote solver uses
void TestEkosAlignRemote::init()
{
    m_AstrometryDevice.reset();
    m_AstrometryBase.reset(new INDI::ParentDevice(INDI::ParentDevice::Valid));
    m_AstrometryBase->setDeviceName("Test Astrometry");

    INDI::PropertyText settings(2);
    settings[0].fill("ASTROMETRY_SETTINGS_BINARY", "Solver", "/opt/astrometry/bin/solve-field");
    settings[1].fill("ASTROMETRY_SETTINGS_OPTIONS", "Options", "--driver-default");
    settings.fill("Test Astrometry", "ASTROMETRY_SETTINGS", "Settings", "Main Control", IP_RW, 60, IPS_IDLE);
    m_AstrometryBase->registerProperty(settings);

    INDI::PropertySwitch solver(2);
    solver[0].fill("ASTROMETRY_SOLVER_ENABLE", "Enable", ISS_OFF);
    solver[1].fill("ASTROMETRY_SOLVER_DISABLE", "Disable", ISS_ON);
    solver.fill("Test Astrometry", "ASTROMETRY_SOLVER", "Solver", "Main Control", IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
    m_AstrometryBase->registerProperty(solver);

    QSharedPointer<DriverInfo> driver(new DriverInfo(QStringLiteral("Test Astrometry")));
    QSharedPointer<DeviceInfo> deviceInfo(new DeviceInfo(driver, *m_AstrometryBase));
    m_AstrometryDevice.reset(new ISD::GenericDevice(deviceInfo, &m_ClientManager));
}

QString TestEkosAlignRemote::driverText(const char *element) const
{
    auto settings = m_AstrometryBase->getText("ASTROMETRY_SETTINGS");
    auto text = settings.findWidgetByName(element);
    return text ? QString(text->getText()) : QString();
}

void TestEkosAlignRemote::testOptionsReachDriver()
{
    Options::setAstrometryDetectParity(false);

    Ekos::Align align(m_Profile);
    Ekos::RemoteAstrometryParser parser;
    parser.setAlign(&align);
    parser.setAstrometryDevice(m_AstrometryDevice);

    QVERIFY(parser.sendArgs({"-O", "--no-plots", "-L", "2.4", "-H", "3.6", "-u", "app", "--fits-image --uniformize 0"}));
    QCOMPARE(driverText("ASTROMETRY_SETTINGS_OPTIONS"),
             QString("-O --no-plots -L 2.4 -H 3.6 -u app --fits-image --uniformize 0"));
    // The solver is a setting of the remote computer
    QCOMPARE(driverText("ASTROMETRY_SETTINGS_BINARY"), QString("/opt/astrometry/bin/solve-field"));
}

void TestEkosAlignRemote::testParityOption_data()
{
    QTest::addColumn<bool>("detectParity");
    QTest::addColumn<double>("reported"); // By the driver, for the last solution
    QTest::addColumn<QStringList>("args");
    QTest::addColumn<QString>("expected");

    const QStringList scale {"-O", "-L", "2.4"};
    QTest::newRow("positive") << true << 1.0 << scale << "-O -L 2.4 --parity pos";
    QTest::newRow("negative") << true << -1.0 << scale << "-O -L 2.4 --parity neg";
    QTest::newRow("unknown") << true << 0.0 << scale << "-O -L 2.4";
    QTest::newRow("detection off") << false << -1.0 << scale << "-O -L 2.4";
    QTest::newRow("blind solve") << true << -1.0 << QStringList {"-O"} << "-O";
    // Custom options are a single argument
    QTest::newRow("in custom options") << true << -1.0 << QStringList {"-O", "-L", "2.4", "--fits-image --parity pos"}
                                       << "-O -L 2.4 --fits-image --parity pos";
}

void TestEkosAlignRemote::testParityOption()
{
    QFETCH(bool, detectParity);
    QFETCH(double, reported);
    QFETCH(QStringList, args);
    QFETCH(QString, expected);
    Options::setAstrometryDetectParity(detectParity);

    Ekos::Align align(m_Profile);
    Ekos::RemoteAstrometryParser parser;
    parser.setAlign(&align);
    parser.setAstrometryDevice(m_AstrometryDevice);

    // The results only count while a solve is running
    parser.setEnabled(true);
    INDI::PropertyNumber results(1);
    results[0].fill("ASTROMETRY_RESULTS_PARITY", "Parity", "%g", -1, 1, 1, reported);
    results.fill("Test Astrometry", "ASTROMETRY_RESULTS", "Results", "Main Control", IP_RO, 60, IPS_OK);
    parser.checkResults(results);

    QVERIFY(parser.sendArgs(args));
    QCOMPARE(driverText("ASTROMETRY_SETTINGS_OPTIONS"), expected);
}

void TestEkosAlignRemote::testFailedSolve_data()
{
    QTest::addColumn<bool>("dynamicThreshold");

    QTest::newRow("fixed threshold") << false;
    QTest::newRow("dynamic threshold") << true;
}

void TestEkosAlignRemote::testFailedSolve()
{
    QFETCH(bool, dynamicThreshold);
    Options::setAstrometryDynamicThreshold(dynamicThreshold);
    // Without these constraints there is nothing to retry without
    Options::setAstrometryUseImageScale(false);
    Options::setAstrometryUsePosition(false);

    Ekos::Align align(m_Profile);
    align.setSolverMode(Ekos::Align::SOLVER_REMOTE);

    // KStars crashed here
    align.solverFailed();
    QCOMPARE(align.status(), Ekos::ALIGN_FAILED);
    // The threshold belongs to the internal solver
    QVERIFY2(!align.logText().join("\n").contains("Dynamic threshold"), qPrintable(align.logText().join("\n")));
}

QTEST_MAIN(TestEkosAlignRemote)

#include "test_ekos_align_remote.moc"
