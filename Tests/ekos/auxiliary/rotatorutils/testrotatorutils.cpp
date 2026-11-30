/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/auxiliary/rotatorutils.h"
#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indimount.h"
#include "indi/indistd.h"
#include "kstarsdata.h"
#include "ksutils.h"

#include <parentdevice.h>

#include "../../../testhelpers.h"

#include <QTest>

#include <cmath>
#include <memory>

class TestRotatorUtils : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void init();
        void cleanup();

        void testImageFlipFollowsMountPierSide_data();
        void testImageFlipFollowsMountPierSide();
        void testImageFlipWithPierSideReportedBeforeConnect();
        void testImageFlipAfterMeridianFlip();
        void testPreserveRotatorTargetForSameSideImage();

    private:
        void setMountPierSide(ISD::Mount::PierSide side);

        ClientManager m_ClientManager;
        QSharedPointer<ISD::GenericDevice> m_Device;
        std::unique_ptr<ISD::Mount> m_Mount;
        INDI::PropertySwitch m_PierSide {2};
        bool m_PierSideRegistered {false};
};

void TestRotatorUtils::initTestCase()
{
    KTEST_BEGIN();
    QVERIFY(KStarsData::Create() != nullptr);
}

void TestRotatorUtils::cleanupTestCase()
{
    KTEST_END();
}

void TestRotatorUtils::init()
{
    QSharedPointer<DriverInfo> driver(new DriverInfo("Test Mount"));
    INDI::ParentDevice baseDevice(INDI::ParentDevice::Valid);
    baseDevice.setDeviceName("Test Mount");
    QSharedPointer<DeviceInfo> deviceInfo(new DeviceInfo(driver, baseDevice));
    m_Device.reset(new ISD::GenericDevice(deviceInfo, &m_ClientManager));
    m_Mount.reset(new ISD::Mount(m_Device.get()));

    m_PierSide[0].fill("PIER_WEST", "West (pointing east)", ISS_OFF);
    m_PierSide[1].fill("PIER_EAST", "East (pointing west)", ISS_OFF);
    m_PierSide.fill("Test Mount", "TELESCOPE_PIER_SIDE", "Pier Side", "Main Control", IP_RO, ISR_ATMOST1, 60, IPS_IDLE);
    m_PierSideRegistered = false;

    // Calibrated on the west side, as RotatorUtils assumes
    auto utils = RotatorUtils::Instance();
    utils->setMount(nullptr);
    utils->setAltAz(false);
    utils->updatePierSide(ISD::Mount::PIER_WEST);
    utils->setImagePierside(ISD::Mount::PIER_UNKNOWN);
    utils->setReversed(false);
    utils->revertParity();
    utils->updateOffset(0);
}

void TestRotatorUtils::cleanup()
{
    // RotatorUtils is a singleton, it must not keep the mount of a finished test
    RotatorUtils::Instance()->setMount(nullptr);
    m_Mount.reset();
    m_Device.reset();
}

void TestRotatorUtils::setMountPierSide(ISD::Mount::PierSide side)
{
    m_PierSide[0].setState(side == ISD::Mount::PIER_WEST ? ISS_ON : ISS_OFF);
    m_PierSide[1].setState(side == ISD::Mount::PIER_EAST ? ISS_ON : ISS_OFF);
    if (m_PierSideRegistered)
        m_Mount->processSwitch(m_PierSide);
    else
    {
        m_Mount->registerProperty(m_PierSide);
        m_PierSideRegistered = true;
    }
    QCOMPARE(m_Mount->pierSide(), side);
}

void TestRotatorUtils::testImageFlipFollowsMountPierSide_data()
{
    QTest::addColumn<int>("mountSide");
    QTest::addColumn<int>("imageSide");
    QTest::addColumn<bool>("flipped");

    QTest::newRow("east-east") << int(ISD::Mount::PIER_EAST) << int(ISD::Mount::PIER_EAST) << false;
    QTest::newRow("west-west") << int(ISD::Mount::PIER_WEST) << int(ISD::Mount::PIER_WEST) << false;
    QTest::newRow("east-west") << int(ISD::Mount::PIER_EAST) << int(ISD::Mount::PIER_WEST) << true;
    QTest::newRow("west-east") << int(ISD::Mount::PIER_WEST) << int(ISD::Mount::PIER_EAST) << true;
    // Without a known side on either end the flip cannot be told
    QTest::newRow("east-unknown") << int(ISD::Mount::PIER_EAST) << int(ISD::Mount::PIER_UNKNOWN) << false;
    QTest::newRow("unknown-west") << int(ISD::Mount::PIER_UNKNOWN) << int(ISD::Mount::PIER_WEST) << false;
    QTest::newRow("unknown-east") << int(ISD::Mount::PIER_UNKNOWN) << int(ISD::Mount::PIER_EAST) << false;
}

void TestRotatorUtils::testImageFlipFollowsMountPierSide()
{
    QFETCH(int, mountSide);
    QFETCH(int, imageSide);
    QFETCH(bool, flipped);

    auto utils = RotatorUtils::Instance();
    utils->setMount(m_Mount.get());
    if (mountSide != ISD::Mount::PIER_UNKNOWN)
        setMountPierSide(static_cast<ISD::Mount::PierSide>(mountSide));
    utils->setImagePierside(static_cast<ISD::Mount::PierSide>(imageSide));

    QCOMPARE(utils->checkImageFlip(), flipped);
}

void TestRotatorUtils::testImageFlipWithPierSideReportedBeforeConnect()
{
    // The mount connects first and reports pier side EAST before the rotator and its train are
    // set up, so RotatorUtils never sees that pierSideChanged().
    setMountPierSide(ISD::Mount::PIER_EAST);
    auto utils = RotatorUtils::Instance();
    utils->setMount(m_Mount.get());

    // An image from the same EAST side, as loaded by Load & Slew or a scheduler FITS job,
    // is not flipped.
    utils->setImagePierside(ISD::Mount::PIER_EAST);
    QVERIFY(!utils->checkImageFlip());

    utils->setImagePierside(ISD::Mount::PIER_WEST);
    QVERIFY(utils->checkImageFlip());
}

void TestRotatorUtils::testImageFlipAfterMeridianFlip()
{
    auto utils = RotatorUtils::Instance();
    utils->setMount(m_Mount.get());
    setMountPierSide(ISD::Mount::PIER_WEST);
    utils->setImagePierside(ISD::Mount::PIER_WEST);
    QVERIFY(!utils->checkImageFlip());

    // The mount flips to EAST: the WEST image is now from the other side
    setMountPierSide(ISD::Mount::PIER_EAST);
    QVERIFY(utils->checkImageFlip());

    utils->setImagePierside(ISD::Mount::PIER_EAST);
    QVERIFY(!utils->checkImageFlip());
}

void TestRotatorUtils::testPreserveRotatorTargetForSameSideImage()
{
    // The reported setup: camera PA 0.4° at raw rotator angle 27.09°, mount on EAST all night,
    // and the mount reported EAST before the rotator was set up.
    const double rawAngle = 27.09;
    const double imagePA = 0.4;

    setMountPierSide(ISD::Mount::PIER_EAST);
    auto utils = RotatorUtils::Instance();
    utils->setMount(m_Mount.get());
    utils->updateOffset(utils->calcOffsetAngle(rawAngle, imagePA));
    QVERIFY(std::abs(KSUtils::rangePA(utils->calcCameraAngle(rawAngle, false) - imagePA)) < 1e-9);

    // Load & Slew with "Preserve rotator angle" turns the target PA by 180° only for an image
    // from the other pier side (see Align::updateProperty()).
    utils->setImagePierside(ISD::Mount::PIER_EAST);
    double targetPA = imagePA;
    if (utils->checkImageFlip())
        targetPA = utils->calcCameraAngle(utils->calcRotatorAngle(targetPA), true);

    // The rotator stays where it is, it is not sent to 207.09°
    const double commanded = utils->calcRotatorAngle(targetPA);
    QVERIFY2(std::abs(KSUtils::rangePA(commanded - rawAngle)) < 1e-9,
             qPrintable(QString("commanded raw angle %1").arg(commanded)));
}

QTEST_MAIN(TestRotatorUtils)

#include "testrotatorutils.moc"
