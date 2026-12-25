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
 * rotation. The timer had no context object, so if Ekos stopped (deleting Align and its assistant) while it
 * was pending, it ran on the deleted assistant (AddressSanitizer: heap-use-after-free).
 *
 * Align needs the KStars main window, so the test creates its own KStars instance. No INDI server is used:
 * the mount is a device that no server sends.
 */
class TestEkosAlignTimers : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testPolarAlignmentSettles();
        void testPolarAlignmentSettleAfterAlignDeleted();

    private:
        static void rotateFirstPolarAlignmentStep(Ekos::Align *align, ISD::Mount *mount);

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

QTEST_MAIN(TestEkosAlignTimers)

#include "test_ekos_align_timers.moc"
