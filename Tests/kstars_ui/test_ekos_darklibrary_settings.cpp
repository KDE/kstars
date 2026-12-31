/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "auxiliary/ksuserdb.h"
#include "auxiliary/profileinfo.h"
#include "ekos/auxiliary/darklibrary.h"
#include "ekos/auxiliary/defectmap.h"
#include "ekos/auxiliary/opticaltrainmanager.h"
#include "ekos/auxiliary/opticaltrainsettings.h"
#include "ekos/auxiliary/profilesettings.h"
#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indicamera.h"
#include "indi/indilistener.h"
#include "indi/indistd.h"
#include "kstars.h"
#include "kstarsdata.h"
#include "Options.h"

#include "../testhelpers.h"

#include <parentdevice.h>

#include <QPointer>
#include <QSignalSpy>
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
        void testSavedISOAfterCameraCheck_data();
        void testSavedISOAfterCameraCheck();
        void testNoTemperatureWithoutCooler();
        void testNoTargetTemperature_data();
        void testNoTargetTemperature();
        void testWithoutCamera_data();
        void testWithoutCamera();
        void testTrainSwitch_data();
        void testTrainSwitch();

    private:
        QSharedPointer<INDI::ParentDevice> createBaseDevice(const QString &name, bool cooler, double temperatureStep = 0,
                double gainValue = 90);
        QSharedPointer<ISD::GenericDevice> createCamera(const QString &name, bool cooler, double temperatureStep = 0);
        void createTrains();
        QDoubleSpinBox *spinBox(Ekos::DarkLibrary &library, const QString &key);

        ClientManager m_ClientManager;
        QList<QSharedPointer<INDI::ParentDevice>> m_BaseDevices;
        QSharedPointer<ProfileInfo> m_Profile;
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

// Create the INDI properties of a camera, not connected to any server, with a gain of 90 between 0 and 300 and, if
// asked, a cooler that regulates between -15 and 25°C, as the CCD Simulator has them. The simulator reports a
// temperature step of 0.
QSharedPointer<INDI::ParentDevice> TestEkosDarkLibrarySettings::createBaseDevice(const QString &name, bool cooler,
        double temperatureStep, double gainValue)
{
    const auto deviceName = name.toLatin1();
    QSharedPointer<INDI::ParentDevice> baseDevice(new INDI::ParentDevice(INDI::ParentDevice::Valid));
    baseDevice->setDeviceName(deviceName.constData());

    INDI::PropertyNumber exposure(1);
    exposure[0].fill("CCD_EXPOSURE_VALUE", "Duration (s)", "%.f", 0, 3600, 1, 1);
    exposure.fill(deviceName.constData(), "CCD_EXPOSURE", "Expose", "Main Control", IP_RW, 60, IPS_IDLE);
    baseDevice->registerProperty(exposure);

    INDI::PropertyNumber gain(1);
    gain[0].fill("GAIN", "Gain", "%.f", 0, 300, 1, gainValue);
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
    return baseDevice;
}

QSharedPointer<ISD::GenericDevice> TestEkosDarkLibrarySettings::createCamera(const QString &name, bool cooler,
        double temperatureStep)
{
    auto baseDevice = createBaseDevice(name, cooler, temperatureStep);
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

void TestEkosDarkLibrarySettings::testSavedISOAfterCameraCheck_data()
{
    QTest::addColumn<QString>("saved");
    QTest::addColumn<QString>("expected");

    QTest::newRow("ISO 800") << "800" << "800";
    // the camera's own ISO stays selected
    QTest::newRow("ISO the camera does not have") << "1600" << "100";
}

// The same for the ISO of a DSLR: checking the camera fills the list again and selects the camera's current ISO.
void TestEkosDarkLibrarySettings::testSavedISOAfterCameraCheck()
{
    QFETCH(QString, saved);
    QFETCH(QString, expected);

    Ekos::DarkLibrary library(nullptr);
    auto device = createCamera("DSLR", false);
    const QStringList isoValues = {"100", "200", "400", "800"};
    INDI::PropertySwitch iso(isoValues.size());
    for (int i = 0; i < isoValues.size(); i++)
        iso[i].fill(QString("ISO%1").arg(i).toLatin1().constData(), isoValues[i].toLatin1().constData(),
                    i == 0 ? ISS_ON : ISS_OFF);
    iso.fill("DSLR", "CCD_ISO", "ISO", "Image Settings", IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
    m_BaseDevices.last()->registerProperty(iso);

    ISD::Camera camera(device.get());
    for (const auto &name :
            {"CCD_EXPOSURE", "CCD_ISO"
            })
        if (auto property = m_BaseDevices.last()->getProperty(name))
            camera.registerProperty(property);

    QVERIFY(library.setCamera(&camera));
    QCOMPARE(library.captureISOS->count(), isoValues.size());
    QCOMPARE(library.captureISOS->currentText(), QString("100"));
    library.setAllSettings({{"captureISOS", saved}});
    QCOMPARE(library.captureISOS->currentText(), expected);

    // as Capture does when it sets up the camera
    library.checkCamera();
    QCOMPARE(library.captureISOS->currentText(), expected);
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

// Four optical trains: three share a camera with a gain of 90, one has its own camera with a gain of 70. The cameras
// arrive as if an INDI server had sent them, so that the Dark Library finds them through the trains.
void TestEkosDarkLibrarySettings::createTrains()
{
    INDIListener::Instance()->addClient(&m_ClientManager);
    const QList<QPair<QString, double>> cameras = {{"Train Camera", 90}, {"Other Train Camera", 70}};
    for (const auto &[name, gain] : cameras)
    {
        const auto deviceName = name.toLatin1();
        auto baseDevice = createBaseDevice(name, true, 0, gain);
        INDI::PropertyText driverInfo(1);
        driverInfo[0].fill("DRIVER_INTERFACE", "Interface",
                           QByteArray::number(INDI::BaseDevice::CCD_INTERFACE).constData());
        driverInfo.fill(deviceName.constData(), "DRIVER_INFO", "Driver Info", "General Info", IP_RO, 60, IPS_IDLE);
        baseDevice->registerProperty(driverInfo);

        QSharedPointer<DriverInfo> driver(new DriverInfo(name));
        QSharedPointer<DeviceInfo> deviceInfo(new DeviceInfo(driver, *baseDevice));
        Q_EMIT m_ClientManager.newINDIDevice(deviceInfo);

        QSharedPointer<ISD::GenericDevice> device;
        QTRY_VERIFY(INDIListener::findDevice(name, device));
        QTRY_VERIFY(device->getCamera() != nullptr);
        QVERIFY(device->getCamera()->hasGain());
        QVERIFY(device->getCamera()->hasCoolerControl());
    }

    m_Profile.reset(new ProfileInfo(4711, "Dark Library trains"));
    const QList<QPair<QString, QString>> trains =
    {
        {"Saved", "Train Camera"}, {"Same camera", "Train Camera"}, {"Other camera", "Other Train Camera"},
        {"Only exposure saved", "Train Camera"}
    };
    for (const auto &[name, camera] : trains)
        QVERIFY(KStarsData::Instance()->userdb()->AddOpticalTrain(
    {
        {"profile", m_Profile->id}, {"name", name}, {"camera", camera}, {"mount", "--"}, {"dustcap", "--"},
        {"lightbox", "--"}, {"scope", "--"}, {"reducer", 1.0}, {"rotator", "--"}, {"focuser", "--"},
        {"filterwheel", "--"}, {"guider", "--"}
    }));

    Ekos::ProfileSettings::Instance()->setProfile(m_Profile);
    auto manager = Ekos::OpticalTrainManager::Instance();
    manager->setProfile(m_Profile);
    QCOMPARE(manager->getTrainNames().size(), trains.size());
    for (const auto &[name, camera] : trains)
    {
        QVERIFY(manager->getCamera(name) != nullptr);
        QCOMPARE(manager->getCamera(name)->getDeviceName(), camera);
    }

    auto trainSettings = Ekos::OpticalTrainSettings::Instance();
    trainSettings->setOpticalTrainID(manager->id("Only exposure saved"));
    trainSettings->setOneSetting(Ekos::OpticalTrainSettings::DarkLibrary, QVariantMap({{"maxExposureSpin", 7.0}}));
}

void TestEkosDarkLibrarySettings::testWithoutCamera_data()
{
    QTest::addColumn<QString>("action");

    for (const auto &action :
            {"start", "list masters", "clear all", "clear expired", "save defect map"
            })
        QTest::newRow(action) << action;
}

// Buttons and remote clients can still ask for all of this when there is no camera, e.g. after its driver crashed
void TestEkosDarkLibrarySettings::testWithoutCamera()
{
    QFETCH(QString, action);

    Ekos::DarkLibrary library(nullptr);
    QVERIFY(library.m_Camera == nullptr);

    if (action == "start")
    {
        library.start();
        QVERIFY(library.startB->isEnabled());
        QVERIFY(library.m_JobsGenerated == false);
        QVERIFY(library.m_StatusLabel->text().contains("camera"));
    }
    else if (action == "list masters")
        QVERIFY(library.getViewMasters().isEmpty());
    else if (action == "clear all")
        library.clearAll();
    else if (action == "clear expired")
        library.clearExpired();
    else if (action == "save defect map")
    {
        library.m_CurrentDefectMap.reset(new DefectMap());
        library.saveDefectMap();
        QVERIFY(library.m_CurrentDefectMap->filename().isEmpty());
    }
}

void TestEkosDarkLibrarySettings::testTrainSwitch_data()
{
    QTest::addColumn<QString>("train");
    QTest::addColumn<double>("cameraGain");

    QTest::newRow("nothing saved, same camera") << "Same camera" << 90.0;
    QTest::newRow("nothing saved, other camera") << "Other camera" << 70.0;
    QTest::newRow("no gain or temperatures saved, same camera") << "Only exposure saved" << 90.0;
}

// The gain and temperatures saved for one optical train must not reach another one. A train that has none starts
// with the gain of its camera and without a target temperature.
void TestEkosDarkLibrarySettings::testTrainSwitch()
{
    QFETCH(QString, train);
    QFETCH(double, cameraGain);

    if (m_Profile.isNull())
        createTrains();
    if (QTest::currentTestFailed())
        return;

    auto manager = Ekos::OpticalTrainManager::Instance();
    Ekos::ProfileSettings::Instance()->setOneSetting(Ekos::ProfileSettings::DarkLibraryOpticalTrain,
            manager->id("Saved"));
    Ekos::DarkLibrary library(nullptr);
    library.refreshOpticalTrain();
    QCOMPARE(library.opticalTrainCombo->currentText(), QString("Saved"));

    auto compareBoxes = [&](double gain, const QString & minTemperature, const QString & maxTemperature)
    {
        QCOMPARE(library.captureGainN->value(), gain);
        QCOMPARE(library.minTemperatureSpin->text(), minTemperature);
        QCOMPARE(library.maxTemperatureSpin->text(), maxTemperature);
    };

    library.setAllSettings({{"captureGainN", 50.0}, {"minTemperatureSpin", -10.0}, {"maxTemperatureSpin", 0.0}});
    const QString lowest = library.minTemperatureSpin->text(), highest = library.maxTemperatureSpin->text();
    QVERIFY(lowest != "--");
    QVERIFY(highest != "--");
    compareBoxes(50, lowest, highest);

    // as the user does in the dialog
    QSignalSpy settingsUpdated(&library, &Ekos::DarkLibrary::settingsUpdated);
    library.opticalTrainCombo->setCurrentText(train);
    compareBoxes(cameraGain, "--", "--");
    if (QTest::currentTestFailed())
        return;
    QCOMPARE(library.minTemperatureSpin->value(), library.TemperatureSpinSpecialValue);
    QCOMPARE(library.maxTemperatureSpin->value(), library.TemperatureSpinSpecialValue);
    // EkosLive shows the values it is sent
    QVERIFY(!settingsUpdated.isEmpty());
    QCOMPARE(settingsUpdated.last().first().toMap()["captureGainN"].toDouble(), cameraGain);

    // as Capture does when it sets up the camera
    library.checkCamera();
    compareBoxes(cameraGain, "--", "--");
    // as any change of the optical trains does
    library.refreshOpticalTrain();
    compareBoxes(cameraGain, "--", "--");
    if (QTest::currentTestFailed())
        return;

    // The first train still has its own
    library.opticalTrainCombo->setCurrentText("Saved");
    compareBoxes(50, lowest, highest);
    library.checkCamera();
    compareBoxes(50, lowest, highest);
}

QTEST_MAIN(TestEkosDarkLibrarySettings)

#include "test_ekos_darklibrary_settings.moc"
