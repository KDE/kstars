/*
    KStars UI tests for a guide camera that changes its size at runtime

    SPDX-FileCopyrightText: 2026 Andreas R. <temp@ruthner.net>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "test_ekos_guide_resolution.h"

#if defined(HAVE_INDI)

#include "kstars_ui_tests.h"
#include "test_ekos.h"
#include "Options.h"
#include "indi/guimanager.h"
#include "indi/indicamera.h"
#include "indi/indicamerachip.h"
#include "ekos/guide/guide.h"
#include "ekos/guide/internalguide/gmath.h"
#include "ekos/auxiliary/opticaltrainmanager.h"
#include "fitsviewer/fitsdata.h"

namespace
{
// Kocab, as in the other UI tests
const double TARGET_RA = 14.845;
const double TARGET_DEC = 74.106;
// The resolutions of the CCD_RESOLUTION switch of the CCD Simulator
const QString SMALL = "1280 x 1024";
const QString LARGE = "6000 x 4000";
const QSize SMALL_SIZE(1280, 1024);
const QSize LARGE_SIZE(6000, 4000);
}

TestEkosGuideResolution::TestEkosGuideResolution(QObject *parent) : QObject(parent)
{
    // Telescope Simulator, CCD Simulator and Guide Simulator, internal guider
    m_Helper = new TestEkosHelper("Internal");
}

ISD::CameraChip *TestEkosGuideResolution::guideChip() const
{
    return m_Camera ? m_Camera->getChip(ISD::CameraChip::PRIMARY_CCD) : nullptr;
}

bool TestEkosGuideResolution::setResolution(const QString &resolution, const QSize &size)
{
    KVERIFY_SUB(m_Camera != nullptr);

    // libindi updates the property in its own thread before the update reaches the modules on the main thread. Wait
    // for the update itself: this slot is connected after the Guide module's, so Guide has seen it when this runs.
    bool delivered = false;
    // The lambda captures a local: its context object ends the connection on every return, also a failed check's.
    QObject context;
    auto connection = connect(m_Camera, &ISD::Camera::propertyUpdated, &context, [this, size, &delivered](INDI::Property prop)
    {
        int minX, maxX, minY, maxY, minW, maxW, minH, maxH;
        if (prop.isNameMatch("CCD_FRAME") &&
                guideChip()->getFrameMinMax(&minX, &maxX, &minY, &maxY, &minW, &maxW, &minH, &maxH) &&
                maxW == size.width() && maxH == size.height())
            delivered = true;
    });

    auto sw = m_Camera->getSwitch("CCD_RESOLUTION");
    KVERIFY_SUB(sw.isValid());
    auto element = sw.findWidgetByName(resolution.toLatin1().constData());
    KVERIFY2_SUB(element != nullptr, qPrintable(resolution));
    if (element->getState() != ISS_ON)
    {
        sw.reset();
        element->setState(ISS_ON);
        m_Camera->sendNewProperty(sw);
        // The driver reports the new chip size with the frame limits
        delivered = QTest::qWaitFor([&delivered]()
        {
            return delivered;
        }, 10000);
    }
    else
    {
        int minX, maxX, minY, maxY, minW, maxW, minH, maxH;
        delivered = guideChip()->getFrameMinMax(&minX, &maxX, &minY, &maxY, &minW, &maxW, &minH, &maxH) &&
                    maxW == size.width() && maxH == size.height();
    }
    disconnect(connection);
    KVERIFY2_SUB(delivered, qPrintable(QString("no CCD_FRAME update for %1").arg(resolution)));
    return true;
}

bool TestEkosGuideResolution::captureAndCheck(const QSize &expected)
{
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();
    m_Images.clear();
    // capture() refuses while the previous capture is still being processed. Not inside a KTRY macro: those evaluate
    // the expression more than once, and each call that succeeds starts a capture.
    bool started = false;
    for (int i = 0; i < 100 && !started; i++)
    {
        started = guide->capture();
        if (!started)
            QTest::qWait(100);
    }
    KVERIFY2_SUB(started, "Guide refused to capture");
    KTRY_VERIFY_WITH_TIMEOUT_SUB(!m_Images.isEmpty(), 60000);
    int x, y, w, h, binX, binY;
    KVERIFY_SUB(guideChip()->getFrame(&x, &y, &w, &h));
    KVERIFY_SUB(guideChip()->getBinning(&binX, &binY));
    KVERIFY2_SUB(m_Images.first() == expected,
                 qPrintable(QString("guide frame %1 x %2, expected %3 x %4; CCD_FRAME (%5,%6) %7 x %8, binning %9x%10")
                            .arg(m_Images.first().width()).arg(m_Images.first().height())
                            .arg(expected.width()).arg(expected.height()).arg(x).arg(y).arg(w).arg(h).arg(binX).arg(binY)));

    // The driver took the frame Guide asked for
    auto frame = m_Camera->getNumber("CCD_FRAME");
    KVERIFY_SUB(frame.isValid());
    KVERIFY2_SUB(frame.getState() != IPS_ALERT, "the driver refused the guide frame");
    KVERIFY2_SUB(x == 0 && y == 0 && w == expected.width() && h == expected.height(),
                 qPrintable(QString("CCD_FRAME (%1,%2) %3 x %4").arg(x).arg(y).arg(w).arg(h)));
    return true;
}

void TestEkosGuideResolution::testResolutionChange_data()
{
    QTest::addColumn<QString>("from");
    QTest::addColumn<QSize>("fromSize");
    QTest::addColumn<QString>("to");
    QTest::addColumn<QSize>("toSize");

    QTest::newRow("larger") << SMALL << SMALL_SIZE << LARGE << LARGE_SIZE;
    QTest::newRow("smaller") << LARGE << LARGE_SIZE << SMALL << SMALL_SIZE;
    QTest::newRow("unchanged") << SMALL << SMALL_SIZE << SMALL << SMALL_SIZE;
}

// After a resolution switch in the driver the next guide frame has the new size, in both directions, and the guide log
// says so. Without a switch nothing changes.
void TestEkosGuideResolution::testResolutionChange()
{
    QFETCH(QString, from);
    QFETCH(QSize, fromSize);
    QFETCH(QString, to);
    QFETCH(QSize, toSize);

    QVERIFY(setResolution(from, fromSize));
    QVERIFY(captureAndCheck(fromSize));

    QStringList log;
    // The lambda captures a local: its context object ends the connection on every return, also a failed check's.
    QObject logContext;
    auto connection = connect(Ekos::Manager::Instance()->guideModule(), &Ekos::Guide::newLog,
                              &logContext, [&log](const QString & text)
    {
        log << text;
    });
    QVERIFY(setResolution(to, toSize));
    const bool captured = captureAndCheck(toSize);
    disconnect(connection);
    QVERIFY(captured);

    const bool reported = log.filter("Guide camera size changed").size() > 0;
    QVERIFY2(reported == (from != to), qPrintable(log.join("\n")));
}

bool TestEkosGuideResolution::calibrateAndGuide(bool reuseCalibration)
{
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();
    // A short calibration from scratch, as in test_ekos_guide_diagnosis
    Options::setReuseGuideCalibration(reuseCalibration);
    Options::setAutoModeIterations(2);
    Options::setCalibrationPulseDuration(2000);
    Options::setTwoAxisEnabled(true);
    guide->clearCalibration();

    m_GuideStates.clear();
    KVERIFY_SUB(guide->guide());
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_GuideStates.contains(Ekos::GUIDE_CALIBRATION_ERROR) ||
                                 m_GuideStates.contains(Ekos::GUIDE_GUIDING), 240000);
    KVERIFY2_SUB(m_GuideStates.contains(Ekos::GUIDE_GUIDING), qPrintable(m_GuideLog.join("\n")));
    return true;
}

bool TestEkosGuideResolution::stopGuiding()
{
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();
    guide->abort();
    KTRY_VERIFY_WITH_TIMEOUT_SUB(guide->status() == Ekos::GUIDE_ABORTED || guide->status() == Ekos::GUIDE_IDLE, 10000);
    // The capture in flight still arrives
    QTest::qWait(2000);
    return true;
}

void TestEkosGuideResolution::testCalibrationAfterResolutionChange_data()
{
    QTest::addColumn<bool>("whileGuiding");

    QTest::newRow("idle") << false;
    QTest::newRow("while guiding") << true;
}

// A calibration converts guide star offsets with the pixel scale it was made at. After a resolution switch it no
// longer fits: when guiding starts again it calibrates first. A running guiding session is not interrupted.
void TestEkosGuideResolution::testCalibrationAfterResolutionChange()
{
    QFETCH(bool, whileGuiding);
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();

    QVERIFY(setResolution(SMALL, SMALL_SIZE));
    QVERIFY(calibrateAndGuide(false));

    if (whileGuiding == false)
        QVERIFY(stopGuiding());

    m_GuideLog.clear();
    m_GuideStates.clear();
    QVERIFY(setResolution(LARGE, LARGE_SIZE));
    // A few frames at the new size; the running session isn't restarted (the guider itself may reacquire, the
    // star field moved)
    QTest::qWait(3000);
    QVERIFY2(!m_GuideStates.contains(Ekos::GUIDE_CALIBRATING), qPrintable(m_GuideLog.join("\n")));
    if (whileGuiding)
        QVERIFY(stopGuiding());
    const QStringList switchLog = m_GuideLog;

    // Guiding again starts with a calibration
    m_GuideStates.clear();
    QVERIFY(guide->guide());
    QTRY_VERIFY2_WITH_TIMEOUT(m_GuideStates.contains(Ekos::GUIDE_CALIBRATING) || m_GuideStates.contains(Ekos::GUIDE_GUIDING),
                              qPrintable(m_GuideLog.join("\n")), 60000);
    const auto calibrating = m_GuideStates.indexOf(Ekos::GUIDE_CALIBRATING);
    const auto guiding = m_GuideStates.indexOf(Ekos::GUIDE_GUIDING);
    QVERIFY2(calibrating >= 0 && (guiding < 0 || calibrating < guiding),
             "guiding started with the calibration made at the other resolution");

    // The guide log says why
    const QString expected = whileGuiding ? "It will be redone when guiding starts again" : "Clearing calibration";
    QVERIFY2(switchLog.filter(expected).size() == 1, qPrintable(switchLog.join("\n")));
    QVERIFY2(switchLog.filter("camera size 6000 x 4000 instead of 1280 x 1024").size() == 1,
             qPrintable(switchLog.join("\n")));
    QVERIFY(stopGuiding());
}

void TestEkosGuideResolution::testSavedCalibrationOtherOptics_data()
{
    QTest::addColumn<QString>("resolution");
    QTest::addColumn<QSize>("size");
    QTest::addColumn<bool>("reused");

    QTest::newRow("same camera size") << SMALL << SMALL_SIZE << true;
    QTest::newRow("other camera size") << LARGE << LARGE_SIZE << false;
}

// A saved calibration (Reuse calibration) is only used with the camera size it was made at.
void TestEkosGuideResolution::testSavedCalibrationOtherOptics()
{
    QFETCH(QString, resolution);
    QFETCH(QSize, size);
    QFETCH(bool, reused);
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();

    QVERIFY(setResolution(SMALL, SMALL_SIZE));
    QVERIFY(calibrateAndGuide(true));
    QVERIFY(stopGuiding());
    const QString saved = Options::serializedCalibration();
    QVERIFY(!saved.isEmpty());

    // As in a new session: no calibration in use, only the saved one
    guide->clearCalibration();
    Options::setSerializedCalibration(saved);
    QVERIFY(setResolution(resolution, size));

    // Guide pressed right after the change, with a real exposure: the first capture of the run takes longer than the
    // early check's settle time (2 s), so the refusal must still be reported only once
    if (!reused)
    {
        KTRY_SET_DOUBLESPINBOX(guide, guideExposure, 3.0);
    }

    m_GuideLog.clear();
    m_GuideStates.clear();
    QVERIFY(guide->guide());
    if (reused)
    {
        // Restored at once, no calibration pulses (a fresh calibration takes far longer)
        QTRY_VERIFY2_WITH_TIMEOUT(m_GuideStates.contains(Ekos::GUIDE_GUIDING), qPrintable(m_GuideLog.join("\n")), 10000);
        QVERIFY(m_GuideLog.filter("other optics").isEmpty());
    }
    else
    {
        QTRY_VERIFY2_WITH_TIMEOUT(m_GuideLog.filter("saved guide calibration was made with other optics").size() == 1,
                                  qPrintable(m_GuideLog.join("\n")), 30000);
        QVERIFY2(m_GuideLog.filter("camera size 6000 x 4000 instead of 1280 x 1024").size() == 1,
                 qPrintable(m_GuideLog.join("\n")));
        // A fresh calibration runs
        QTest::qWait(5000);
        QCOMPARE(guide->status(), Ekos::GUIDE_CALIBRATING);
        QVERIFY2(m_GuideLog.filter("other optics").size() == 1, qPrintable(m_GuideLog.join("\n")));
    }
    QVERIFY(stopGuiding());

    // The saved calibration records the camera and its size
    QVERIFY2(saved.startsWith("Cal v1.2,") && saved.contains("cam=CCD%20Simulator,cw=1280,ch=1024,"), qPrintable(saved));
}

void TestEkosGuideResolution::testSavedCalibrationEarlyWarning_data()
{
    QTest::addColumn<QString>("change");
    QTest::addColumn<bool>("reuse");
    QTest::addColumn<QString>("reason");

    QTest::newRow("resolution switch") << "resolution" << true << "camera size 6000 x 4000 instead of 1280 x 1024";
    // Without Reuse calibration the saved calibration isn't used anyway
    QTest::newRow("reuse off") << "resolution" << false << "";
    QTest::newRow("guide train switch") << "train" << true << "instead of CCD Simulator";
}

// No calibration in use, only a saved one (as in a new session): when the guide camera's resolution or the guide
// train changes so that the saved calibration no longer fits, the guide log says so right away, before guiding starts.
// It is only a warning: the saved calibration is kept, nothing is started, and changing back reports that it fits
// again.
void TestEkosGuideResolution::testSavedCalibrationEarlyWarning()
{
    QFETCH(QString, change);
    QFETCH(bool, reuse);
    QFETCH(QString, reason);
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();

    // One real calibration at the small size, shared by the rows
    static QString saved;
    QVERIFY(setResolution(SMALL, SMALL_SIZE));
    if (saved.isEmpty())
    {
        QVERIFY(calibrateAndGuide(true));
        QVERIFY(stopGuiding());
        saved = Options::serializedCalibration();
    }
    QVERIFY2(saved.contains("cam=CCD%20Simulator,cw=1280,ch=1024,"), qPrintable(saved));

    guide->clearCalibration();
    Options::setSerializedCalibration(saved);
    Options::setReuseGuideCalibration(reuse);

    const auto doChange = [&](bool back) -> bool
    {
        if (change == "resolution")
            return back ? setResolution(SMALL, SMALL_SIZE) : setResolution(LARGE, LARGE_SIZE);
        const QString train = back ? m_Helper->m_primaryTrain : m_Helper->m_guidingTrain;
        const QString camera = back ? m_Helper->m_CCDDevice : m_Helper->m_GuiderDevice;
        KTRY_SET_COMBO_SUB(guide, opticalTrainCombo, train);
        KTRY_VERIFY_WITH_TIMEOUT_SUB(guide->camera() == camera, 10000);
        return true;
    };

    const QString warning = "The saved guide calibration was made with other optics";
    m_GuideLog.clear();
    m_GuideStates.clear();
    QVERIFY(doChange(false));
    if (reuse)
    {
        QTRY_VERIFY2_WITH_TIMEOUT(m_GuideLog.filter(warning).size() == 1, qPrintable(m_GuideLog.join("\n")), 10000);
        QVERIFY2(m_GuideLog.filter(warning).first().contains(reason), qPrintable(m_GuideLog.join("\n")));
        QVERIFY2(m_GuideLog.filter(warning).first().contains("It will not be reused"), qPrintable(m_GuideLog.join("\n")));
    }
    // Only once, and only a warning: nothing cleared, nothing started
    QTest::qWait(3000);
    QCOMPARE(m_GuideLog.filter(warning).size(), reuse ? 1 : 0);
    QCOMPARE(Options::serializedCalibration(), saved);
    QVERIFY2(!m_GuideStates.contains(Ekos::GUIDE_CALIBRATING), qPrintable(m_GuideLog.join("\n")));

    // Changing back: the saved calibration fits again
    m_GuideLog.clear();
    QVERIFY(doChange(true));
    if (reuse)
        QTRY_VERIFY2_WITH_TIMEOUT(m_GuideLog.filter("matches the guide optics again").size() == 1,
                                  qPrintable(m_GuideLog.join("\n")), 10000);
    QTest::qWait(1000);
    QCOMPARE(m_GuideLog.filter("matches the guide optics again").size(), reuse ? 1 : 0);
    QVERIFY(m_GuideLog.filter(warning).isEmpty());
    QCOMPARE(Options::serializedCalibration(), saved);
}

/* *********************************************************************************
 *
 * Test infrastructure
 *
 * ********************************************************************************* */

void TestEkosGuideResolution::initTestCase()
{
    KVERIFY_EKOS_IS_HIDDEN();
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    QStandardPaths::setTestModeEnabled(true);

    QVERIFY(m_Helper->startEkosProfile());
    Options::setVerboseLogging(false);
    Options::setLogToFile(false);
    // Primary train with the CCD Simulator, Secondary train with the Guide Simulator
    m_Helper->prepareOpticalTrains();
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::OpticalTrainManager::Instance()->getTrainNames().contains(m_Helper->m_primaryTrain),
                             10000);
    m_Helper->prepareMountModule();
    GUIManager::Instance()->close();

    QVERIFY(m_Helper->slewTo(TARGET_RA, TARGET_DEC, true));

    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();
    KTRY_SWITCH_TO_MODULE_WITH_TIMEOUT(guide, 1000);
    // Only the CCD Simulator has the resolution switch (the Guide Simulator doesn't): guide with the primary train,
    // on its main chip (the switch doesn't change the guide head)
    Options::setUseGuideHead(false);
    KTRY_SET_COMBO(guide, opticalTrainCombo, m_Helper->m_primaryTrain);
    QTRY_COMPARE_WITH_TIMEOUT(guide->camera(), m_Helper->m_CCDDevice, 10000);
    m_Camera = Ekos::OpticalTrainManager::Instance()->getCamera(m_Helper->m_primaryTrain);
    QVERIFY(m_Camera != nullptr);
    QVERIFY(m_Camera->getSwitch("CCD_RESOLUTION").isValid());

    // SEP MultiStar as in the report, full frame (Subframe only switches the local star search there)
    Options::setGuideAlgorithm(SEP_MULTISTAR);
    KTRY_SET_CHECKBOX(guide, guideSubframe, false);
    KTRY_SET_COMBO(guide, guideBinning, "1x1");
    KTRY_SET_DOUBLESPINBOX(guide, guideExposure, 0.5);
    Options::setGuideDarkFrame(false);

    connect(guide, &Ekos::Guide::newStatus, this, [this](Ekos::GuideState state)
    {
        m_GuideStates << state;
    });
    connect(guide, &Ekos::Guide::newLog, this, [this](const QString & text)
    {
        m_GuideLog << text;
    });

    connect(m_Camera, &ISD::Camera::newImage, this, [this](const QSharedPointer<FITSData> &data)
    {
        if (data)
        {
            m_Images << QSize(data->width(), data->height());
        }
    });
}

void TestEkosGuideResolution::cleanupTestCase()
{
    if (m_Camera)
        disconnect(m_Camera, nullptr, this, nullptr);
    QVERIFY(m_Helper->shutdownEkosProfile());
    KTRY_CLOSE_EKOS();
    KVERIFY_EKOS_IS_HIDDEN();
}

void TestEkosGuideResolution::init()
{
}

void TestEkosGuideResolution::cleanup()
{
    // A failed row may leave guiding or calibrating behind
    QVERIFY(stopGuiding());
    // Some rows use a longer exposure
    KTRY_SET_DOUBLESPINBOX(Ekos::Manager::Instance()->guideModule(), guideExposure, 0.5);
}

QTEST_KSTARS_MAIN(TestEkosGuideResolution)

#endif // HAVE_INDI
