/*  KStars UI tests
    SPDX-FileCopyrightText: 2020 Eric Dejouhanet <eric.dejouhanet@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/


#include "test_ekos_focus.h"

#if defined(HAVE_INDI)

#include "kstars_ui_tests.h"
#include "test_ekos.h"
#include "test_ekos_helper.h"
#include "test_ekos_simulator.h"
#include "test_ekos_mount.h"
#include "ekos/focus/focusmodule.h"
#include "ekos/focus/focusutils.h"
#include "ekos/auxiliary/diagnosismanager.h"
#include "ekos/auxiliary/opticaltrainmanager.h"
#include "fitsviewer/fitsdata.h"
#include "fitsviewer/fitsview.h"
#include "indi/indicamera.h"
#include "indi/indifocuser.h"
#include "Options.h"
#include "ekos/auxiliary/opticaltrainsettings.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScopeGuard>

// Skip a test that needs stars from the CCD Simulator when the GSC star catalog is missing, or fail it when the
// environment variable KSTARS_TEST_REQUIRE_GSC is set
#define KSKIP_WITHOUT_GSC() do { \
    if (!m_GscAvailable) { \
        const QString gscMessage = QString("The CCD Simulator draws no stars without the GSC star catalog: %1.") \
                                   .arg(m_GscMissingReason); \
        if (TestEkosHelper::gscCatalogRequired()) \
            QFAIL(qPrintable(gscMessage + " KSTARS_TEST_REQUIRE_GSC is set.")); \
        QSKIP(qPrintable(gscMessage)); } } while (false)

// The failure message of a test that found no stars although the GSC star catalog is installed
#define NO_STARS_WITH_GSC "The CCD Simulator drew no stars although the GSC star catalog is installed."

namespace
{
int focusDetectedStars()
{
    QLabel *starsOut = Ekos::Manager::Instance()->focusModule()->mainFocuser().get()->findChild<QLabel *>("starsOut");
    if (starsOut == nullptr)
        return -1;

    bool ok = false;
    const int starsDetected = starsOut->text().toInt(&ok);
    return ok ? starsDetected : -1;
}
}

class KFocusProcedureSteps: public QObject
{
    public:
        QMetaObject::Connection starting;
        QMetaObject::Connection aborting;
        QMetaObject::Connection completing;
        QMetaObject::Connection notguiding;
        QMetaObject::Connection guiding;
        QMetaObject::Connection quantifying;

    public:
        bool started { false };
        bool aborted { false };
        bool complete { false };
        bool unguided { false };
        bool ran_once { false };
        double hfr { -2 };

    public:
        KFocusProcedureSteps():
            starting (connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().get(), &Ekos::Focus::autofocusStarting,
                              this, &KFocusProcedureSteps::handleAutofocusStarting, Qt::UniqueConnection)),
            aborting (connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().get(), &Ekos::Focus::autofocusAborted,
                              this, &KFocusProcedureSteps::handleAutofocusAborted, Qt::UniqueConnection)),
            completing (connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().get(), &Ekos::Focus::autofocusComplete,
                                this, &KFocusProcedureSteps::handleAutofocusComplete, Qt::UniqueConnection)),
            notguiding (connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().get(), &Ekos::Focus::suspendGuiding,
                                this, &KFocusProcedureSteps::handleSuspendGuiding, Qt::UniqueConnection)),
            guiding (connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().get(), &Ekos::Focus::resumeGuiding,
                             this, &KFocusProcedureSteps::handleResumeGuiding, Qt::UniqueConnection)),
            quantifying (connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().get(), &Ekos::Focus::newHFR,
                                 this, &KFocusProcedureSteps::handleNewHFR))
        {};
        virtual ~KFocusProcedureSteps()
        {
            disconnect(starting);
            disconnect(aborting);
            disconnect(completing);
            disconnect(notguiding);
            disconnect(guiding);
            disconnect(quantifying);
        };
    public Q_SLOTS:
        void handleAutofocusCompleteRestartOnce()
        {
            complete = true;
            started = false;
            if (!ran_once)
            {
                Ekos::Manager::Instance()->focusModule()->mainFocuser()->start();
                ran_once = true;
            }
        }
        void handleAutofocusAbortedRestartOnce()
        {
            aborted = true;
            started = false;
            if (!ran_once)
            {
                Ekos::Manager::Instance()->focusModule()->mainFocuser()->start();
                ran_once = true;
            }
        }

    private Q_SLOTS:
        void handleAutofocusStarting()
        {
            started = true;
        }
        void handleAutofocusAborted()
        {
            started = false;
            aborted = true;
        }
        void handleAutofocusComplete()
        {
            started = false;
            complete = true;
        }
        void handleSuspendGuiding()
        {
            unguided = true;
        }
        void handleResumeGuiding()
        {
            unguided = false;
        }
        void handleNewHFR(double _hfr)
        {
            hfr = _hfr;
        }
};

class KFocusStateList: public QObject, public QList <Ekos::FocusState>
{
    public:
        QMetaObject::Connection handler;

    public:
        KFocusStateList():
            handler (connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().get(), &Ekos::Focus::newStatus,
                             this, &KFocusStateList::onNewState, Qt::UniqueConnection))
        {};
        virtual ~KFocusStateList() {};

    private Q_SLOTS:
        void onNewState(Ekos::FocusState s, const QString &)
        {
            append(s);
        }
};

TestEkosFocus::TestEkosFocus(QObject *parent) : QObject(parent)
{
}

void TestEkosFocus::initTestCase()
{
    KVERIFY_EKOS_IS_HIDDEN();
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    KTRY_EKOS_START_SIMULATORS();

    // Without the GSC catalog the CCD Simulator draws no stars, and the tests that need stars skip
    m_GscAvailable = TestEkosHelper::gscCatalogAvailable(&m_GscMissingReason);
    if (!m_GscAvailable)
        qInfo().noquote() << QString("The GSC star catalog is missing (%1): the tests that need stars will %2.")
                          .arg(m_GscMissingReason, TestEkosHelper::gscCatalogRequired() ? "fail" : "skip");

    TestEkosHelper *helper = new TestEkosHelper();
    helper->init();
    // set the focuser device for correct preparation of optical trains
    helper->m_FocuserDevice = "Focuser Simulator";
    // prepare the optical trains
    helper->prepareOpticalTrains();
    // prepare the mount module (this has the side effect that it sets focal length and apperture in CCD Simulator)
    helper->prepareMountModule(TestEkosHelper::SCOPE_NEWTON_10F4, TestEkosHelper::SCOPE_TAKFINDER10x50);

    // We can't use this here because of the meridian flip test
    // HACK: Reset clock to initial conditions
    // KHACK_RESET_EKOS_TIME();

    KTELL_BEGIN();
}

void TestEkosFocus::cleanupTestCase()
{
    KTELL_END();
    KTRY_EKOS_STOP_SIMULATORS();
    KTRY_CLOSE_EKOS();
    KVERIFY_EKOS_IS_HIDDEN();
}

void TestEkosFocus::init()
{
}

static bool focuserSimulatorIdle();

void TestEkosFocus::cleanup()
{
    if (Ekos::Manager::Instance())
        if (Ekos::Manager::Instance()->focusModule())
        {
            Ekos::Manager::Instance()->focusModule()->mainFocuser()->abort();
            // A failed run may still move the focuser back to its start, e.g. after a test skipped: the next test
            // would find it busy
            QTRY_VERIFY_WITH_TIMEOUT(focuserSimulatorIdle(), 60000);
        }
    KTELL_HIDE();
}

// Set the noise of the CCD Simulator used for focusing, wait until the driver confirms it, and return the previous value
static bool setSimulatorNoise(double value, double &previous)
{
    auto camera = Ekos::OpticalTrainManager::Instance()->getCamera(
                      Ekos::Manager::Instance()->focusModule()->mainFocuser()->opticalTrain());
    KVERIFY_SUB(camera != nullptr);
    auto settings = camera->getNumber("SIMULATOR_SETTINGS");
    KVERIFY_SUB(settings.isValid());
    auto noise = settings.findWidgetByName("SIM_NOISE");
    KVERIFY_SUB(noise != nullptr);
    previous = noise->getValue();
    noise->setValue(value);
    camera->sendNewProperty(settings);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(std::abs(camera->getNumber("SIMULATOR_SETTINGS").findWidgetByName("SIM_NOISE")->getValue()
                                          - value) < 1e-6, 5000);
    return true;
}

// Set the time the Focuser Simulator takes per step, wait until the driver confirms it, and return the previous value
static bool setFocuserSimulatorDelay(double microseconds, double &previous)
{
    auto focuser = Ekos::OpticalTrainManager::Instance()->getFocuser(
                       Ekos::Manager::Instance()->focusModule()->mainFocuser()->opticalTrain());
    KVERIFY_SUB(focuser != nullptr);
    auto delay = focuser->getNumber("DELAY");
    KVERIFY_SUB(delay.isValid());
    previous = delay[0].getValue();
    delay[0].setValue(microseconds);
    focuser->sendNewProperty(delay);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(std::abs(focuser->getNumber("DELAY")[0].getValue() - microseconds) < 1e-6, 5000);
    return true;
}

// Current position reported by the Focuser Simulator
static int focuserSimulatorPosition()
{
    auto focuser = Ekos::OpticalTrainManager::Instance()->getFocuser(
                       Ekos::Manager::Instance()->focusModule()->mainFocuser()->opticalTrain());
    if (focuser == nullptr || !focuser->getNumber("ABS_FOCUS_POSITION").isValid())
        return -1;
    return static_cast<int>(focuser->getNumber("ABS_FOCUS_POSITION")[0].getValue());
}

// The Focuser Simulator is not moving
static bool focuserSimulatorIdle()
{
    auto focuser = Ekos::OpticalTrainManager::Instance()->getFocuser(
                       Ekos::Manager::Instance()->focusModule()->mainFocuser()->opticalTrain());
    if (focuser == nullptr || !focuser->getNumber("ABS_FOCUS_POSITION").isValid())
        return true;
    return focuser->getNumber("ABS_FOCUS_POSITION").getState() != IPS_BUSY;
}

void TestEkosFocus::testCaptureStates()
{
    KSKIP_WITHOUT_GSC();
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.");
    KTRY_MOUNT_SYNC(60.0, true, -1);

    // Prepare to detect state change
    KFocusStateList state_list;
    QVERIFY(state_list.handler);

    KTELL("Configure fields.\nCapture a frame.\nExpect PROGRESS, IDLE.");
    KTRY_FOCUS_MOVETO(40000);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 3.0);
    KTRY_FOCUS_DETECT(2, 1, 99);
    QVERIFY2(focusDetectedStars() > 0, NO_STARS_WITH_GSC);
    QTRY_COMPARE_WITH_TIMEOUT(state_list.count(), 2, 5000);
    QCOMPARE(state_list[0], Ekos::FocusState::FOCUS_PROGRESS);
    QCOMPARE(state_list[1], Ekos::FocusState::FOCUS_IDLE);
    state_list.clear();

    KTELL("Move focuser.\nExpect no capture triggered.");
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 3.0);
    KTRY_FOCUS_MOVETO(43210);
    QTest::qWait(1000);
    QCOMPARE(state_list.count(), 0);

    KTRY_FOCUS_GADGET(QPushButton, startLoopB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);

    KTELL("Loop captures.\nAbort loop.\nExpect FRAMING, PROGRESS, ABORTED.");
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 3.0);
    KTRY_FOCUS_CLICK(startLoopB);
    QTRY_VERIFY_WITH_TIMEOUT(state_list.count() >= 1, 5000);
    KTRY_FOCUS_CLICK(stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(state_list.count() >= 3, 5000);
    // the abort is reported once
    QTest::qWait(1000);
    QCOMPARE(state_list.count(), 3);
    QCOMPARE((int)state_list[0], (int)Ekos::FocusState::FOCUS_FRAMING);
    QCOMPARE((int)state_list[1], (int)Ekos::FocusState::FOCUS_PROGRESS);
    QCOMPARE((int)state_list[2], (int)Ekos::FocusState::FOCUS_ABORTED);
    state_list.clear();

    KTRY_FOCUS_GADGET(QCheckBox, focusAutoStarEnabled);
    KTRY_FOCUS_GADGET(QPushButton, resetFrameB);

    QWARN("This test does not wait for the hardcoded timeout to select a star.");

    KTELL("Use a successful automatic star selection (not full-field).\nCapture a frame.\nExpect PROGRESS, IDLE\nCheck star selection.");
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 0.0, 3.0);
    focusAutoStarEnabled->setCheckState(Qt::CheckState::Checked);
    KTRY_FOCUS_DETECT(2, 1, 99);
    QTRY_VERIFY_WITH_TIMEOUT(state_list.count() >= 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);
    KTRY_FOCUS_CLICK(resetFrameB);
    QCOMPARE(state_list[0], Ekos::FocusState::FOCUS_PROGRESS);
    QCOMPARE(state_list[1], Ekos::FocusState::FOCUS_IDLE);
    focusAutoStarEnabled->setCheckState(Qt::CheckState::Unchecked);
    state_list.clear();

    KTELL("Use an unsuccessful automatic star selection (not full-field).\nCapture a frame without stars and noise\nExpect PROGRESS, WAITING.\nCheck star selection.");
    // The frame is too short to show stars. Without noise, it does not show a blob either: the star detection
    // could select it, and Focus would then return to IDLE instead of waiting for a manual star selection.
    double noise = 0;
    QVERIFY(setSimulatorNoise(0, noise));
    auto restoreNoise = qScopeGuard([noise]()
    {
        double ignored;
        setSimulatorNoise(noise, ignored);
    });
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 0.0, 3.0);
    focusAutoStarEnabled->setCheckState(Qt::CheckState::Checked);
    KTRY_FOCUS_DETECT(0.01, 1, 1);
    QTRY_VERIFY_WITH_TIMEOUT(state_list.count() >= 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);
    // the tracking box offered for the manual star selection, before the frame reset
    FITSView * const focusView = Ekos::Manager::Instance()->focusModule()->mainFocuser()->findChild<FITSView *>();
    QVERIFY(focusView != nullptr && focusView->imageData() != nullptr);
    const QRect trackingBox = focusView->getTrackingBox();
    const QSize imageSize(focusView->imageData()->width(), focusView->imageData()->height());
    KTRY_FOCUS_CLICK(resetFrameB);
    focusAutoStarEnabled->setCheckState(Qt::CheckState::Unchecked);
    const QList<Ekos::FocusState> states = state_list;
    state_list.clear();
    QCOMPARE(states[0], Ekos::FocusState::FOCUS_PROGRESS);
    // Regression test: without a detected star, FITSData::getSelectedHFRStar() returns a default star at (0, 0).
    // Focus took it for a selected star, subframed the image corner, found nothing there and returned to IDLE
    // instead of waiting for a manual star selection.
    QCOMPARE(states[1], Ekos::FocusState::FOCUS_WAITING);
    // Regression test: the tracking box for the manual selection is centered in the frame, it used to be
    // placed at the bottom right corner, mostly outside of the frame
    QVERIFY2(QRect(QPoint(0, 0), imageSize).contains(trackingBox),
             qPrintable(QString("tracking box (%1, %2, %3 x %4) outside of the %5 x %6 frame").arg(trackingBox.x())
                        .arg(trackingBox.y()).arg(trackingBox.width()).arg(trackingBox.height())
                        .arg(imageSize.width()).arg(imageSize.height())));
    QVERIFY(std::abs(trackingBox.center().x() - imageSize.width() / 2) <= 2);
    QVERIFY(std::abs(trackingBox.center().y() - imageSize.height() / 2) <= 2);
}

void TestEkosFocus::testDuplicateFocusRequest()
{
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.\nConfigure a fast autofocus.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);
    KTRY_FOCUS_MOVETO(35000);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 0.0, 30);
    KTRY_FOCUS_EXPOSURE(3, 99);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    // Prepare to detect the beginning of the autofocus_procedure
    KFocusProcedureSteps autofocus;
    QVERIFY(autofocus.starting);

    KTELL("Click the autofocus button\nExpect a signal that the procedure starts.\nExpect state change and disabled button.");
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QVERIFY(Ekos::Manager::Instance()->focusModule()->mainFocuser()->status() != Ekos::FOCUS_IDLE);
    QVERIFY(!startFocusB->isEnabled());
    QVERIFY(stopFocusB->isEnabled());

    KTELL("Issue a few autofocus commands at that point through the d-bus entry point\nExpect no parallel procedure start.");
    for (int i = 0; i < 5; i++)
    {
        autofocus.started = false;
        Ekos::Manager::Instance()->focusModule()->mainFocuser()->start();
        QTest::qWait(500);
        QVERIFY(!autofocus.started);
    }

    KTELL("Stop the running autofocus.");
    KTRY_FOCUS_CLICK(stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 5000);
}

void TestEkosFocus::testAutofocusSignalEmission()
{
    KSKIP_WITHOUT_GSC();
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.\nConfigure fast autofocus.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);

    KTRY_FOCUS_MOVETO(35000);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 30);
    KTRY_FOCUS_EXPOSURE(3, 99);
    KTRY_FOCUS_DETECT(3, 1, 99);
    QVERIFY2(focusDetectedStars() > 0, NO_STARS_WITH_GSC);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    // Prepare to detect the beginning of the autofocus_procedure
    KFocusProcedureSteps autofocus;
    QVERIFY(autofocus.starting);

    KTELL("Configure to restart autofocus when it finishes, like Scheduler does.");
    autofocus.completing = connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().data(),
                                   &Ekos::Focus::autofocusComplete,
                                   &autofocus, &KFocusProcedureSteps::handleAutofocusCompleteRestartOnce, Qt::UniqueConnection);
    QVERIFY(autofocus.completing);

    KTELL("Run autofocus, wait for completion.\nHandler restarts a second one immediately.");
    QVERIFY(!autofocus.started);
    QVERIFY(!autofocus.complete);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 60000);

    KTELL("Wait for the second run to finish.\nNo other autofocus started.");
    autofocus.complete = false;
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 60000);
    QVERIFY(!autofocus.started);
}

void TestEkosFocus::testFocusAbort()
{
    KSKIP_WITHOUT_GSC();
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.\nConfigure fast autofocus.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);
    KTRY_FOCUS_MOVETO(35000);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 30);
    KTRY_FOCUS_EXPOSURE(3, 99);
    KTRY_FOCUS_DETECT(3, 1, 99);
    QVERIFY2(focusDetectedStars() > 0, NO_STARS_WITH_GSC);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    // Prepare to detect the beginning of the autofocus_procedure
    KFocusProcedureSteps autofocus;
    QVERIFY(autofocus.starting);
    QVERIFY(autofocus.completing);

    KTELL("Configure to restart autofocus when it finishes, like Scheduler does.");
    autofocus.aborting = connect(Ekos::Manager::Instance()->focusModule()->mainFocuser().data(), &Ekos::Focus::autofocusAborted,
                                 &autofocus, &KFocusProcedureSteps::handleAutofocusAbortedRestartOnce, Qt::UniqueConnection);
    QVERIFY(autofocus.aborting);

    KTELL("Run autofocus, don't wait for the completion signal and abort it.\nHandler restarts a second one immediately.");
    QVERIFY(!autofocus.started);
    QVERIFY(!autofocus.aborted);
    QVERIFY(!autofocus.complete);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    KTRY_FOCUS_CLICK(stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 5000);

    KTELL("Wait for the second run to finish.\nNo other autofocus started.");
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 60000);
    QVERIFY(!autofocus.started);
}

void TestEkosFocus::testFocusAbortWhileFocuserMoves()
{
    KSKIP_WITHOUT_GSC();
    // Regression test: when autofocus was aborted while the focuser was still moving, the arrival of that move was
    // taken for the first leg of the overscan move back to the initial position. The overscan correction was
    // computed from the wrong position, and the focuser ended up near the aborted move's target.
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.\nConfigure a fast autofocus.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);
    const int initialFocusPosition = 35000;
    KTRY_FOCUS_MOVETO(initialFocusPosition);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 50);
    KTRY_FOCUS_EXPOSURE(1, 99);

    KTELL("Slow down the focuser so that each autofocus step takes a few seconds.");
    // 2 ms per step: the first outward step of 5,100 steps takes about 10 seconds
    double delay = 0;
    QVERIFY(setFocuserSimulatorDelay(2000, delay));
    auto restoreDelay = qScopeGuard([delay]()
    {
        double ignored;
        setFocuserSimulatorDelay(delay, ignored);
    });

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);

    KTELL("Start autofocus, abort it as soon as it moves the focuser.");
    KFocusProcedureSteps autofocus;
    bool moving = false;
    auto focuser = Ekos::Manager::Instance()->focusModule()->mainFocuser().get();
    // The lambda captures a local: its context object ends the connection on every return, also a failed check's.
    QObject logContext;
    QMetaObject::Connection logConnection = connect(focuser, &Ekos::Focus::newLog, &logContext, [&moving](const QString & text)
    {
        if (text.contains("Focusing outward by") || text.contains("Focusing inward by"))
            moving = true;
    });
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(moving, 30000);
    disconnect(logConnection);
    KTRY_FOCUS_CLICK(stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 30000);

    KTELL("Expect the focuser back at its initial position, and no further move.");
    QTRY_COMPARE_WITH_TIMEOUT(focuserSimulatorPosition(), initialFocusPosition, 60000);
    // a queued stray move would take seconds to complete
    QTest::qWait(15000);
    QCOMPARE(focuserSimulatorPosition(), initialFocusPosition);
}

void TestEkosFocus::testGuidingSuspendWhileFocusing()
{
    KSKIP_WITHOUT_GSC();
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator\nConfigure a fast autofocus.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);
    KTRY_FOCUS_MOVETO(35000);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 30);
    KTRY_FOCUS_EXPOSURE(3, 99);
    KTRY_FOCUS_DETECT(3, 1, 99);
    QVERIFY2(focusDetectedStars() > 0, NO_STARS_WITH_GSC);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    // Prepare to detect the beginning of the autofocus_procedure
    KFocusProcedureSteps autofocus;
    QVERIFY(autofocus.starting);
    QVERIFY(autofocus.aborting);
    QVERIFY(autofocus.completing);
    QVERIFY(autofocus.notguiding);
    QVERIFY(autofocus.guiding);

    KTRY_FOCUS_GADGET(QCheckBox, focusSuspendGuiding);

    KTELL("Abort the autofocus with guiding set to suspend\nGuiding required to suspend, then required to resume");
    focusSuspendGuiding->setCheckState(Qt::CheckState::Checked);
    QVERIFY(!autofocus.started);
    QVERIFY(!autofocus.aborted);
    QVERIFY(!autofocus.complete);
    QVERIFY(!autofocus.unguided);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QVERIFY(autofocus.unguided);
    Ekos::Manager::Instance()->focusModule()->mainFocuser()->abort();
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 5000);
    QVERIFY(!autofocus.unguided);

    KTELL("Run the autofocus to completion with guiding set to suspend\nGuiding required to suspend, then required to resume\nNo other autofocus started.");
    autofocus.started = autofocus.aborted = false;
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QVERIFY(autofocus.unguided);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 45000);
    QVERIFY(!autofocus.unguided);
    QVERIFY(!autofocus.started);

    KTELL("Abort the autofocus with guiding set to continue\nNo guiding signal emitted");
    focusSuspendGuiding->setCheckState(Qt::CheckState::Unchecked);
    autofocus.started = autofocus.aborted = autofocus.complete = autofocus.unguided = false;
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QVERIFY(!autofocus.unguided);
    Ekos::Manager::Instance()->focusModule()->mainFocuser()->abort();
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 5000);
    QVERIFY(!autofocus.unguided);

    KTELL("Run the autofocus to completion with guiding set to continue\nNo guiding signal emitted\nNo other autofocus started.");
    autofocus.started = autofocus.aborted = false;
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QVERIFY(!autofocus.unguided);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 45000);
    QVERIFY(!autofocus.unguided);
    QVERIFY(!autofocus.started);
}

void TestEkosFocus::testFocusWhenMountFlips()
{
    KSKIP_WITHOUT_GSC();
    KTELL("Slew high, east of the meridian.\nConfigure a fast autofocus.");
    KTRY_FOCUS_SHOW();
    // far enough east that the slew and the focus configuration complete before the meridian
    KTRY_MOUNT_SYNC(60.0, true, +90.0 / 3600);
    KTRY_FOCUS_MOVETO(35000);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 5);
    KTRY_FOCUS_EXPOSURE(3, 99);
    KTRY_FOCUS_DETECT(3, 1, 99);
    QVERIFY2(focusDetectedStars() > 0, NO_STARS_WITH_GSC);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    // Prepare to detect the states of the autofocus_procedure
    KFocusProcedureSteps autofocus;
    QVERIFY(autofocus.starting);
    QVERIFY(autofocus.aborting);
    QVERIFY(autofocus.completing);

    KTELL("Ensure flip is enabled on meridian.\n.Start a standard autofocus.");
    Ekos::Manager::Instance()->mountModule()->setMeridianFlipValues(true, 0);
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->mountModule()->meridianFlipEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->mountModule()->meridianFlipValue() == 0, 1000);
    QVERIFY(!autofocus.started);
    QVERIFY(!autofocus.aborted);
    QVERIFY(!autofocus.complete);
    // The mount must still be east of the meridian, otherwise the flip already happened before autofocus.
    // Start autofocus a few seconds before the meridian, so that the flip occurs while it is running.
    QVERIFY2(Ekos::Manager::Instance()->mountModule()->hourAngle() < -8.0 / 3600,
             "Mount reached the meridian before autofocus could be configured");
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->mountModule()->hourAngle() >= -8.0 / 3600, 120000);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 5000);

    KTELL("Wait for the meridian flip to occur.\nCheck procedure aborts while flipping.");
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->mountModule()->status() == ISD::Mount::MOUNT_SLEWING, 15000);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 5000);

    KTELL("Wait for the flip to end.");
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->mountModule()->status() == ISD::Mount::MOUNT_TRACKING, 120000);

    KTELL("Start the procedure again.\nExpect the procedure to succeed.");
    autofocus.started = false;
    autofocus.aborted = false;
    autofocus.complete = false;
    KTRY_FOCUS_CLICK(startFocusB);
    // This autofocus usually completes in about 40 s, but the number of steps depends on the CCD Simulator's
    // noise: one run in five needed 67 s
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 120000);
}

void TestEkosFocus::testFocusWhenHFRChecking()
{
    KSKIP_WITHOUT_GSC();
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.\nConfigure a fast autofocus.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);
    int initialFocusPosition = 35000;
    KTRY_FOCUS_MOVETO(initialFocusPosition);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 50);
    KTRY_FOCUS_EXPOSURE(3, 99);
    KTRY_FOCUS_DETECT(3, 1, 99);
    QVERIFY2(focusDetectedStars() > 0, NO_STARS_WITH_GSC);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    // Prepare to detect the beginning of the autofocus_procedure
    KFocusProcedureSteps autofocus;
    QVERIFY(autofocus.starting);
    QVERIFY(autofocus.aborting);
    QVERIFY(autofocus.completing);

    KTELL("Run a standard autofocus.\nRun a HFR check.\nExpect no effect on the procedure.");
    QVERIFY(!autofocus.started);
    QVERIFY(!autofocus.aborted);
    QVERIFY(!autofocus.complete);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 10000);

    KTELL("Wait a little, run a first HFR check while the procedure runs.");
    QTest::qWait(3000);
    Ekos::Manager::Instance()->focusModule()->mainFocuser()->checkFocus(0.1);

    KTELL("Expect procedure to succeed nonetheless.");
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 90000);

    KTELL("Run a second HFR check that would start an autofocus.");
    autofocus.complete = false;
    Ekos::Manager::Instance()->focusModule()->mainFocuser()->checkFocus(0.1);

    KTELL("Expect procedure to start properly.\nAbort the procedure manually.\nRun a third HFR check.");
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 10000);
    KTRY_FOCUS_CLICK(stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 10000);

    KTELL("Expect autofocus to start properly.\nChange settings so that the procedure fails now.\nExpect a failure.");
    autofocus.aborted = autofocus.complete = false;
    Ekos::Manager::Instance()->focusModule()->mainFocuser()->checkFocus(0.1);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 10000);
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 0.1, 0.1);
    KTRY_FOCUS_EXPOSURE(0.1, 1);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 90000);
    KTRY_FOCUS_CHECK_POSITION_WITH_TIMEOUT(initialFocusPosition, 5000);

    KTELL("Run a fourth HFR check.\nExpect autofocus to complete.");
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 50);
    KTRY_FOCUS_EXPOSURE(3, 99);
    autofocus.aborted = autofocus.complete = false;
    Ekos::Manager::Instance()->focusModule()->mainFocuser()->checkFocus(0.1);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.complete, 90000);
}

void TestEkosFocus::testFocusFailure()
{
    KTELL("Sync high on meridian to avoid jitter in CCD Simulator");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);

    KTELL("Configure an autofocus that cannot see any star, so that the initial setup fails.");
    KTRY_FOCUS_MOVETO(10000);
    KTRY_FOCUS_CONFIGURE("SEP", "Polynomial", 0.0, 1.0, 0.1);
    KTRY_FOCUS_EXPOSURE(0.01, 1);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    // Prepare to detect the beginning of the autofocus_procedure
    KFocusProcedureSteps autofocus;
    QVERIFY(autofocus.starting);
    QVERIFY(autofocus.aborting);
    QVERIFY(autofocus.completing);

    KTELL("Run the autofocus, wait for the completion signal.\nExpect no further autofocus started as we are not running a sequence.");
    QVERIFY(!autofocus.started);
    QVERIFY(!autofocus.aborted);
    QVERIFY(!autofocus.complete);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 30000);
    QVERIFY(!autofocus.started);

    QSKIP("Skipping abort test for device limits, focus algorithms are too sensitive to CCD Sim noise.");

    KTELL("Configure an autofocus that can see stars but is too far off and cannot achieve focus, so that the procedure fails.");
    KTRY_FOCUS_MOVETO(25000);
    QWARN("Iterative and Polynomial are too easily successful for this test.");
    KTRY_FOCUS_CONFIGURE("SEP", "Linear", 0.0, 100.0, 1.0);
    KTRY_FOCUS_EXPOSURE(5, 99);
    KTRY_FOCUS_GADGET(QDoubleSpinBox, maxTravelIN);
    maxTravelIN->setValue(2000);

    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);
    autofocus.started = false;
    autofocus.aborted = false;
    autofocus.complete = false;

    KTELL("Run the autofocus, wait for the completion signal.\nNo further autofocus started as we are not running a sequence.");
    QVERIFY(!autofocus.started);
    QVERIFY(!autofocus.aborted);
    QVERIFY(!autofocus.complete);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.aborted, 240000);
    QVERIFY(!autofocus.started);
}

void TestEkosFocus::testFocusDiagnosis()
{
    Ekos::DiagnosisManager *diagnosis = Ekos::Manager::Instance()->diagnosisManager();
    QVERIFY(diagnosis);
    diagnosis->clear();

    QList<QJsonObject> reports;
    QList<QJsonObject> updates;
    const auto reportsConnection = connect(diagnosis, &Ekos::DiagnosisManager::newDiagnosis, this,
                                           [&reports](const QString & module, const QJsonObject & report)
    {
        if (module == "focus")
            reports << report;
    });
    const auto updatesConnection = connect(diagnosis, &Ekos::DiagnosisManager::diagnosisUpdated, this,
                                           [&updates](const QJsonObject & update)
    {
        updates << update;
    });
    auto disconnectAll = qScopeGuard([reportsConnection, updatesConnection]()
    {
        disconnect(reportsConnection);
        disconnect(updatesConnection);
    });

    KTELL("Sync high on meridian to avoid jitter in CCD Simulator");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);

    KTELL("Configure an autofocus that cannot see any star, as testFocusFailure does.");
    KTRY_FOCUS_MOVETO(10000);
    KTRY_FOCUS_CONFIGURE("SEP", "Polynomial", 0.0, 1.0, 0.1);
    KTRY_FOCUS_EXPOSURE(0.01, 1);

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);

    KFocusProcedureSteps autofocus;
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 500);
    // An earlier test may have left a run whose failed frame was still being measured: its report arrives late.
    // While this run is in progress, a late measurement is dropped, so only this run's report counts.
    reports.clear();

    KTELL("The failed run gets one report, with the reason it failed.");
    QTRY_VERIFY_WITH_TIMEOUT(!reports.isEmpty(), 60000);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 10000);
    const QJsonObject report = reports.last();
    QCOMPARE(report["module"].toString(), QString("focus"));
    QCOMPARE(report["reasonKey"].toString(), QString("no_stars"));
    QCOMPARE(report["train"].toString(), Ekos::Manager::Instance()->focusModule()->mainFocuser()->opticalTrain());
    QStringList items;
    for (const auto &item : report["items"].toArray())
        items << item.toObject()["id"].toString();
    QVERIFY2(items.contains("focus_exposure_raise"), qPrintable(QJsonDocument(report).toJson()));
    // One report per run
    QTest::qWait(2000);
    QCOMPARE(reports.size(), 1);

    KTELL("Raising the exposure from the diagnosis changes it and starts autofocus again.");
    autofocus.started = false;
    const QJsonObject result = diagnosis->apply(report["id"].toString(), "focus_exposure_raise", true);
    QVERIFY2(result["state"].toString() != "refused", qPrintable(QJsonDocument(result).toJson()));
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusExposure);
    QCOMPARE(focusExposure->value(), 1.0);
    QTRY_VERIFY_WITH_TIMEOUT(autofocus.started, 10000);
    bool applied = false;
    for (const auto &update : updates)
        applied = applied || (update["itemId"].toString() == "focus_exposure_raise" && update["state"].toString() == "done");
    QVERIFY(applied);

    // Stopping the retried run is an abort: no new report
    Ekos::Manager::Instance()->focusModule()->mainFocuser()->abort();
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 30000);
    QTest::qWait(1000);
    QCOMPARE(reports.size(), 1);
}

void TestEkosFocus::testAutofocusNeverReachesFocus()
{
    KSKIP_WITHOUT_GSC();
    Ekos::DiagnosisManager *diagnosis = Ekos::Manager::Instance()->diagnosisManager();
    QVERIFY(diagnosis);
    diagnosis->clear();
    auto focusModule = Ekos::Manager::Instance()->focusModule();

    QList<QJsonObject> reports;
    bool complete = false;
    bool aborted = false;
    // The code of every abort: a retry emits the code of the failed attempt, the end of a run without a retry left
    // emits a forced abort
    QList<Ekos::AutofocusFailReason> abortCodes;
    const auto reportsConnection = connect(diagnosis, &Ekos::DiagnosisManager::newDiagnosis, this,
                                           [&reports](const QString & module, const QJsonObject & report)
    {
        if (module == "focus")
            reports << report;
    });
    const auto abortedConnection = connect(focusModule, &Ekos::FocusModule::autofocusAborted, this,
                                           [&](const QString &, const QString &, const bool, const Ekos::AutofocusFailReason reason,
                                               const QString &, const QString &)
    {
        abortCodes << reason;
        aborted = true;
    });
    const auto completeConnection = connect(focusModule, &Ekos::FocusModule::autofocusComplete, this,
                                            [&complete](double, const QString &, const QString &, const bool, const QString &,
                                                const QString &, const QString &)
    {
        complete = true;
    });
    double previousDelay = 0;
    QVERIFY(setFocuserSimulatorDelay(0, previousDelay));
    auto restore = qScopeGuard([ = ]()
    {
        disconnect(reportsConnection);
        disconnect(abortedConnection);
        disconnect(completeConnection);
        double unused;
        setFocuserSimulatorDelay(previousDelay, unused);
    });

    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.\nConfigure Linear 1 Pass measuring the HFR.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);
    KTRY_FOCUS_CONFIGURE("SEP", "Linear 1 Pass", 0.0, 100.0, 1.0);
    KTRY_FOCUS_EXPOSURE(2, 99);
    KTRY_FOCUS_GADGET(QComboBox, focusStarMeasure);
    focusStarMeasure->setCurrentIndex(Ekos::Focus::FOCUS_STAR_HFR);
    KTRY_FOCUS_GADGET(QGroupBox, focusDonut);
    focusDonut->setChecked(false);
    KTRY_FOCUS_GADGET(QGroupBox, focusScanStartPos);
    focusScanStartPos->setChecked(false);
    KTRY_FOCUS_GADGET(QSpinBox, focusTicks);
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusOutSteps);
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusMaxTravel);
    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    // The tests after this one use the step size and the other settings as they were
    auto restoreSettings = qScopeGuard([focusStarMeasure, focusDonut, focusScanStartPos, focusTicks, focusMaxTravel,
                                        measure = focusStarMeasure->currentIndex(), donut = focusDonut->isChecked(),
                                        scan = focusScanStartPos->isChecked(), ticks = focusTicks->value(),
                                        travel = focusMaxTravel->value()]()
    {
        focusStarMeasure->setCurrentIndex(measure);
        focusDonut->setChecked(donut);
        focusScanStartPos->setChecked(scan);
        focusTicks->setValue(ticks);
        focusMaxTravel->setValue(travel);
    });

    // The CCD Simulator is in focus at 36,700
    KTELL("Run autofocus around focus: it succeeds and stores the in-focus HFR of the train.");
    KTRY_FOCUS_MOVETO(37500);
    focusTicks->setValue(2500);
    focusMaxTravel->setValue(std::max(10000.0, 2.0 * focusOutSteps->value() * 2500));
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 5000);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(complete || aborted, 600000);
    QVERIFY2(complete, "autofocus around focus failed");
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 30000);
    const int goodPosition = focuserSimulatorPosition();
    QVERIFY2(qAbs(goodPosition - 36700) < 2500, qPrintable(QString::number(goodPosition)));

    KTELL("Start far from focus with steps of 200, too small to change the stars there.\n"
          "Autofocus fails as never reaching focus, retried as any failure, instead of a success far from focus.");
    KTRY_FOCUS_MOVETO(60000);
    focusTicks->setValue(200);
    complete = false;
    aborted = false;
    abortCodes.clear();
    reports.clear();
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 5000);
    KTRY_FOCUS_CLICK(startFocusB);
    // The report comes when the run is over, after any retries
    QTRY_VERIFY_WITH_TIMEOUT(complete || !reports.isEmpty(), 900000);
    QVERIFY2(!complete, "autofocus far from focus reported success");
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 60000);
    const QJsonObject report = reports.last();
    QStringList items;
    for (const auto &item : report["items"].toArray())
        items << item.toObject()["id"].toString();
    // Linear 1 Pass extends a run whose stars still shrink at its end. With the simulator's noise it may walk toward
    // focus until it runs out of steps: that is a failure too, which also suggests the last good focus.
    const QString reasonKey = report["reasonKey"].toString();
    if (reasonKey == "max_iterations")
    {
        QWARN("Linear 1 Pass walked toward focus until it ran out of steps");
        QVERIFY2(items.contains("focus_goto_last_good"), qPrintable(QJsonDocument(report).toJson()));
    }
    else
    {
        QCOMPARE(reasonKey, QString("no_minimum"));
        // A run that never reached focus is an ordinary failure: Focus retries it as any other, and the run ends
        // as a forced abort after the retries
        QStringList codes;
        for (const auto code : abortCodes)
            codes << Ekos::AutofocusFailReasonStr[code];
        QVERIFY2(abortCodes.contains(Ekos::FOCUS_FAIL_NO_MINIMUM) && abortCodes.last() == Ekos::FOCUS_FAIL_FORCE_ABORT,
                 qPrintable(codes.join(", ")));
        QVERIFY2(items.contains("focus_near_focus"), qPrintable(QJsonDocument(report).toJson()));
        // The CCD Simulator's filter wheel keeps the last good position of the filter
        QVERIFY2(items.first() == "focus_goto_last_good", qPrintable(QJsonDocument(report).toJson()));
    }

    KTELL("Moving to the last good focus from the diagnosis takes the focuser there.");
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 30000);
    const QJsonObject result = diagnosis->apply(report["id"].toString(), "focus_goto_last_good", true);
    QVERIFY2(result["state"].toString() != "refused", qPrintable(QJsonDocument(result).toJson()));
    QTRY_COMPARE_WITH_TIMEOUT(focuserSimulatorPosition(), goodPosition, 30000);
}

void TestEkosFocus::testFailedAutofocusKeepsPosition_data()
{
    QTest::addColumn<bool>("starsInLateFrame");

    // No stars in any frame, as under thick clouds
    QTest::newRow("NoStars") << false;
    // The clouds thin out just when the last attempt has failed
    QTest::newRow("StarsInLateFrame") << true;
}

void TestEkosFocus::testFailedAutofocusKeepsPosition()
{
    // Regression test: under clouds, an autofocus that failed for lack of stars moved the focuser away from where it
    // started. A retry that found the focuser already at its start position nudged it by 3 steps and started from
    // there. When the last attempt had failed, one more frame was still captured, and with stars in it the scan for
    // the start position moved the focuser by a scan step before the run ended. With the scheduler's retries over an
    // hour of clouds, the focuser ended up 700 steps (2 mm) out of focus.
    QFETCH(bool, starsInLateFrame);

    auto focuser = Ekos::Manager::Instance()->focusModule()->mainFocuser().get();
    double previousDelay = 0;
    QVERIFY(setFocuserSimulatorDelay(0, previousDelay));

    KTELL("Sync high on meridian to avoid jitter in CCD Simulator.\nConfigure Linear 1 Pass with the scan for the "
          "start position on retries.");
    KTRY_FOCUS_SHOW();
    KTRY_MOUNT_SYNC(60.0, true, -1);
    KTRY_FOCUS_CONFIGURE("SEP", "Linear 1 Pass", 0.0, 100.0, 1.0);
    KTRY_FOCUS_GADGET(QComboBox, focusStarMeasure);
    KTRY_FOCUS_GADGET(QGroupBox, focusDonut);
    KTRY_FOCUS_GADGET(QGroupBox, focusScanStartPos);
    KTRY_FOCUS_GADGET(QCheckBox, focusScanAlwaysOn);
    KTRY_FOCUS_GADGET(QSpinBox, focusTicks);
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusExposure);
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusGain);
    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    // The tests after this one use the settings as they were
    auto restoreSettings = qScopeGuard([focusStarMeasure, focusDonut, focusScanStartPos, focusScanAlwaysOn, focusTicks,
                                        measure = focusStarMeasure->currentIndex(), donut = focusDonut->isChecked(),
                                        scan = focusScanStartPos->isChecked(), alwaysOn = focusScanAlwaysOn->isChecked(),
                                        ticks = focusTicks->value(), previousDelay]()
    {
        focusStarMeasure->setCurrentIndex(measure);
        focusDonut->setChecked(donut);
        focusScanStartPos->setChecked(scan);
        focusScanAlwaysOn->setChecked(alwaysOn);
        focusTicks->setValue(ticks);
        double unused;
        setFocuserSimulatorDelay(previousDelay, unused);
    });
    focusStarMeasure->setCurrentIndex(Ekos::Focus::FOCUS_STAR_HFR);
    focusDonut->setChecked(false);
    // As on the rig: the scan only runs when a failed autofocus is retried
    focusScanStartPos->setChecked(true);
    focusScanAlwaysOn->setChecked(false);
    focusTicks->setValue(500);

    // The CCD Simulator is in focus at 36,700
    const int startPosition = 36700;
    KTRY_FOCUS_MOVETO(startPosition);
    KTELL("Expose so short that no star is detected, as under clouds.");
    KTRY_FOCUS_EXPOSURE(0.01, 1);

    // Where each failed attempt moves the focuser back to, and the frames captured after the last attempt failed
    QList<int> moveBackPositions;
    int lateCaptures = 0;
    bool finished = false;
    const QRegularExpression moveBack("moving back to initial focus position ([0-9.,\\s]+)\\.");
    const auto logConnection = connect(focuser, &Ekos::Focus::newLog, this, [&](const QString & text)
    {
        const QRegularExpressionMatch match = moveBack.match(text);
        if (match.hasMatch())
        {
            QString digits = match.captured(1);
            digits.remove(QRegularExpression("[^0-9]"));
            moveBackPositions << digits.toInt();
            // The last of the three attempts has failed: from now on the sky clears
            if (moveBackPositions.size() == 3 && starsInLateFrame)
            {
                focusGain->setValue(99);
                focusExposure->setValue(2);
            }
        }
        else if (text.contains("Capturing image...") && moveBackPositions.size() >= 3)
            lateCaptures++;
    });
    const auto statusConnection = connect(focuser, &Ekos::Focus::newStatus, this, [&finished](Ekos::FocusState state,
                                          const QString &)
    {
        if (state == Ekos::FOCUS_ABORTED || state == Ekos::FOCUS_FAILED || state == Ekos::FOCUS_COMPLETE)
            finished = true;
    });
    auto disconnectAll = qScopeGuard([logConnection, statusConnection]()
    {
        disconnect(logConnection);
        disconnect(statusConnection);
    });

    KTELL("Run autofocus: all attempts fail, and the run ends where it started.");
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 5000);
    KTRY_FOCUS_CLICK(startFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(finished, 300000);
    QTRY_VERIFY_WITH_TIMEOUT(focuserSimulatorIdle(), 30000);
    // A frame or a move that would still follow the end of the run
    QTest::qWait(5000);

    QStringList positions;
    for (const int position : moveBackPositions)
        positions << QString::number(position);
    qInfo() << "Attempts moved back to" << positions.join(", ") << "- frames after the last failure:" << lateCaptures
            << "- focuser at" << focuserSimulatorPosition();
    QCOMPARE(moveBackPositions.size(), 3);
    for (const int position : moveBackPositions)
        QVERIFY2(position == startPosition, qPrintable("Attempts moved back to " + positions.join(", ")));
    QVERIFY2(lateCaptures == 0, qPrintable(QString("%1 frame(s) captured after the last attempt failed").arg(lateCaptures)));
    QCOMPARE(focuserSimulatorPosition(), startPosition);
    QVERIFY(focuserSimulatorIdle());
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 5000);
}

void TestEkosFocus::testTiltSettingsPerTrain()
{
    KTRY_FOCUS_SHOW();
    QSharedPointer<Ekos::Focus> focus = Ekos::Manager::Instance()->focusModule()->mainFocuser();
    const int train = Ekos::OpticalTrainManager::Instance()->id(focus->opticalTrain());
    QVERIFY(train >= 0);
    const QVariantMap previous = focus->tiltSettings(train);
    auto restore = qScopeGuard([focus, train, previous]()
    {
        focus->setTiltSettings(train, previous);
    });

    const QVariantMap tilt = {{"plateType", 1}, {"radius", 71.5}, {"screwPitch", 0.7}};
    focus->setTiltSettings(train, tilt);
    QCOMPARE(focus->tiltSettings(train), tilt);

    // Saved at once, as metadata of the Focus settings of the train
    auto stored = [train]()
    {
        Ekos::OpticalTrainSettings::Instance()->setOpticalTrainID(train);
        return Ekos::OpticalTrainSettings::Instance()->getMetadata(Ekos::OpticalTrainSettings::Focus,
                Ekos::Focus::TILT_METADATA).toMap();
    };
    QCOMPARE(stored().value("radius").toDouble(), 71.5);
    QCOMPARE(stored().value("plateType").toInt(), 1);

    // Never a setting: the Focus settings of the train leave the metadata out
    Ekos::OpticalTrainSettings::Instance()->setOpticalTrainID(train);
    QVariantMap settings = Ekos::OpticalTrainSettings::Instance()->getOneSetting(Ekos::OpticalTrainSettings::Focus)
                           .toJsonObject().toVariantMap();
    QVERIFY(!settings.isEmpty());
    QVERIFY(!settings.contains(Ekos::OpticalTrainSettings::METADATA_KEY));

    // Focus saving its settings keeps it: change a setting and let it settle
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusExposure);
    const double exposure = focusExposure->value();
    focusExposure->setValue(exposure + 0.5);
    QTest::qWait(1500);
    focusExposure->setValue(exposure);
    QTest::qWait(1500);
    QCOMPARE(stored().value("radius").toDouble(), 71.5);

    // Loading the train's Focus settings, e.g. when the train is selected again, keeps it, and it never becomes an
    // option
    focus->setAllSettings(settings);
    QCOMPARE(focus->tiltSettings(train).value("radius").toDouble(), 71.5);
    QVERIFY(!Options::self()->property(Ekos::OpticalTrainSettings::METADATA_KEY).isValid());
    QVERIFY(!Options::self()->property(Ekos::Focus::TILT_METADATA).isValid());
}

void TestEkosFocus::testCanAutoFocusWithoutFocuser()
{
    KTRY_FOCUS_SHOW();
    Ekos::FocusModule *focusModule = Ekos::Manager::Instance()->focusModule();
    Ekos::OpticalTrainManager *otm = Ekos::OpticalTrainManager::Instance();
    QSharedPointer<Ekos::Focus> mainFocuser = focusModule->mainFocuser();
    const QString primaryTrain = mainFocuser->opticalTrain();
    const QString noFocuserTrain = "No Focuser Train";

    KTELL("Precondition: the main focuser train has a focuser capable of autofocus.");
    QVERIFY(mainFocuser->canAutoFocus());
    QVERIFY(focusModule->canAutoFocus(primaryTrain));

    KTELL("Create an optical train without focuser.");
    QVariantMap train;
    train["name"] = noFocuserTrain;
    train["mount"] = "Telescope Simulator";
    train["camera"] = "CCD Simulator";
    train["filterwheel"] = "-";
    train["focuser"] = "-";
    otm->addOpticalTrain(QJsonObject::fromVariantMap(train));
    QTRY_VERIFY_WITH_TIMEOUT(otm->id(noFocuserTrain) >= 0, 5000);

    // restore the main focuser train and remove the extra train, even if the test fails
    auto restore = qScopeGuard([&]()
    {
        mainFocuser->opticalTrainCombo->setCurrentText(primaryTrain);
        const int id = focusModule->findFocuser(noFocuserTrain, false);
        if (id > 0)
            Q_EMIT focusModule->focusTabs->tabCloseRequested(id);
        otm->removeOpticalTrain(noFocuserTrain);
    });

    QTRY_COMPARE_WITH_TIMEOUT(mainFocuser->opticalTrain(), primaryTrain, 5000);

    KTELL("Query autofocus capability by train name, as the Scheduler does.\n"
          "Expect a new focuser tab and no autofocus capability.");
    const int count = focusModule->focuserCount();
    QVERIFY(!focusModule->canAutoFocus(noFocuserTrain));
    QCOMPARE(focusModule->focuserCount(), count + 1);
    const int newId = focusModule->findFocuser(noFocuserTrain, false);
    QVERIFY(newId > 0);
    QCOMPARE(focusModule->focuser(newId)->opticalTrain(), noFocuserTrain);
    QVERIFY(!focusModule->canAutoFocus(noFocuserTrain));
    QCOMPARE(focusModule->focuserCount(), count + 1);

    KTELL("Close the additional focuser tab.");
    Q_EMIT focusModule->focusTabs->tabCloseRequested(newId);
    QTRY_COMPARE_WITH_TIMEOUT(focusModule->focuserCount(), count, 5000);

    KTELL("Switch the main focuser to the train without focuser.\nExpect no autofocus capability.");
    {
        KTRY_SET_COMBO(mainFocuser.get(), opticalTrainCombo, noFocuserTrain);
    }
    QVERIFY(!mainFocuser->canAutoFocus());

    KTELL("Switch back to the primary train.\nExpect autofocus capability again.");
    {
        KTRY_SET_COMBO(mainFocuser.get(), opticalTrainCombo, primaryTrain);
    }
    QTRY_VERIFY_WITH_TIMEOUT(mainFocuser->canAutoFocus(), 5000);
}

void TestEkosFocus::testStarDetection_data()
{
    QTest::addColumn<QString>("NAME");
    QTest::addColumn<QString>("RA");
    QTest::addColumn<QString>("DEC");

    // Altitude computation taken from SchedulerJob::findAltitude
    GeoLocation * const geo = KStarsData::Instance()->geo();
    KStarsDateTime const now(KStarsData::Instance()->lt());
    KSNumbers const numbers(now.djd());
    CachingDms const LST = geo->GSTtoLST(geo->LTtoUT(now).gst());

    // std::list<char const *> Objects = { "Polaris", "Mizar", "M 51", "M 13", "M 47", "Vega", "NGC 2238", "M 81" };
    std::list<char const *> Objects = { "Polaris", "Mizar", "M 51", "M 47", "Vega", "M 81" };
    size_t count = 0;

    for (auto name : Objects)
    {
        SkyObject const * const so = KStars::Instance()->data()->objectNamed(name);
        if (so != nullptr)
        {
            SkyObject o(*so);
            o.updateCoordsNow(&numbers);
            o.EquatorialToHorizontal(&LST, geo->lat());
            if (10.0 < o.alt().Degrees())
            {
                QTest::addRow("%s", name)
                        << name
                        << o.ra().toHMSString()
                        << o.dec().toDMSString();
                count++;
            }
            else QWARN(QString("Fixture '%1' altitude is '%2' degrees, discarding.").arg(name).arg(
                               so->alt().Degrees()).toStdString().c_str());
        }
    }

    if (!count)
        QSKIP("No usable fixture objects, bypassing test.");
}

void TestEkosFocus::testStarDetection()
{
    KSKIP_WITHOUT_GSC();
    Ekos::Manager * const ekos = Ekos::Manager::Instance();
    QVERIFY(ekos);

    QFETCH(QString, NAME);
    QFETCH(QString, RA);
    QFETCH(QString, DEC);

    KTELL(QString(NAME + "\nSlew to %1/%2.").arg(qPrintable(RA)).arg(qPrintable(DEC)));
    QTRY_VERIFY_WITH_TIMEOUT(ekos->mountModule() != nullptr, 5000);
    ekos->mountModule()->setMeridianFlipValues(false, 0);
    dms ra = dms::fromString(RA, false);
    dms de = dms::fromString(DEC, true);
    // a sync does not move the simulated mount to the object, it has to slew
    KTRY_MOUNT_SLEW_AND_TRACK(ra.Hours(), de.Degrees());

    KTELL(NAME + "\nWait for Focus to come up\nSwitch to Focus tab.");
    KTRY_FOCUS_SHOW();

    KTRY_FOCUS_GADGET(QPushButton, startFocusB);
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB);
    QTRY_VERIFY_WITH_TIMEOUT(startFocusB->isEnabled(), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(!stopFocusB->isEnabled(), 1000);

    KTRY_FOCUS_GADGET(QLabel, starsOut);

    KTELL(NAME + "\nMove focuser to see stars.");
    KTRY_FOCUS_MOVETO(35000);

    KTELL(NAME + "\nRun the detection with SEP.");
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 3.0);
    KTRY_FOCUS_DETECT(1, 3, 99);
    QVERIFY2(focusDetectedStars() > 0, NO_STARS_WITH_GSC);
    QTRY_VERIFY_WITH_TIMEOUT(starsOut->text().toInt() >= 1, 5000);

    KTELL(NAME + "\nRun the detection with Centroid.");
    KTRY_FOCUS_CONFIGURE("Centroid", "Iterative", 0.0, 100.0, 3.0);
    KTRY_FOCUS_DETECT(1, 3, 99);
    QTRY_VERIFY_WITH_TIMEOUT(starsOut->text().toInt() >= 1, 5000);

    KTELL(NAME + "\nRun the detection with Threshold (no full-field).");
    KTRY_FOCUS_CONFIGURE("Threshold", "Iterative", 0.0, 0.0, 3.0);
    KTRY_FOCUS_DETECT(1, 3, 99);
    QTRY_VERIFY_WITH_TIMEOUT(starsOut->text().toInt() >= 1, 5000);

    KTELL(NAME + "\nRun the detection with Gradient (no full-field).");
    KTRY_FOCUS_CONFIGURE("Gradient", "Iterative", 0.0, 0.0, 3.0);
    KTRY_FOCUS_DETECT(1, 3, 99);
    QTRY_VERIFY_WITH_TIMEOUT(starsOut->text().toInt() >= 1, 5000);

    KTELL(NAME + "\nRun the detection with SEP (8s capture).");
    KTRY_FOCUS_CONFIGURE("SEP", "Iterative", 0.0, 100.0, 3.0);
    KTRY_FOCUS_DETECT(8, 1, 99);
    QTRY_VERIFY_WITH_TIMEOUT(starsOut->text().toInt() >= 1, 5000);

    KTELL(NAME + "\nRun the detection with SEP\nFull-field with various values\nHFR averaged on 3 frames.");
    for (double inner = 0.0; inner < 100.0; inner += 43.0)
    {
        for (double outer = 100.0; inner < outer; outer -= 42.0)
        {
            KTRY_FOCUS_CONFIGURE("SEP", "Iterative", inner, outer, 3.0);
            KTRY_FOCUS_DETECT(1, 2, 99);
        }
    }

    KTELL(NAME + "\nRun the detection with Threshold, full-field.");
    for (double threshold = 80.0; threshold < 99.0; threshold += 13.3)
    {
        KTRY_FOCUS_GADGET(QDoubleSpinBox, focusThreshold);
        focusThreshold->setValue(threshold);
        KTRY_FOCUS_CONFIGURE("Threshold", "Iterative", 0, 0.0, 3.0);
        KTRY_FOCUS_DETECT(1, 1, 99);
    }
}

QTEST_KSTARS_MAIN(TestEkosFocus)

#endif // HAVE_INDI
