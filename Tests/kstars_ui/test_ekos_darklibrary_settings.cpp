/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/auxiliary/darklibrary.h"
#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indicamera.h"
#include "indi/indistd.h"
#include "kstars.h"
#include "Options.h"

#include "../testhelpers.h"

#include <parentdevice.h>

#include <QPointer>
#include <QTest>

/**
 * @brief The settings of the optical train that the Dark Library builds its dark frames with.
 *
 * The camera is a device that no INDI server sends, with the gain and cooler properties of the CCD Simulator. Saving
 * the settings needs the KStars user database, so the test creates its own KStars instance.
 */
class TestEkosDarkLibrarySettings : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testSavedSettingsAfterCameraCheck_data();
        void testSavedSettingsAfterCameraCheck();
        void testNoTemperatureWithoutCooler();
        void testNoTargetTemperature_data();
        void testNoTargetTemperature();

    private:
        QSharedPointer<ISD::GenericDevice> createCamera(const QString &name, bool cooler, double temperatureStep = 0);
        QDoubleSpinBox *spinBox(Ekos::DarkLibrary &library, const QString &key);

        ClientManager m_ClientManager;
        QList<QSharedPointer<INDI::ParentDevice>> m_BaseDevices;
};

void TestEkosDarkLibrarySettings::initTestCase()
{
    KTEST_BEGIN();
    // The UI tests use the resources of the application, not a user-customized file
    KStars::setResourceFile(":/kxmlgui5/kstars/kstarsui.rc");
    // The startup wizard is a modal dialog, which this test does not handle
    Options::setRunStartupWizard(false);
    QVERIFY(KStars::createInstance(true, false, QString()) != nullptr);
    QVERIFY(!KStars::Instance()->isLoading());
}

void TestEkosDarkLibrarySettings::cleanupTestCase()
{
    QPointer<KStars> instance(KStars::Instance());
    if (instance)
        instance->close();
    QTRY_VERIFY_WITH_TIMEOUT(instance.isNull(), 30000);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    KTEST_END();
}

// Create an INDI camera, not connected to any server, with a gain of 90 between 0 and 300 and, if asked, a cooler
// that regulates between -15 and 25°C, as the CCD Simulator has them. The simulator reports a temperature step of 0.
QSharedPointer<ISD::GenericDevice> TestEkosDarkLibrarySettings::createCamera(const QString &name, bool cooler,
        double temperatureStep)
{
    const auto deviceName = name.toLatin1();
    QSharedPointer<INDI::ParentDevice> baseDevice(new INDI::ParentDevice(INDI::ParentDevice::Valid));
    baseDevice->setDeviceName(deviceName.constData());

    INDI::PropertyNumber exposure(1);
    exposure[0].fill("CCD_EXPOSURE_VALUE", "Duration (s)", "%.f", 0, 3600, 1, 1);
    exposure.fill(deviceName.constData(), "CCD_EXPOSURE", "Expose", "Main Control", IP_RW, 60, IPS_IDLE);
    baseDevice->registerProperty(exposure);

    INDI::PropertyNumber gain(1);
    gain[0].fill("GAIN", "Gain", "%.f", 0, 300, 1, 90);
    gain.fill(deviceName.constData(), "CCD_GAIN", "Gain", "Main Control", IP_RW, 60, IPS_IDLE);
    baseDevice->registerProperty(gain);

    if (cooler)
    {
        INDI::PropertyNumber temperature(1);
        temperature[0].fill("CCD_TEMPERATURE_VALUE", "Temperature (C)", "%5.2f", -15, 25, temperatureStep, 0);
        temperature.fill(deviceName.constData(), "CCD_TEMPERATURE", "Temperature", "Main Control", IP_RW, 60, IPS_IDLE);
        baseDevice->registerProperty(temperature);

        INDI::PropertySwitch coolerSwitch(2);
        coolerSwitch[0].fill("COOLER_ON", "ON", ISS_OFF);
        coolerSwitch[1].fill("COOLER_OFF", "OFF", ISS_ON);
        coolerSwitch.fill(deviceName.constData(), "CCD_COOLER", "Cooler", "Main Control", IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        baseDevice->registerProperty(coolerSwitch);
    }

    // The device info only keeps a copy of the base device, which shares the properties
    m_BaseDevices.append(baseDevice);
    QSharedPointer<DriverInfo> driver(new DriverInfo(name));
    QSharedPointer<DeviceInfo> deviceInfo(new DeviceInfo(driver, *baseDevice));
    return QSharedPointer<ISD::GenericDevice>(new ISD::GenericDevice(deviceInfo, &m_ClientManager));
}

QDoubleSpinBox *TestEkosDarkLibrarySettings::spinBox(Ekos::DarkLibrary &library, const QString &key)
{
    return library.findChild<QDoubleSpinBox*>(key);
}

void TestEkosDarkLibrarySettings::testSavedSettingsAfterCameraCheck_data()
{
    QTest::addColumn<QString>("key");
    QTest::addColumn<double>("saved");

    // "--" is saved as the value one step below the camera's minimum, and means: leave the gain as it is
    QTest::newRow("gain 50") << "captureGainN" << 50.0;
    QTest::newRow("gain --") << "captureGainN" << -1.0;
    QTest::newRow("lowest temperature") << "minTemperatureSpin" << -10.0;
    QTest::newRow("highest temperature") << "maxTemperatureSpin" << 0.0;
}

// When Ekos starts, the Dark Library loads the settings of its optical train once it has the camera. Capture then
// sets up the same camera and asks the Dark Library to check it again (Camera::setCamera() in camera_device.cpp).
// The saved settings must still be the ones the dark frames are taken with.
void TestEkosDarkLibrarySettings::testSavedSettingsAfterCameraCheck()
{
    QFETCH(QString, key);
    QFETCH(double, saved);

    Ekos::DarkLibrary library(nullptr);
    auto device = createCamera("Dark Camera", true);
    ISD::Camera camera(device.get());
    for (const auto &name :
            {"CCD_EXPOSURE", "CCD_GAIN", "CCD_TEMPERATURE", "CCD_COOLER"
            })
        if (auto property = m_BaseDevices.last()->getProperty(name))
            camera.registerProperty(property);
    QVERIFY(camera.hasGain());
    QVERIFY(camera.hasCoolerControl());

    // as refreshOpticalTrain() does: the camera first, then the saved settings
    QVERIFY(library.setCamera(&camera));
    library.setAllSettings({{key, saved}});
    QCOMPARE(spinBox(library, key)->value(), saved);

    // as Capture does when it sets up the camera
    library.checkCamera();
    QCOMPARE(spinBox(library, key)->value(), saved);

    QVERIFY(library.setCamera(nullptr) == false);
}

// A camera that cannot regulate its temperature gets no target temperature, whatever was saved
void TestEkosDarkLibrarySettings::testNoTemperatureWithoutCooler()
{
    Ekos::DarkLibrary library(nullptr);
    auto device = createCamera("Uncooled Camera", false);
    ISD::Camera camera(device.get());
    for (const auto &name :
            {"CCD_EXPOSURE", "CCD_GAIN", "CCD_TEMPERATURE", "CCD_COOLER"
            })
        if (auto property = m_BaseDevices.last()->getProperty(name))
            camera.registerProperty(property);
    QVERIFY(!camera.hasCoolerControl());

    QVERIFY(library.setCamera(&camera));
    library.setAllSettings({{"minTemperatureSpin", -10.0}, {"maxTemperatureSpin", 0.0}});
    library.checkCamera();

    const double none = spinBox(library, "minTemperatureSpin")->minimum();
    QCOMPARE(spinBox(library, "minTemperatureSpin")->value(), none);
    QCOMPARE(spinBox(library, "maxTemperatureSpin")->value(), none);
}

void TestEkosDarkLibrarySettings::testNoTargetTemperature_data()
{
    QTest::addColumn<double>("step");
    // The boxes hold two decimals: with a smaller step, "--" is the camera's minimum
    QTest::addColumn<bool>("minimumSelectable");

    QTest::newRow("step 0") << 0.0 << false;
    QTest::newRow("step 0.001") << 0.001 << false;
    QTest::newRow("step 0.1") << 0.1 << true;
    QTest::newRow("step 0.5") << 0.5 << true;
    QTest::newRow("step 1") << 1.0 << true;
}

// Without saved temperatures a cooled camera has no target temperature, whatever temperature step it reports. The
// wizard compares the boxes with TemperatureSpinSpecialValue, and cools the camera to their values if they differ.
void TestEkosDarkLibrarySettings::testNoTargetTemperature()
{
    QFETCH(double, step);
    QFETCH(bool, minimumSelectable);

    Ekos::DarkLibrary library(nullptr);
    // Leave out what the other tests have saved
    library.m_Settings.clear();
    auto device = createCamera("Stepped Camera", true, step);
    ISD::Camera camera(device.get());
    for (const auto &name :
            {"CCD_EXPOSURE", "CCD_GAIN", "CCD_TEMPERATURE", "CCD_COOLER"
            })
        if (auto property = m_BaseDevices.last()->getProperty(name))
            camera.registerProperty(property);
    QVERIFY(camera.hasCoolerControl());
    QVERIFY(library.setCamera(&camera));

    for (const auto &key :
            {"minTemperatureSpin", "maxTemperatureSpin"
            })
    {
        auto box = spinBox(library, key);
        QCOMPARE(box->text(), QString("--"));
        QVERIFY2(box->value() == library.TemperatureSpinSpecialValue,
                 qPrintable(QString("%1 shows \"--\" but holds the target temperature %2").arg(key).arg(box->value())));

        if (minimumSelectable)
        {
            box->setValue(-15);
            QCOMPARE(box->value(), -15.0);
            QVERIFY(box->text() != "--");
            QVERIFY(box->value() != library.TemperatureSpinSpecialValue);
        }
    }
}

QTEST_MAIN(TestEkosDarkLibrarySettings)

#include "test_ekos_darklibrary_settings.moc"
