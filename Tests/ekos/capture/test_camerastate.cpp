/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/capture/camerastate.h"
#include "ekos/capture/capturedeviceadaptor.h"
#include "ekos/capture/refocusstate.h"
#include "ekos/capture/sequencejob.h"
#include "ekos/manager/meridianflipstate.h"
#include "kstarsdata.h"
#include "Options.h"

#include "../../testhelpers.h"

#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>

// Tests the in-sequence focus decisions of CameraState::startFocusIfRequired(), in particular that focusing runs with
// the filter of the capture job even if another module (e.g. Align) changed the filter since the last frame.
// CameraState only talks to the filter manager through signals, and learns about the filter wheel through
// setCurrentFilterPosition() and setFilterManagerState(), so the tests play the part of the filter manager.
class TestCameraState : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void testTrackingLossAfterFlipAcceptance();
        void testFlipErrorAbortsOnce();
        void testFlipPossibleAfterError();
        void testFlipNotCompleted_data();
        void testFlipNotCompleted();
        void cleanupTestCase();
        void init();
        void cleanup();

        void testFocusWaitsForJobFilter_data();
        void testFocusWaitsForJobFilter();
        void testFocusWithJobFilterInPlace();
        void testNoFilterChangeWithoutFilters_data();
        void testNoFilterChangeWithoutFilters();
        void testAdaptiveFocusKeepsFilter();
        void testResetSequenceStatus();
        void testSwapSequences();
        void testNoFocusRequired();
        void testFocusFallsBackIfFilterUnchanged();
        void testNewJobClearsFilterRequest();

        void testGuideDeviationTimeout_data();
        void testGuideDeviationTimeout();

        void testFocusAbortedAbortsOnlyRunningCapture_data();
        void testFocusAbortedAbortsOnlyRunningCapture();

    private:
        enum Trigger
        {
            TRIGGER_TIME,
            TRIGGER_USER,
            TRIGGER_MERIDIAN_FLIP,
            TRIGGER_TIME_AND_MERIDIAN_FLIP,
            TRIGGER_HFR
        };

        static constexpr int lumPosition = 1;
        static constexpr int haPosition = 2;

        // Create a light frame job for the Ha filter, with Lum in place as Align leaves it
        void createState(int jobFilter = haPosition, int currentFilter = lumPosition);
        void setTrigger(Trigger trigger);
        void record();

        QSharedPointer<Ekos::CaptureDeviceAdaptor> m_Devices;
        QSharedPointer<Ekos::CameraState> m_State;
        QSharedPointer<Ekos::SequenceJob> m_Job;

        // Signals emitted by the camera state, in order
        QStringList m_Events;
        QList<int> m_FilterPositions;
        QList<Ekos::FilterManager::FilterPolicy> m_FilterPolicies;

        bool m_EnforceRefocusEveryN { false };
        uint m_RefocusEveryN { 0 };
        bool m_EnforceAutofocusOnTemperature { false };
        bool m_EnforceAutofocusHFR { false };
        bool m_FocusAdaptive { false };
};

Q_DECLARE_METATYPE(Ekos::FilterManager::FilterPolicy)

void TestCameraState::initTestCase()
{
    KTEST_BEGIN();
    QVERIFY(KStarsData::Create() != nullptr);

    m_EnforceRefocusEveryN = Options::enforceRefocusEveryN();
    m_RefocusEveryN = Options::refocusEveryN();
    m_EnforceAutofocusOnTemperature = Options::enforceAutofocusOnTemperature();
    m_EnforceAutofocusHFR = Options::enforceAutofocusHFR();
    m_FocusAdaptive = Options::focusAdaptive();
}

void TestCameraState::cleanupTestCase()
{
    Options::setEnforceRefocusEveryN(m_EnforceRefocusEveryN);
    Options::setRefocusEveryN(m_RefocusEveryN);
    Options::setEnforceAutofocusOnTemperature(m_EnforceAutofocusOnTemperature);
    Options::setEnforceAutofocusHFR(m_EnforceAutofocusHFR);
    Options::setFocusAdaptive(m_FocusAdaptive);
    KTEST_END();
}

void TestCameraState::init()
{
    // Only the refocus triggers selected by each test may fire
    Options::setEnforceRefocusEveryN(false);
    Options::setEnforceAutofocusOnTemperature(false);
    Options::setEnforceAutofocusHFR(false);
    Options::setFocusAdaptive(false);

    m_Events.clear();
    m_FilterPositions.clear();
    m_FilterPolicies.clear();
}

void TestCameraState::cleanup()
{
    m_Job.clear();
    m_State.clear();
    m_Devices.clear();
}

void TestCameraState::createState(int jobFilter, int currentFilter)
{
    m_Devices.reset(new Ekos::CaptureDeviceAdaptor());
    m_State.reset(new Ekos::CameraState());

    m_Job.reset(new Ekos::SequenceJob(m_Devices, m_State, Ekos::SequenceJob::JOBTYPE_BATCH));
    m_Job->setFrameType(FRAME_LIGHT);
    if (jobFilter > 0)
        m_Job->setTargetFilter(jobFilter, jobFilter == haPosition ? "Ha" : "Lum");
    m_Job->setCoreProperty(Ekos::SequenceJob::SJ_Exposure, 300.0);
    m_Job->setCoreProperty(Ekos::SequenceJob::SJ_Count, 10);
    m_State->setActiveJob(m_Job);

    m_State->setCurrentFilterPosition(currentFilter, currentFilter == haPosition ? "Ha" : "Lum", "--");
    m_State->setFilterManagerState(Ekos::FILTER_IDLE);

    record();
}

void TestCameraState::setTrigger(Trigger trigger)
{
    auto refocus = m_State->getRefocusState();
    switch (trigger)
    {
        case TRIGGER_TIME:
        case TRIGGER_TIME_AND_MERIDIAN_FLIP:
            // Refocus every 0 minutes: the timer has always elapsed
            Options::setEnforceRefocusEveryN(true);
            Options::setRefocusEveryN(0);
            refocus->startRefocusTimer(true);
            refocus->setRefocusAfterMeridianFlip(trigger == TRIGGER_TIME_AND_MERIDIAN_FLIP);
            break;
        case TRIGGER_USER:
            refocus->setForceInSeqAF(true);
            break;
        case TRIGGER_MERIDIAN_FLIP:
            refocus->setRefocusAfterMeridianFlip(true);
            break;
        case TRIGGER_HFR:
            Options::setEnforceAutofocusHFR(true);
            refocus->setAutoFocusReady(true);
            refocus->setInSequenceFocusCounter(0);
            break;
    }
}

void TestCameraState::record()
{
    connect(m_State.data(), &Ekos::CameraState::newFilterPosition, this,
            [this](int position, Ekos::FilterManager::FilterPolicy policy)
    {
        m_Events << "filter";
        m_FilterPositions << position;
        m_FilterPolicies << policy;
    });
    connect(m_State.data(), &Ekos::CameraState::runAutoFocus, this, [this]()
    {
        m_Events << "autofocus";
    });
    connect(m_State.data(), &Ekos::CameraState::checkFocus, this, [this]()
    {
        m_Events << "hfrcheck";
    });
    connect(m_State.data(), &Ekos::CameraState::adaptiveFocus, this, [this]()
    {
        m_Events << "adaptive";
    });
}

void TestCameraState::testFocusWaitsForJobFilter_data()
{
    QTest::addColumn<int>("trigger");
    QTest::addColumn<QString>("focusEvent");
    QTest::addColumn<int>("policy");

    const int noAutofocus = Ekos::FilterManager::NO_AUTOFOCUS_POLICY;
    // Scheduler alignment check switched to the Align filter, then the refocus timer expired (the reported case)
    QTest::newRow("time elapsed") << int(TRIGGER_TIME) << "autofocus" << noAutofocus;
    QTest::newRow("user request") << int(TRIGGER_USER) << "autofocus" << noAutofocus;
    // Alignment after a meridian flip used a different filter
    QTest::newRow("after meridian flip") << int(TRIGGER_MERIDIAN_FLIP) << "autofocus" << noAutofocus;
    // The refocus timer takes precedence over the meridian flip as refocus reason
    QTest::newRow("time elapsed after meridian flip") << int(TRIGGER_TIME_AND_MERIDIAN_FLIP) << "autofocus" <<
            noAutofocus;
    // The HFR check keeps the autofocus on filter change that the job's filter change would request
    QTest::newRow("HFR check") << int(TRIGGER_HFR) << "hfrcheck" << int(Ekos::FilterManager::ALL_POLICIES);
}

// Reproduces the report that an in-sequence autofocus right after an alignment runs on the Align filter
// (e.g. Lum) instead of the filter of the capture job (e.g. Ha). The job's filter is only set in
// SequenceJobState::initCapture() when the next exposure starts, after the in-sequence focus checks, so
// startFocusIfRequired() has to set the job's filter first and wait until the filter manager is done.
void TestCameraState::testFocusWaitsForJobFilter()
{
    QFETCH(int, trigger);
    QFETCH(QString, focusEvent);
    QFETCH(int, policy);

    createState();
    setTrigger(static_cast<Trigger>(trigger));

    // The job filter is requested, focusing waits
    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"filter"}));
    QCOMPARE(m_FilterPositions, QList<int>({haPosition}));
    QCOMPARE(int(m_FilterPolicies.first()), policy);
    QVERIFY(m_State->getCaptureState() != Ekos::CAPTURE_FOCUSING);

    // The filter wheel is moving: keep waiting without a new request
    m_State->setFilterManagerState(Ekos::FILTER_CHANGE);
    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"filter"}));

    // The filter is in place but the focus offset is still being applied: keep waiting
    m_State->setCurrentFilterPosition(haPosition, "Ha", "--");
    m_State->setFilterManagerState(Ekos::FILTER_OFFSET);
    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"filter"}));

    // The filter manager is done: focusing starts with the job filter
    m_State->setFilterManagerState(Ekos::FILTER_IDLE);
    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"filter", focusEvent}));
    QCOMPARE(m_State->getCaptureState(), Ekos::CAPTURE_FOCUSING);
}

// Focusing in the middle of a job, with its filter in place, starts right away as before
void TestCameraState::testFocusWithJobFilterInPlace()
{
    createState(haPosition, haPosition);
    setTrigger(TRIGGER_TIME);

    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"autofocus"}));
}

void TestCameraState::testNoFilterChangeWithoutFilters_data()
{
    QTest::addColumn<int>("jobFilter");
    QTest::addColumn<int>("currentFilter");

    QTest::newRow("no filter wheel") << haPosition << -1;
    QTest::newRow("job without filter") << int(Ekos::INVALID_VALUE) << lumPosition;
}

void TestCameraState::testNoFilterChangeWithoutFilters()
{
    QFETCH(int, jobFilter);
    QFETCH(int, currentFilter);

    createState(jobFilter, currentFilter);
    setTrigger(TRIGGER_TIME);

    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"autofocus"}));
}

// Adaptive focus only moves the focuser and runs before most frames. It keeps running with the filter in place.
void TestCameraState::testAdaptiveFocusKeepsFilter()
{
    createState();
    Options::setFocusAdaptive(true);

    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"adaptive"}));
}

// Without a refocus reason the filter is left to the exposure preparation, as before
void TestCameraState::testNoFocusRequired()
{
    createState();

    QVERIFY(!m_State->startFocusIfRequired());
    QVERIFY(m_Events.isEmpty());
}

// If the filter manager does not carry out the request (e.g. no filter wheel in the device adaptor), focusing
// starts with the current filter on the next check instead of waiting until the capture operations time out
void TestCameraState::testFocusFallsBackIfFilterUnchanged()
{
    createState();
    setTrigger(TRIGGER_TIME);

    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"filter"}));

    QTest::ignoreMessage(QtWarningMsg, QRegularExpression("requested for focusing, but the filter is"));
    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"filter", "autofocus"}));
}

// A pending request does not survive the job, e.g. when a filter failure aborted the capture and left the
// filter manager state at FILTER_CHANGE. The restarted job requests its filter again instead of waiting.
void TestCameraState::testNewJobClearsFilterRequest()
{
    createState();
    setTrigger(TRIGGER_TIME);

    QVERIFY(m_State->startFocusIfRequired());
    m_State->setFilterManagerState(Ekos::FILTER_CHANGE);

    // capture aborted and started again
    m_State->setActiveJob(nullptr);
    m_State->setActiveJob(m_Job);

    QVERIFY(m_State->startFocusIfRequired());
    QCOMPARE(m_Events, QStringList({"filter", "filter"}));
    QCOMPARE(m_FilterPositions, QList<int>({haPosition, haPosition}));
}

void TestCameraState::testGuideDeviationTimeout_data()
{
    QTest::addColumn<int>("captureState");
    QTest::addColumn<bool>("deviationDetected");
    QTest::addColumn<bool>("abort");

    // the guider did not bring the deviation below the limit in time
    QTest::newRow("suspended by guide deviation") << int(Ekos::CAPTURE_SUSPENDED) << true << true;
    // suspended for another reason, the guide deviation timer has nothing to do with it
    QTest::newRow("suspended without guide deviation") << int(Ekos::CAPTURE_SUSPENDED) << false << false;
    // capture continued in the meantime (e.g. meridian flip), nothing to abort
    QTest::newRow("capturing") << int(Ekos::CAPTURE_CAPTURING) << true << false;
}

// Regression test: capture suspended because of a guide deviation has to be aborted when the guider does not
// recover within the guide deviation timeout. Suspending clears the active job, and the timeout used to check
// for an aborted active job, so it never aborted and the capture stayed suspended forever.
void TestCameraState::testGuideDeviationTimeout()
{
    QFETCH(int, captureState);
    QFETCH(bool, deviationDetected);
    QFETCH(bool, abort);

    createState();
    // suspending ends with no active job
    m_State->setActiveJob(nullptr);
    m_State->setCaptureState(static_cast<Ekos::CaptureState>(captureState));
    m_State->setGuidingDeviationDetected(deviationDetected);

    QSignalSpy abortSpy(m_State.data(), &Ekos::CameraState::abortCapture);
    m_State->getGuideDeviationTimer().setInterval(10);
    m_State->getGuideDeviationTimer().start();

    if (abort)
    {
        QVERIFY(abortSpy.wait(2000));
        QCOMPARE(abortSpy.count(), 1);
        // a guide deviation within the limits must not resume the aborted sequence
        QVERIFY(!m_State->isGuidingDeviationDetected());
    }
    else
    {
        QVERIFY(!abortSpy.wait(200));
        QCOMPARE(m_State->isGuidingDeviationDetected(), deviationDetected);
    }
}

void TestCameraState::testFocusAbortedAbortsOnlyRunningCapture_data()
{
    QTest::addColumn<bool>("busy");
    QTest::addColumn<bool>("activeJob");
    QTest::addColumn<bool>("abort");

    // e.g. the user stops a focus framing loop while no sequence runs
    QTest::newRow("idle") << false << false << false;
    // a running sequence depends on the focus result, e.g. in-sequence focusing
    QTest::newRow("sequence running") << true << true << true;
    // the sequence is being prepared
    QTest::newRow("busy without active job") << true << false << true;
    QTest::newRow("active job") << false << true << true;
}

// Regression test: Focus reports FOCUS_ABORTED when its framing loop or a manual autofocus run is stopped.
// An idle capture used to log "Autofocus failed. Aborting exposure..." and abort, which changed its state
// from IDLE to ABORTED and switched off a light box it did not use.
void TestCameraState::testFocusAbortedAbortsOnlyRunningCapture()
{
    QFETCH(bool, busy);
    QFETCH(bool, activeJob);
    QFETCH(bool, abort);

    createState();
    if (!activeJob)
        m_State->setActiveJob(nullptr);
    m_State->setBusy(busy);

    QSignalSpy abortSpy(m_State.data(), &Ekos::CameraState::abortCapture);
    m_State->updateFocusState(Ekos::FOCUS_ABORTED);

    // A job in preparation reports the failed focus with its own abort, so a running capture may see two
    if (abort)
        QVERIFY(abortSpy.count() >= 1);
    else
        QCOMPARE(abortSpy.count(), 0);
    // the focus state is recorded in any case
    QCOMPARE(m_State->getFocusState(), Ekos::FOCUS_ABORTED);
}

void TestCameraState::testTrackingLossAfterFlipAcceptance()
{
    using Flip = Ekos::MeridianFlipState;
    Ekos::CameraState camera;
    auto flip = QSharedPointer<Flip>::create();
    camera.setMeridianFlipState(flip);
    flip->setMountConnected(true);
    flip->setHasCaptureInterface(true);
    flip->setEnabled(true);
    flip->setMountParkStatus(ISD::PARK_UNPARKED);
    flip->setMountStatus(ISD::Mount::MOUNT_TRACKING);
    SkyPoint target(1.0, 30.0);
    flip->setTargetPosition(&target);
    camera.setCaptureState(Ekos::CAPTURE_CAPTURING);
    flip->updateMFMountState(Flip::MOUNT_FLIP_PLANNED);
    flip->updateMeridianFlipStage(Flip::MF_READY);
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_ACCEPTED);

    QSignalSpy aborts(&camera, &Ekos::CameraState::abortCapture);
    int slews = 0;
    connect(flip.data(), &Flip::slewTelescope, this, [&slews]()
    {
        ++slews;
    });
    flip->setMountStatus(ISD::Mount::MOUNT_IDLE);
    flip->updateTelescopeCoord(target, ISD::Mount::PIER_WEST, dms(1.0));
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_ERROR);
    flip->updateTelescopeCoord(target, ISD::Mount::PIER_WEST, dms(1.0));
    QCOMPARE(aborts.count(), 1);
    QCOMPARE(slews, 0);
}

void TestCameraState::testFlipErrorAbortsOnce()
{
    // like above, but Capture reacts to the abort as in Ekos
    using Flip = Ekos::MeridianFlipState;
    Ekos::CameraState camera;
    auto flip = QSharedPointer<Flip>::create();
    camera.setMeridianFlipState(flip);
    int aborts = 0;
    connect(&camera, &Ekos::CameraState::abortCapture, this, [&]()
    {
        ++aborts;
        camera.setCaptureState(Ekos::CAPTURE_ABORTED);
    });
    flip->setMountConnected(true);
    flip->setHasCaptureInterface(true);
    flip->setEnabled(true);
    flip->setMountParkStatus(ISD::PARK_UNPARKED);
    flip->setMountStatus(ISD::Mount::MOUNT_TRACKING);
    SkyPoint target(1.0, 30.0);
    flip->setTargetPosition(&target);
    camera.setCaptureState(Ekos::CAPTURE_CAPTURING);
    flip->updateMFMountState(Flip::MOUNT_FLIP_PLANNED);
    flip->updateMeridianFlipStage(Flip::MF_READY);

    flip->setMountStatus(ISD::Mount::MOUNT_IDLE);
    for (int i = 0; i < 5; i++)
        flip->updateTelescopeCoord(target, ISD::Mount::PIER_WEST, dms(1.0));
    QCOMPARE(aborts, 1);
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_ERROR);
    QCOMPARE(flip->getMeridianFlipStage(), Flip::MF_NONE);
}

void TestCameraState::testFlipPossibleAfterError()
{
    // the failed flip must not block later ones
    using Flip = Ekos::MeridianFlipState;
    Ekos::CameraState camera;
    auto flip = QSharedPointer<Flip>::create();
    camera.setMeridianFlipState(flip);
    flip->setMountConnected(true);
    flip->setHasCaptureInterface(true);
    flip->setEnabled(true);
    flip->setMountParkStatus(ISD::PARK_UNPARKED);
    flip->setMountStatus(ISD::Mount::MOUNT_TRACKING);
    SkyPoint target(1.0, 30.0);
    flip->setTargetPosition(&target);
    camera.setCaptureState(Ekos::CAPTURE_CAPTURING);
    flip->updateMFMountState(Flip::MOUNT_FLIP_PLANNED);
    flip->updateMeridianFlipStage(Flip::MF_READY);

    flip->setMountStatus(ISD::Mount::MOUNT_IDLE);
    flip->updateTelescopeCoord(target, ISD::Mount::PIER_WEST, dms(1.0));
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_ERROR);

    // tracking is switched on again: the failed request is over, flips are checked again
    int slews = 0;
    connect(flip.data(), &Flip::slewTelescope, this, [&slews]()
    {
        ++slews;
    });
    flip->setMountStatus(ISD::Mount::MOUNT_TRACKING);
    flip->updateTelescopeCoord(target, ISD::Mount::PIER_WEST, dms(1.0));
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_NONE);
    QCOMPARE(slews, 0);

    // A flip that is still due is requested again with the next update, as for any tracking mount
    flip->updateTelescopeCoord(target, ISD::Mount::PIER_WEST, dms(1.0));
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_WAITING);
}

void TestCameraState::testFlipNotCompleted_data()
{
    QTest::addColumn<int>("status");
    QTest::addColumn<int>("okSeconds");
    QTest::addColumn<int>("failedSeconds");
    // the minimal flip duration is 20 seconds
    QTest::newRow("stopped") << int(ISD::Mount::MOUNT_IDLE) << 25 << 40;
    QTest::newRow("error") << int(ISD::Mount::MOUNT_ERROR) << 25 << 40;
    QTest::newRow("still slewing") << int(ISD::Mount::MOUNT_SLEWING) << 590 << 610;
}

// The mount starts the flip, but never tracks again: capturing must not wait forever
void TestCameraState::testFlipNotCompleted()
{
    using Flip = Ekos::MeridianFlipState;
    QFETCH(int, status);
    QFETCH(int, okSeconds);
    QFETCH(int, failedSeconds);
    Options::setMinFlipDuration(20);

    Ekos::CameraState camera;
    auto flip = QSharedPointer<Flip>::create();
    camera.setMeridianFlipState(flip);
    int aborts = 0;
    connect(&camera, &Ekos::CameraState::abortCapture, this, [&]()
    {
        ++aborts;
        camera.setCaptureState(Ekos::CAPTURE_ABORTED);
    });
    flip->setMountConnected(true);
    flip->setHasCaptureInterface(true);
    flip->setEnabled(true);
    flip->setMountParkStatus(ISD::PARK_UNPARKED);
    flip->setMountStatus(ISD::Mount::MOUNT_TRACKING);
    SkyPoint target(1.0, 30.0);
    flip->setTargetPosition(&target);
    camera.setCaptureState(Ekos::CAPTURE_CAPTURING);
    flip->updateMFMountState(Flip::MOUNT_FLIP_PLANNED);
    flip->updateMeridianFlipStage(Flip::MF_READY);

    auto *clock = KStarsData::Instance()->clock();
    const KStarsDateTime start = clock->utc();
    auto updateAt = [&](int seconds, ISD::Mount::Status mountStatus)
    {
        clock->setUTC(KStarsDateTime(start.addSecs(seconds)));
        flip->setMountStatus(mountStatus);
        flip->updateTelescopeCoord(target, ISD::Mount::PIER_WEST, dms(1.0));
    };

    updateAt(0, ISD::Mount::MOUNT_TRACKING);
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_RUNNING);
    updateAt(18, ISD::Mount::MOUNT_SLEWING);
    updateAt(okSeconds, static_cast<ISD::Mount::Status>(status));
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_RUNNING);
    QCOMPARE(aborts, 0);

    updateAt(failedSeconds, static_cast<ISD::Mount::Status>(status));
    updateAt(failedSeconds + 1, static_cast<ISD::Mount::Status>(status));
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_ERROR);
    QCOMPARE(flip->getMeridianFlipStage(), Flip::MF_NONE);
    QCOMPARE(aborts, 1);

    // the mount tracks again
    updateAt(failedSeconds + 2, ISD::Mount::MOUNT_TRACKING);
    QCOMPARE(flip->getMeridianFlipMountState(), Flip::MOUNT_FLIP_NONE);
    clock->setUTC(start);
}

// Resetting the jobs also resets the sequence that is sent to the clients, with a single notification
void TestCameraState::testResetSequenceStatus()
{
    Ekos::CameraState camera;
    auto statuses = [&]()
    {
        QStringList list;
        for (const auto &one : camera.getSequence())
            list << one.toObject()["Status"].toString();
        return list;
    };
    const QJsonArray finished
    {
        QJsonObject{{"Status", "Complete"}, {"Count", "0/5"}},
        QJsonObject{{"Status", "Aborted"}, {"Count", "0/3"}},
        QJsonObject{{"Status", "Complete"}, {"Count", "0/2"}}
    };
    QSignalSpy spy(&camera, &Ekos::CameraState::sequenceChanged);

    // a single job
    camera.setSequence(finished);
    camera.resetSequenceStatus(0);
    QCOMPARE(statuses(), QStringList({"Idle", "Aborted", "Complete"}));
    QCOMPARE(spy.count(), 1);

    // all jobs, the other values are kept
    camera.resetSequenceStatus();
    QCOMPARE(statuses(), QStringList({"Idle", "Idle", "Idle"}));
    QCOMPARE(camera.getSequence().at(1).toObject()["Count"].toString(), QString("0/3"));
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.last().at(0).toJsonArray(), camera.getSequence());

    // nothing to reset, nothing to announce
    camera.resetSequenceStatus();
    camera.resetSequenceStatus(7);
    QCOMPARE(spy.count(), 2);
}

// A moved job stays moved in the sequence that is sent to the clients: a later status change reaches the right job
void TestCameraState::testSwapSequences()
{
    Ekos::CameraState camera;
    const QJsonObject first{{"Name", "first"}, {"Status", "Complete"}};
    const QJsonObject second{{"Name", "second"}, {"Status", "Idle"}};
    camera.setSequence(QJsonArray{first, second});
    QSignalSpy spy(&camera, &Ekos::CameraState::sequenceChanged);

    camera.swapSequences(0, 1);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.last().at(0).toJsonArray(), QJsonArray({second, first}));

    // the second job, now on top, starts
    camera.changeSequenceValue(0, "Status", "In Progress");
    const QJsonObject started{{"Name", "second"}, {"Status", "In Progress"}};
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.last().at(0).toJsonArray(), QJsonArray({started, first}));

    // positions outside of the sequence are ignored
    camera.swapSequences(1, 2);
    camera.swapSequences(-1, 0);
    QCOMPARE(spy.count(), 2);
}

QTEST_MAIN(TestCameraState)

#include "test_camerastate.moc"
