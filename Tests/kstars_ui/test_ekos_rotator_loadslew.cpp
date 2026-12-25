/*
    KStars UI tests for Load & Slew with a rotator and the "preserve rotator angle" flip policy

    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "test_ekos_rotator_loadslew.h"

#if defined(HAVE_INDI)

#include "kstars_ui_tests.h"
#include "test_ekos.h"
#include "Options.h"
#include "ksutils.h"
#include "ekos/align/align.h"
#include "ekos/mount/mount.h"
#include "ekos/auxiliary/opticaltrainmanager.h"
#include "ekos/auxiliary/rotatorutils.h"
#include "fitsviewer/fitsdata.h"
#include "indi/guimanager.h"
#include "indi/indicamera.h"
#include "indi/indimount.h"
#include "indi/indirotator.h"

#include <fitsio.h>

#include <QDirIterator>
#include <QTimeZone>

// Allowed deviation of a solved position angle from the expected one in degrees
#define PA_TOLERANCE 1.0
// Every solver attempt may take up to the astrometry timeout, a Load & Slew solves several times and turns
// the rotator in between
#define ALIGN_TIMEOUT (8 * 1000 * static_cast<int>(Options::astrometryTimeout()) + 120000)

TestEkosRotatorLoadSlew::TestEkosRotatorLoadSlew(QObject *parent) : QObject(parent)
{
    m_CaptureHelper = new TestEkosCaptureHelper();
    m_CaptureHelper->m_RotatorDevice = "Rotator Simulator";
}

void TestEkosRotatorLoadSlew::testLoadSlewImageOrientation_data()
{
    QTest::addColumn<QString>("imagePierSide");
    QTest::addColumn<bool>("staleRotatorUtils");

    QTest::newRow("east-image") << "EAST" << false;
    QTest::newRow("west-image") << "WEST" << false;
    QTest::newRow("east-image-stale") << "EAST" << true;
    QTest::newRow("west-image-stale") << "WEST" << true;
}

void TestEkosRotatorLoadSlew::testLoadSlewImageOrientation()
{
    QFETCH(QString, imagePierSide);
    QFETCH(bool, staleRotatorUtils);

    QVERIFY(setRotatorLimits(0));
    setRotatorUtilsState(staleRotatorUtils);

    // Calibrate the rotator offset, then turn the camera 90° away from the image. The camera is then
    // neither at the image angle nor at the flipped one, so Load & Slew has to turn it either way.
    QVERIFY(captureAndSolve());
    const double startPA = KSUtils::rangePA(m_ImagePA + 90);
    QVERIFY(moveRotator(RotatorUtils::Instance()->calcRotatorAngle(startPA)));
    QVERIFY(captureAndSolve());
    QVERIFY2(std::abs(KSUtils::rangePA(m_SolvedPA - startPA)) < PA_TOLERANCE,
             QString("The camera is at %1°, not at %2°").arg(m_SolvedPA).arg(startPA).toLocal8Bit());

    // An image from the side the mount is on keeps its angle. One from the other side is turned by 180°,
    // so that the rotator keeps the angle it had when the image was taken.
    const QString image = copyWithPierSide(m_ImageFile, imagePierSide);
    QVERIFY(!image.isEmpty());
    double filePA = 0;
    QVERIFY(loadAndSlew(image, Ekos::ALIGN_COMPLETE, &filePA));
    QVERIFY(alignLogContains(QString("Loaded image was taken on pierside %1").arg(imagePierSide)));

    auto mount = Ekos::OpticalTrainManager::Instance()->getMount(m_CaptureHelper->m_primaryTrain);
    const bool sameSide = (imagePierSide == "EAST") == (mount->pierSide() == ISD::Mount::PIER_EAST);
    const double expectedPA = sameSide ? filePA : KSUtils::rangePA(filePA + 180);
    qCInfo(KSTARS_EKOS_TEST) << "Image" << imagePierSide << "stale RotatorUtils" << staleRotatorUtils << "image PA" << filePA
                             << "start PA" << startPA << "solved PA" << m_SolvedPA << "expected PA" << expectedPA;
    QVERIFY2(std::abs(KSUtils::rangePA(m_SolvedPA - expectedPA)) < PA_TOLERANCE,
             QString("Camera ends at %1°, expected %2° for an image of PA %3° from the %4 side, align log:\n%5")
             .arg(m_SolvedPA).arg(expectedPA).arg(filePA).arg(imagePierSide).arg(m_AlignLog.join("\n")).toLocal8Bit());
}

void TestEkosRotatorLoadSlew::testLoadSlewSameOrientationWithinLimits_data()
{
    QTest::addColumn<bool>("staleRotatorUtils");

    QTest::newRow("in-step") << false;
    QTest::newRow("stale") << true;
}

void TestEkosRotatorLoadSlew::testLoadSlewSameOrientationWithinLimits()
{
    QFETCH(bool, staleRotatorUtils);

    QVERIFY(setRotatorLimits(0));
    setRotatorUtilsState(staleRotatorUtils);

    // Take a frame as Align saves it, with the pier side of the mount in its header
    const QString alignDir = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("align");
    QDir(alignDir).removeRecursively();
    Options::setSaveAlignImages(true);
    const bool solved = captureAndSolve();
    Options::setSaveAlignImages(false);
    QVERIFY(solved);
    QString frame;
    QDirIterator it(alignDir, QStringList() << "align_frame_*.fits", QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        frame = it.next();
    QVERIFY2(!frame.isEmpty(), "Align did not save its frame");
    const QString image = m_ImageDir.filePath(QString("same_orientation_%1.fits").arg(QTest::currentDataTag()));
    QVERIFY(QFile::copy(frame, image));

    // A rotator that may only turn ±90° from where it is now, like the ZWO CAA
    const double startAngle = rotatorAngle();
    QVERIFY(setRotatorLimits(180));

    double filePA = 0;
    QVERIFY(loadAndSlew(image, Ekos::ALIGN_COMPLETE, &filePA));
    QVERIFY(alignLogContains("Loaded image was taken on pierside EAST"));
    QVERIFY(!alignLogContains("Rotator error detected"));

    auto rotator = Ekos::OpticalTrainManager::Instance()->getRotator(m_CaptureHelper->m_primaryTrain);
    QVERIFY(rotator->absoluteAngleState() != IPS_ALERT);
    qCInfo(KSTARS_EKOS_TEST) << "Stale RotatorUtils" << staleRotatorUtils << "image PA" << filePA << "solved PA"
                             << m_SolvedPA << "rotator" << startAngle << "->" << rotatorAngle();
    QVERIFY2(std::abs(KSUtils::rangePA(rotatorAngle() - startAngle)) < 1.0,
             QString("The rotator turned from %1° to %2°").arg(startAngle).arg(rotatorAngle()).toLocal8Bit());
    QVERIFY2(std::abs(KSUtils::rangePA(m_SolvedPA - filePA)) < PA_TOLERANCE,
             QString("Camera ends at %1°, the image has %2°").arg(m_SolvedPA).arg(filePA).toLocal8Bit());
}

/* *********************************************************************************
 *
 * Test helpers
 *
 * ********************************************************************************* */

bool TestEkosRotatorLoadSlew::setHourAngle(double hours)
{
    KStarsData *data = KStarsData::Instance();
    // sidereal hours to go until the local sidereal time is RA + hour angle
    const double siderealHours = std::remainder(m_ImageRA / 15.0 + hours - data->lst()->Hours(), 24.0);
    const qint64 seconds = std::llround(siderealHours * 3600.0 / 1.00273790935);
    data->clock()->setUTC(data->ut().addSecs(seconds));
    KVERIFY_SUB(waitForSimulatorTime());
    return true;
}

bool TestEkosRotatorLoadSlew::waitForSimulatorTime()
{
    Ekos::OpticalTrainManager *otm = Ekos::OpticalTrainManager::Instance();
    QList<ISD::ConcreteDevice *> devices;
    devices << otm->getMount(m_CaptureHelper->m_primaryTrain) << otm->getCamera(m_CaptureHelper->m_primaryTrain);

    // KStars sends a changed time to all devices that have TIME_UTC
    auto synced = [](ISD::ConcreteDevice * device)
    {
        auto time = device->getText("TIME_UTC");
        if (!time.isValid())
            return false;
        const QDateTime utc = QDateTime::fromString(QString(time.findWidgetByName("UTC")->getText()), Qt::ISODate);
        const QDateTime driverTime(utc.date(), utc.time(), QTimeZone::utc());
        return std::abs(driverTime.secsTo(KStarsData::Instance()->ut())) < 5;
    };
    for (auto device : devices)
    {
        KVERIFY_SUB(device != nullptr);
        KTRY_VERIFY_WITH_TIMEOUT_SUB(synced(device), 10000);
    }
    return true;
}

bool TestEkosRotatorLoadSlew::slewToField()
{
    // Really slew instead of syncing, the CCD simulator renders where the mount physically points
    Ekos::Mount *mount = Ekos::Manager::Instance()->mountModule();
    mount->resetModel();
    SkyPoint target{dms(m_ImageRA), dms(m_ImageDE)};
    target.apparentCoord(static_cast<long double>(J2000), KStarsData::Instance()->ut().djd());
    KVERIFY_SUB(mount->slew(target.ra().Hours(), target.dec().Degrees()));

    auto scope = Ekos::OpticalTrainManager::Instance()->getMount(m_CaptureHelper->m_primaryTrain);
    KVERIFY_SUB(scope != nullptr);
    // The simulator clock follows the stepped KStars clock within a few seconds, which shifts the
    // position by up to a few seconds of RA. Load & Slew centers the field anyway.
    auto onTarget = [&]()
    {
        return mount->status() == ISD::Mount::MOUNT_TRACKING
               && scope->currentCoordinates().angularDistanceTo(&target).Degrees() < 0.2;
    };
    KVERIFY2_SUB(QTest::qWaitFor(onTarget, 120000), QString("Mount status %1 at RA %2 DE %3, target RA %4 DE %5")
                 .arg(mount->status()).arg(scope->currentCoordinates().ra().toHMSString())
                 .arg(scope->currentCoordinates().dec().toDMSString()).arg(target.ra().toHMSString())
                 .arg(target.dec().toDMSString()).toLocal8Bit());
    return true;
}

bool TestEkosRotatorLoadSlew::captureAndSolve()
{
    m_AlignStatus = Ekos::ALIGN_IDLE;
    const int solverCount = m_SolverCount;

    Ekos::Align *align = Ekos::Manager::Instance()->alignModule();
    // only solve
    KTRY_SET_RADIOBUTTON_SUB(align, nothingR, true);
    // Use a fixed gain, the simulator scales the star brightness with it
    KTRY_SET_DOUBLESPINBOX_SUB(align, alignGain, 90.0);
    KVERIFY_SUB(m_CaptureHelper->startAligning(3.0));
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_AlignStatus == Ekos::ALIGN_COMPLETE || m_AlignStatus == Ekos::ALIGN_FAILED
                                 || m_AlignStatus == Ekos::ALIGN_ABORTED, ALIGN_TIMEOUT);
    KVERIFY2_SUB(m_AlignStatus == Ekos::ALIGN_COMPLETE,
                 QString("Alignment did not complete, align log:\n%1").arg(m_AlignLog.join("\n")).toLocal8Bit());
    KVERIFY_SUB(m_SolverCount == solverCount + 1);
    return true;
}

bool TestEkosRotatorLoadSlew::moveRotator(double angle)
{
    auto rotator = Ekos::OpticalTrainManager::Instance()->getRotator(m_CaptureHelper->m_primaryTrain);
    KVERIFY_SUB(rotator != nullptr);
    angle = KSUtils::range360(angle);
    KVERIFY_SUB(rotator->setAbsoluteAngle(angle));
    KTRY_VERIFY_WITH_TIMEOUT_SUB(rotator->absoluteAngleState() == IPS_OK
                                 && std::abs(KSUtils::rangePA(rotator->absoluteAngle() - angle)) < 0.1, 60000);
    return true;
}

bool TestEkosRotatorLoadSlew::setRotatorLimits(double range)
{
    auto rotator = Ekos::OpticalTrainManager::Instance()->getRotator(m_CaptureHelper->m_primaryTrain);
    KVERIFY_SUB(rotator != nullptr);

    if (range > 0)
    {
        // A sync defines the reference of the safe range. INDI ignores a sync to the angle the rotator
        // already has, so sync to a hundredth of a degree more, which leaves the field where it is.
        auto sync = rotator->getNumber("SYNC_ROTATOR_ANGLE");
        KVERIFY2_SUB(sync.isValid(), "The rotator simulator cannot sync");
        const double reference = KSUtils::range360(rotator->absoluteAngle() + 0.01);
        sync[0].setValue(reference);
        rotator->sendNewProperty(sync);
        KTRY_VERIFY_WITH_TIMEOUT_SUB(std::abs(KSUtils::rangePA(rotator->absoluteAngle() - reference)) < 0.001, 10000);
    }

    auto limits = rotator->getNumber("ROTATOR_LIMITS");
    KVERIFY2_SUB(limits.isValid(), "The rotator simulator has no ROTATOR_LIMITS, the INDI drivers are too old.");
    limits[0].setValue(range);
    rotator->sendNewProperty(limits);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(std::abs(rotator->getNumber("ROTATOR_LIMITS")[0].getValue() - range) < 0.01, 10000);
    return true;
}

bool TestEkosRotatorLoadSlew::loadAndSlew(const QString &filename, Ekos::AlignState expected, double *filePA)
{
    Ekos::Align *align = Ekos::Manager::Instance()->alignModule();
    m_AlignLog.clear();
    m_AlignStatus = Ekos::ALIGN_IDLE;
    const int solverCount = m_SolverCount;

    // The file solve ends with the slew to the image position. Keep its position angle.
    double solvedFilePA = std::numeric_limits<double>::quiet_NaN();
    // The lambda captures a local: its context object ends the connection on every return, also a failed check's.
    QObject slewingContext;
    QMetaObject::Connection slewing = connect(align, &Ekos::Align::newStatus, &slewingContext, [&](Ekos::AlignState status)
    {
        if (status == Ekos::ALIGN_SLEWING && std::isnan(solvedFilePA))
            solvedFilePA = KSUtils::rotationToPositionAngle(align->getSolutionResult()[0]);
    });

    KTRY_SET_DOUBLESPINBOX_SUB(align, alignGain, 90.0);
    KVERIFY_SUB(align->loadAndSlew(filename));
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_AlignStatus == Ekos::ALIGN_COMPLETE || m_AlignStatus == Ekos::ALIGN_FAILED
                                 || m_AlignStatus == Ekos::ALIGN_ABORTED, ALIGN_TIMEOUT);
    disconnect(slewing);

    KVERIFY2_SUB(m_AlignStatus == expected,
                 QString("Load & Slew ended in state %1, align log:\n%2").arg(m_AlignStatus).arg(m_AlignLog.join("\n"))
                 .toLocal8Bit());
    KVERIFY2_SUB(!std::isnan(solvedFilePA), "The image file was not solved");
    // At least one frame was captured and solved after the slew
    KVERIFY_SUB(m_SolverCount > solverCount);
    if (filePA != nullptr)
        *filePA = solvedFilePA;
    return true;
}

QString TestEkosRotatorLoadSlew::copyWithPierSide(const QString &filename, const QString &pierSide)
{
    const QString copy = m_ImageDir.filePath(QString("%1_%2.fits").arg(QTest::currentDataTag()).arg(pierSide));
    QFile::remove(copy);
    if (!QFile::copy(filename, copy))
        return QString();
    QFile(copy).setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    fitsfile *fptr = nullptr;
    int status = 0;
    fits_open_file(&fptr, copy.toLocal8Bit().constData(), READWRITE, &status);
    char value[16];
    char comment[] = "Pier side set by the test";
    strncpy(value, pierSide.toLatin1().constData(), sizeof(value) - 1);
    value[sizeof(value) - 1] = '\0';
    fits_update_key_str(fptr, "PIERSIDE", value, comment, &status);
    fits_close_file(fptr, &status);
    return status == 0 ? copy : QString();
}

bool TestEkosRotatorLoadSlew::solveImageFile()
{
    // Without the rotator, Load & Slew only solves the image and slews to it
    Options::setAstrometryUseRotator(false);
    const bool solved = loadAndSlew(m_ImageFile, Ekos::ALIGN_COMPLETE, &m_ImagePA);
    Options::setAstrometryUseRotator(true);
    KVERIFY_SUB(solved);
    qCInfo(KSTARS_EKOS_TEST) << "Image" << m_ImageFile << "has PA" << m_ImagePA;
    return true;
}

void TestEkosRotatorLoadSlew::setRotatorUtilsState(bool stale)
{
    auto mount = Ekos::OpticalTrainManager::Instance()->getMount(m_CaptureHelper->m_primaryTrain);
    const ISD::Mount::PierSide side = mount->pierSide();
    if (stale)
        // The mount reported its side before RotatorUtils was connected to it, which then still assumes
        // the west side it starts with
        RotatorUtils::Instance()->updatePierSide(ISD::Mount::PIER_WEST);
    else
        RotatorUtils::Instance()->updatePierSide(side);
}

double TestEkosRotatorLoadSlew::rotatorAngle() const
{
    return Ekos::OpticalTrainManager::Instance()->getRotator(m_CaptureHelper->m_primaryTrain)->absoluteAngle();
}

bool TestEkosRotatorLoadSlew::alignLogContains(const QString &text) const
{
    for (const auto &line : m_AlignLog)
        if (line.contains(text))
            return true;
    return false;
}

/* *********************************************************************************
 *
 * Test infrastructure
 *
 * ********************************************************************************* */

void TestEkosRotatorLoadSlew::initTestCase()
{
    KVERIFY_EKOS_IS_HIDDEN();
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    QStandardPaths::setTestModeEnabled(true);
    QVERIFY(m_ImageDir.isValid());

    // The image to load, by default the small Kocab field next to the test
    m_ImageFile = qEnvironmentVariable("KSTARS_TEST_LOADSLEW_IMAGE");
    if (m_ImageFile.isEmpty())
        m_ImageFile = QFINDTESTDATA("Kocab.fits");
    QVERIFY2(QFileInfo::exists(m_ImageFile), qPrintable(QString("Image %1 not found").arg(m_ImageFile)));
    {
        FITSData data;
        QVERIFY(data.loadFromFile(m_ImageFile).result());
        QVariant ra, de;
        QVERIFY2(data.getRecordValue("RA", ra) && data.getRecordValue("DEC", de),
                 "The image needs the RA and DEC of its center");
        m_ImageRA = ra.toDouble();
        m_ImageDE = de.toDouble();
    }

    // solve with position and scale hints
    Options::setAstrometryUseImageScale(true);
    Options::setAstrometryImageScaleUnits(1);
    Options::setAstrometryUsePosition(true);
    Options::setAstrometryDynamicThreshold(false);
    // KStars sends its time and location to the simulators
    Options::setUseTimeUpdate(true);
    Options::setTimeSource("KStars");
    Options::setUseGeographicUpdate(true);
    Options::setLocationSource("KStars");

    QVERIFY(m_CaptureHelper->startEkosProfile());

    Options::setVerboseLogging(false);
    Options::setAlignmentLogging(false);
    Options::setLogToFile(false);
    m_CaptureHelper->prepareOpticalTrains();
    m_CaptureHelper->prepareMountModule();
    m_CaptureHelper->prepareAlignmentModule();
    m_CaptureHelper->init();
    GUIManager::Instance()->close();

    // The rotator follows the image, a meridian flip keeps the rotator angle
    Options::setAstrometryUseRotator(true);
    Options::setAstrometryFlipRotationAllowed(true);
    // Load & Slew checks the camera angle after the slew, rotate on more than 6'
    Options::setAstrometryRotatorThreshold(6);
    // the mount stays on its side of the pier
    KTRY_SET_CHECKBOX(Ekos::Manager::Instance()->mountModule(), executeMeridianFlip, false);

    auto rotator = Ekos::OpticalTrainManager::Instance()->getRotator(m_CaptureHelper->m_primaryTrain);
    QVERIFY(rotator != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->getRotatorController(m_CaptureHelper->m_RotatorDevice,
                             m_RotatorSettings), 10000);
    // Capture initialized the rotator controller for the primary train
    QTRY_COMPARE_WITH_TIMEOUT(m_RotatorSettings->RotatorName->text(), m_CaptureHelper->m_RotatorDevice, 10000);
    connect(m_RotatorSettings.data(), &RotatorSettings::newLog, this, [this](const QString & text)
    {
        m_RotatorLog.append(text);
    });

    // Step the clock instead of following the system clock. It runs on at the normal rate between steps.
    SimClock *clock = KStarsData::Instance()->clock();
    m_WasRealTime = clock->isRealTime();
    clock->setRealTime(false);
    if (!clock->isActive())
        clock->start();

    Ekos::Align *align = Ekos::Manager::Instance()->alignModule();
    connect(align, &Ekos::Align::newStatus, this, &TestEkosRotatorLoadSlew::alignStatusChanged, Qt::UniqueConnection);
    connect(align, &Ekos::Align::newLog, this, &TestEkosRotatorLoadSlew::alignLogReceived, Qt::UniqueConnection);
    connect(align, &Ekos::Align::newSolverResults, this, &TestEkosRotatorLoadSlew::solverResultReceived,
            Qt::UniqueConnection);

    // one hour west of the meridian, so the mount is on the east side of the pier
    QVERIFY(setHourAngle(1.0));
    QVERIFY(slewToField());
    auto mount = Ekos::OpticalTrainManager::Instance()->getMount(m_CaptureHelper->m_primaryTrain);
    QTRY_COMPARE_WITH_TIMEOUT(mount->pierSide(), ISD::Mount::PIER_EAST, 10000);
    QVERIFY(setRotatorLimits(0));
    QVERIFY(solveImageFile());
}

void TestEkosRotatorLoadSlew::cleanupTestCase()
{
    Ekos::Align *align = Ekos::Manager::Instance()->alignModule();
    disconnect(align, &Ekos::Align::newStatus, this, &TestEkosRotatorLoadSlew::alignStatusChanged);
    disconnect(align, &Ekos::Align::newLog, this, &TestEkosRotatorLoadSlew::alignLogReceived);
    disconnect(align, &Ekos::Align::newSolverResults, this, &TestEkosRotatorLoadSlew::solverResultReceived);

    KStarsData::Instance()->clock()->setRealTime(m_WasRealTime);
    if (m_RotatorSettings)
        m_RotatorSettings->disconnect(this);
    setRotatorLimits(0);
    setRotatorUtilsState(false);

    m_CaptureHelper->cleanup();
    QVERIFY(m_CaptureHelper->shutdownEkosProfile());
    KTRY_CLOSE_EKOS();
    KVERIFY_EKOS_IS_HIDDEN();
}

void TestEkosRotatorLoadSlew::init()
{
    m_AlignLog.clear();
    m_RotatorLog.clear();
    QVERIFY(setRotatorLimits(0));
    // back to one hour west of the meridian
    QVERIFY(setHourAngle(1.0));
    QVERIFY(slewToField());
    auto mount = Ekos::OpticalTrainManager::Instance()->getMount(m_CaptureHelper->m_primaryTrain);
    QTRY_COMPARE_WITH_TIMEOUT(mount->pierSide(), ISD::Mount::PIER_EAST, 10000);
}

void TestEkosRotatorLoadSlew::cleanup()
{
    QVERIFY(setRotatorLimits(0));
    setRotatorUtilsState(false);
}

void TestEkosRotatorLoadSlew::alignStatusChanged(Ekos::AlignState status)
{
    m_AlignStatus = status;
}

void TestEkosRotatorLoadSlew::alignLogReceived(const QString &text)
{
    m_AlignLog.append(text);
}

void TestEkosRotatorLoadSlew::solverResultReceived(double orientation, double ra, double dec, double pixscale)
{
    Q_UNUSED(ra);
    Q_UNUSED(dec);
    Q_UNUSED(pixscale);
    m_SolverCount++;
    // Align reports the position angle of the camera
    m_SolvedPA = orientation;
}

QTEST_KSTARS_MAIN(TestEkosRotatorLoadSlew)

#endif // HAVE_INDI
