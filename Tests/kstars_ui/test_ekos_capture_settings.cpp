/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "config-kstars.h"

#include "ekos/capture/camera.h"
#include "ekos/capture/cameraprocess.h"
#include "ekos/capture/capturedeviceadaptor.h"
#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indicamera.h"
#include "indi/indistd.h"
#include "kstars.h"
#include "kstarsdata.h"
#include "Options.h"

#include <parentdevice.h>

#include "../testhelpers.h"

#include <QPointer>
#include <QTest>

/**
 * @brief The gain and offset Capture takes frames with, when it loads the settings of the optical train before it
 * knows the camera's gain and offset ranges.
 *
 * The camera is a device that no INDI server sends, so the test decides when Capture learns the ranges. Saving
 * the settings needs the KStars user database, so the test creates its own KStars instance.
 */
class TestEkosCaptureSettings : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testSettingsBeforeCameraRange_data();
        void testSettingsBeforeCameraRange();

    private:
        QSharedPointer<ISD::GenericDevice> createGainDevice(const QString &name);

        ClientManager m_ClientManager;
        QList<QSharedPointer<INDI::ParentDevice>> m_BaseDevices;
};

void TestEkosCaptureSettings::initTestCase()
{
    KTEST_BEGIN();

    // The UI tests use the resources of the application, not a user-customized file
    KStars::setResourceFile(":/kxmlgui5/kstars/kstarsui.rc");
    // The startup wizard is a modal dialog, which this test does not handle
    Options::setRunStartupWizard(false);

    QVERIFY(KStars::createInstance(true, false, QString()) != nullptr);
    QVERIFY(!KStars::Instance()->isLoading());
}

void TestEkosCaptureSettings::cleanupTestCase()
{
    QPointer<KStars> instance(KStars::Instance());
    if (instance)
        instance->close();
    QTRY_VERIFY_WITH_TIMEOUT(instance.isNull(), 30000);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    KTEST_END();
}

// Create an INDI camera, not connected to any server, with gain and offset properties as the CCD Simulator has them
QSharedPointer<ISD::GenericDevice> TestEkosCaptureSettings::createGainDevice(const QString &name)
{
    QSharedPointer<INDI::ParentDevice> baseDevice(new INDI::ParentDevice(INDI::ParentDevice::Valid));
    baseDevice->setDeviceName(name.toLatin1().constData());

    INDI::PropertyNumber gain(1);
    gain[0].fill("GAIN", "Gain", "%.f", 0, 300, 1, 90);
    gain.fill(name.toLatin1().constData(), "CCD_GAIN", "Gain", "Main Control", IP_RW, 60, IPS_IDLE);
    baseDevice->registerProperty(gain);

    INDI::PropertyNumber offset(1);
    offset[0].fill("OFFSET", "Offset", "%.f", 0, 6000, 1, 0);
    offset.fill(name.toLatin1().constData(), "CCD_OFFSET", "Offset", "Main Control", IP_RW, 60, IPS_IDLE);
    baseDevice->registerProperty(offset);

    // The device info only keeps a copy of the base device, which shares the properties
    m_BaseDevices.append(baseDevice);

    QSharedPointer<DriverInfo> driver(new DriverInfo(name));
    QSharedPointer<DeviceInfo> deviceInfo(new DeviceInfo(driver, *baseDevice));
    return QSharedPointer<ISD::GenericDevice>(new ISD::GenericDevice(deviceInfo, &m_ClientManager));
}

void TestEkosCaptureSettings::testSettingsBeforeCameraRange_data()
{
    QTest::addColumn<QString>("key");
    QTest::addColumn<double>("saved");
    QTest::addColumn<double>("expected");

    // "--" is saved as the value one step below the camera's minimum, and means: leave the gain as it is
    QTest::newRow("gain --") << "captureGainN" << -1.0 << -1.0;
    QTest::newRow("gain 50") << "captureGainN" << 50.0 << 50.0;
    QTest::newRow("offset --") << "captureOffsetN" << -1.0 << -1.0;
    QTest::newRow("offset 20") << "captureOffsetN" << 20.0 << 20.0;
}

// Capture loads the settings of the optical train as soon as the camera is there, and may do so before it has
// read the camera's gain and offset ranges. The saved values must still be the ones the frames are taken with.
void TestEkosCaptureSettings::testSettingsBeforeCameraRange()
{
    QFETCH(QString, key);
    QFETCH(double, saved);
    QFETCH(double, expected);

    Ekos::Camera camera(0, false);
    auto device = createGainDevice("Gain Camera");
    ISD::Camera isdCamera(device.get());
    QVERIFY(camera.process()->setCamera(&isdCamera));
    camera.devices()->setActiveChip(isdCamera.getChip(ISD::CameraChip::PRIMARY_CCD));

    // the settings arrive while the camera has its properties, but Capture does not know their ranges yet
    camera.setAllSettings({{key, saved}});

    // the camera processes its properties, and Capture reads the ranges from them
    auto baseDevice = m_BaseDevices.last();
    isdCamera.registerProperty(baseDevice->getProperty("CCD_GAIN"));
    isdCamera.registerProperty(baseDevice->getProperty("CCD_OFFSET"));
    QVERIFY(isdCamera.hasGain());
    QVERIFY(isdCamera.hasOffset());
    Q_EMIT camera.process()->refreshCameraSettings();

    // the gain or offset the next frame is taken with: -1 leaves the camera's own value
    const double value = (key == "captureGainN") ? camera.getGain() : camera.getOffset();
    QCOMPARE(value, expected);

    QVERIFY(camera.process()->setCamera(nullptr));
}

QTEST_MAIN(TestEkosCaptureSettings)

#include "test_ekos_capture_settings.moc"
