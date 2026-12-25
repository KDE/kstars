/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "auxiliary/profileinfo.h"
#include "ekos/align/align.h"
#include "ekos/align/polaralignmentassistant.h"
#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indimount.h"
#include "indi/indistd.h"
#include "kstars.h"
#include "Options.h"

#include <basedevice.h>
#include <parentdevice.h>

#include "../testhelpers.h"

#include <QCheckBox>
#include <QComboBox>
#include <QPointer>
#include <QSpinBox>
#include <QTest>

/**
 * @brief Delayed steps of the Align module that run from single-shot timers.
 *
 * The polar alignment assistant starts the next capture from a timer when the mount has settled after a
 * rotation, and Align checks again from a timer whether a rotator that reported a wrong angle has really
 * stopped. Neither timer had a context object, so if Ekos stopped (deleting Align and its assistant) while
 * one was pending, it ran on the deleted object (AddressSanitizer: heap-use-after-free).
 *
 * Align needs the KStars main window, so the test creates its own KStars instance. No INDI server is used:
 * the mount is a device that no server sends, and the rotator angle is a property the test makes.
 */
class TestEkosAlignTimers : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testPolarAlignmentSettles();
        void testPolarAlignmentSettleAfterAlignDeleted();
        void testRotatorRecheck();
        void testRotatorRecheckAfterAlignDeleted();

    private:
        static void rotateFirstPolarAlignmentStep(Ekos::Align *align, ISD::Mount *mount);
        static INDI::PropertyNumber rotatorAngle(double angle);
        static void startManualRotation(Ekos::Align *align);

        QSharedPointer<ProfileInfo> m_Profile;
        ClientManager m_ClientManager;
        QSharedPointer<INDI::ParentDevice> m_MountBase;
        QSharedPointer<ISD::GenericDevice> m_MountDevice;
};

void TestEkosAlignTimers::initTestCase()
{
    KTEST_BEGIN();

    // The UI tests use the resources of the application, not a user-customized file
    KStars::setResourceFile(":/kxmlgui5/kstars/kstarsui.rc");
    // The startup wizard is a modal dialog, which this test does not handle
    Options::setRunStartupWizard(false);

    QVERIFY(KStars::createInstance(true, false, QString()) != nullptr);
    QVERIFY(!KStars::Instance()->isLoading());

    m_Profile.reset(new ProfileInfo(0, QStringLiteral("Align timers test")));

    // A mount with no properties: commands to it are dropped
    m_MountBase.reset(new INDI::ParentDevice(INDI::ParentDevice::Valid));
    m_MountBase->setDeviceName("Test Mount");
    QSharedPointer<DriverInfo> driver(new DriverInfo(QStringLiteral("Test Mount")));
    QSharedPointer<DeviceInfo> deviceInfo(new DeviceInfo(driver, *m_MountBase));
    m_MountDevice.reset(new ISD::GenericDevice(deviceInfo, &m_ClientManager));
}

void TestEkosAlignTimers::cleanupTestCase()
{
    QPointer<KStars> instance(KStars::Instance());
    if (instance)
        instance->close();
    QTRY_VERIFY_WITH_TIMEOUT(instance.isNull(), 30000);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    KTEST_END();
}

// Polar alignment in its first rotation, with the mount reporting that it has turned far enough. The
// assistant stops the mount, and starts the next capture when the mount has settled (at least 2 s).
void TestEkosAlignTimers::rotateFirstPolarAlignmentStep(Ekos::Align *align, ISD::Mount *mount)
{
    auto assistant = align->findChild<Ekos::PolarAlignmentAssistant *>();
    QVERIFY(assistant != nullptr);
    assistant->findChild<QCheckBox *>("pAHManualSlew")->setChecked(false);
    assistant->findChild<QComboBox *>("pAHDirection")->setCurrentIndex(0); // west
    assistant->findChild<QSpinBox *>("pAHRotation")->setValue(30);

    assistant->setCurrentTelescope(mount);
    assistant->setPAHStage(Ekos::PolarAlignmentAssistant::PAH_FIRST_ROTATE);
    // 40 degrees west of where it started
    assistant->processMountRotation(dms(320.0), 0);
    QCOMPARE(assistant->getPAHStage(), Ekos::PolarAlignmentAssistant::PAH_FIRST_SETTLE);
}

void TestEkosAlignTimers::testPolarAlignmentSettles()
{
    ISD::Mount mount(m_MountDevice.get());
    Ekos::Align align(m_Profile);
    rotateFirstPolarAlignmentStep(&align, &mount);
    if (QTest::currentTestFailed())
        return;

    auto assistant = align.findChild<Ekos::PolarAlignmentAssistant *>();
    QTRY_COMPARE_WITH_TIMEOUT(assistant->getPAHStage(), Ekos::PolarAlignmentAssistant::PAH_SECOND_CAPTURE, 5000);
}

void TestEkosAlignTimers::testPolarAlignmentSettleAfterAlignDeleted()
{
    ISD::Mount mount(m_MountDevice.get());
    QPointer<Ekos::Align> align(new Ekos::Align(m_Profile));
    rotateFirstPolarAlignmentStep(align, &mount);
    if (QTest::currentTestFailed())
        return;

    // Ekos stops while the mount settles
    delete align;
    QVERIFY(align.isNull());
    // longer than the settling time
    QTest::qWait(3000);
}

INDI::PropertyNumber TestEkosAlignTimers::rotatorAngle(double angle)
{
    INDI::PropertyNumber property(1);
    property[0].fill("ANGLE", "Angle", "%.2f", 0, 360, 0, angle);
    property.fill("Test Rotator", "ABS_ROTATOR_ANGLE", "Angle", "Main Control", IP_RW, 60, IPS_OK);
    return property;
}

// Ask Align to turn the camera, by hand since there is no rotator, to 90 degrees from 0.
void TestEkosAlignTimers::startManualRotation(Ekos::Align *align)
{
    Options::setAstrometryUseRotator(true);
    align->setTargetPositionAngle(90);
    QVERIFY(align->checkIfRotationRequired());
    QCOMPARE(align->status(), Ekos::ALIGN_ROTATING);
}

// A rotator that reports it has stopped at the wrong angle fails the alignment, after Align has checked
// again 300 ms later.
void TestEkosAlignTimers::testRotatorRecheck()
{
    Ekos::Align align(m_Profile);
    startManualRotation(&align);
    if (QTest::currentTestFailed())
        return;

    INDI::PropertyNumber angle = rotatorAngle(0);
    align.updateProperty(angle);
    QCOMPARE(align.status(), Ekos::ALIGN_ROTATING);
    QTRY_COMPARE_WITH_TIMEOUT(align.status(), Ekos::ALIGN_FAILED, 2000);
}

void TestEkosAlignTimers::testRotatorRecheckAfterAlignDeleted()
{
    QPointer<Ekos::Align> align(new Ekos::Align(m_Profile));
    startManualRotation(align);
    if (QTest::currentTestFailed())
        return;

    INDI::PropertyNumber angle = rotatorAngle(0);
    align->updateProperty(angle);

    // Ekos stops before Align checks again
    delete align;
    QVERIFY(align.isNull());
    // longer than the 300 ms delay
    QTest::qWait(600);
}

QTEST_MAIN(TestEkosAlignTimers)

#include "test_ekos_align_timers.moc"
