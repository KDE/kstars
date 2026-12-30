/*  KStars scheduler operations tests
    SPDX-FileCopyrightText: 2021 Hy Murveit <hy@murveit.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#ifndef TESTEKOSSCHEDULEROPS_H
#define TESTEKOSSCHEDULEROPS_H

#include "config-kstars.h"
#include "ekos/scheduler/schedulerjob.h"
#include "test_ekos_scheduler_helper.h"

#if defined(HAVE_INDI)

#include <QObject>
#include <QPushButton>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QCheckBox>

#include "indi/indiweather.h"

#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtTest/QTest>
#else
#include <QTest>
#endif

namespace Ekos
{
class Scheduler;
class MockFocus;
class MockMount;
class MockCapture;
class MockAlign;
class MockGuide;
class MockEkos;
}
class KStarsDateTime;
class GeoLocation;

class TestEkosSchedulerOps : public QObject
{
        Q_OBJECT

    public:
        explicit TestEkosSchedulerOps(QObject *parent = nullptr);

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void init();
        void cleanup();

        void testBasics();
        void testKeepOpticalTrainSelection();
        // "Save Schedule" writes the file after a job was added with [+].
        void testSaveAfterJobChange_data();
        void testSaveAfterJobChange();
        // Removing all jobs reports the empty list, so that clients such as EkosLive don't keep the removed jobs.
        void testRemoveAllJobsReported();
        // Adding and moving jobs leaves the running one alone, and it stays busy in every report of the list.
        void testListChangesWhileRunning();
        // Replacing or clearing the list stops the running job, and the scheduler goes on with what is in the list then.
        void testReplaceListWhileRunning();
        // A job removed while it is edited ends the edit: the next [+] adds a job and does not access the removed one.
        void testRemoveJobUnderEdit_data();
        void testRemoveJobUnderEdit();
        // A job on another optical train can stop guiding after the jobs of an earlier run were removed.
        void testStopGuidingAfterRemovingFinishedJobs();
        // Jobs created by the mosaic planner get the completion condition chosen in the planner (bug 528292).
        void testMosaicJobCompletion_data();
        void testMosaicJobCompletion();
        // The planner's completion condition matches its selected option when no condition was stored yet.
        void testMosaicDefaultCompletion_data();
        void testMosaicDefaultCompletion();
        // Settings changed by a client are stored and reported back with the values the scheduler took.
        void testSetAllSettingsReported();
        void testSimpleJob();
        // A scheduler that stops on its own is an alert, one stopped by the user is not.
        void testStopSeverity_data();
        void testStopSeverity();
        void testTimeZone();
        void testDawnShutdown();
        // A job that fails with an error is restarted after the error delay when "Re-schedule errors"
        // is checked, also when it has an "On" startup time that has passed (bug 528417).
        void testRescheduleErrorsRetriesJob_data();
        void testRescheduleErrorsRetriesJob();
        // A parked mount is unparked for the slew and parked until the next job also when the startup queue is on
        // but no collection loaded the task templates.
        void testParkedSlewWithoutTemplates();
        void testParkUntilNextJobWithoutTemplates();
        void testPreemptiveShutdown();
        void testResumeCompletesStartup();
        void testResumeAfterJobCompletedWhilePaused_data();
        void testResumeAfterJobCompletedWhilePaused();
        void testPreemptiveWakeupCompletesStartup_data();
        void testPreemptiveWakeupCompletesStartup();
        void testSlewSwitchesTrackingOn_data();
        void testSlewSwitchesTrackingOn();
        void testSlewRestartLimit_data();
        void testSlewRestartLimit();
        void testOutdatedMountIdle_data();
        void testOutdatedMountIdle();
        void testGuidingTimeoutAfterStopDuringGuiding();
        // A guiding restart within the run keeps the job running, also with "Restart after all jobs" and a delay.
        void testGuideRecoveryKeepsJob_data();
        void testGuideRecoveryKeepsJob();
        void testGuideRecoveryResumesSequence_data();
        void testGuideRecoveryResumesSequence();
        void testPreemptiveShutdownTimerSwitchOnQueueComplete();

        // The shutdown and the park before sleeping wait for a meridian flip or a slew to finish.
        void testShutdownWaitsForMountMotion_data();
        void testShutdownWaitsForMountMotion();
        // The same wait decision for every mount status x meridian flip state.
        void testMountMotionWaitDecision_data();
        void testMountMotionWaitDecision();
        // The wait lasts at most 5 minutes, 2 minutes during a weather shutdown.
        void testMountMotionWaitTimeout_data();
        void testMountMotionWaitTimeout();
        // A failed pre- or post-shutdown task is reported instead of "Shutdown complete.".
        void testShutdownReportsQueueFailure_data();
        void testShutdownReportsQueueFailure();
        // A shutdown whose pre-shutdown queue failed switches tracking off if the mount isn't parked.
        void testShutdownSafetyNetTrackingOff_data();
        void testShutdownSafetyNetTrackingOff();

        // Weather soft-shutdown tests driven through the mock modules and a simulated
        // clock, so the scheduler's 5-minute monitoring wakeups run in milliseconds.
        void testWeatherMonitoringWakeupDuringAlert();
        void testWeatherAlertOutlastsJobEndTime();
        void testWeatherClearsAfterJobEndTime();
        void testWeatherAlertThroughDawn();
        void testWeatherAlertBeforeFirstJobCheck();
        void testInvalidShutdownCollection_data();
        void testInvalidShutdownCollection();
        void testPartialShutdownCollection_data();
        void testPartialShutdownCollection();
        // A weather alert during a meridian flip, or with a mount stuck slewing: the soft shutdown waits at most
        // 2 minutes, and the grace period wakeup stays where it was.
        void testWeatherShutdownWaitsForMountMotion_data();
        void testWeatherShutdownWaitsForMountMotion();
        // A weather alert while the post-startup tasks run: the pre-shutdown tasks start when those are done.
        void testWeatherAlertDuringStartupQueue_data();
        void testWeatherAlertDuringStartupQueue();

        // Weather tests with the INDI simulators are in test_ekos_scheduler_weather.

        void testTwilightStartup();
        void testTwilightStartup_data();
        void testArtificialHorizonConstraints();
        void testGreedySchedulerRun();
        void testRememberJobProgress();
        void testLoopCycleLastFrameCount();
        void testGreedy();
        void testMaxMoonAltitude();
        void testGroups();
        void testArtificialCeiling();
        void testGreedyAborts();
        void testSettingAltitudeBug();
        void testEstimateTimeBug();
        void testGreedyMessier();
        void testGreedyStartAt();
        void testGreedyStartAtFinishAt();

        // test data
        void testCulminationStartup_data();
        void testRememberJobProgress_data();

    protected:
        void prepareTestData(QList<QString> locationList, QList<QString> targetList);
        void runSimpleJob(const GeoLocation &geo, const SkyObject *targetObject, const QDateTime &startUTime,
                          const QDateTime &wakeupTime, bool enforceArtificialHorizon);
        void startup(const GeoLocation &geo, const QVector<SkyObject*> targetObjects,
                     const QDateTime &startSchedulerUTime, KStarsDateTime &currentUTime, int &sleepMs, QTemporaryDir &dir);
        void slewAndRun(SkyObject *object, const QDateTime &startUTime, const QDateTime &interruptUTime,
                        KStarsDateTime &currentUTime, int &sleepMs, int tolerance, const QString &label = "",
                        const QDateTime &captureCompleteUTime = QDateTime());
        void parkAndSleep(KStarsDateTime &testUTime, int &sleepMs);
        void startWeatherTestJob(int gracePeriodMinutes, const TestEkosSchedulerHelper::CompletionCondition &completion,
                                 KStarsDateTime &currentUTime, int &sleepMs, QTemporaryDir &dir);
        void injectWeather(ISD::Weather::Status status);
        bool iterateDuringWeatherHold(const QString &label, int iterations, int &sleepMs, KStarsDateTime &currentUTime,
                                      std::function<bool ()> done);
        void wakeupAndRestart(const QDateTime &restartTime, KStarsDateTime &testUTime, int &sleepMs);
        int schedulerLogCount(const QString &text) const;
        void checkShutdownWaitAtJobEnd(int busyMountStatus, int busyFlipStatus, int doneFlipStatus,
                                       const QString &waitLog, bool neverDone);
        void checkMountWaitAtDawn(bool preemptive, int busyFlipStatus, int doneFlipStatus, const QString &waitLog);


    private:
        bool iterateScheduler(const QString &label, int iterations, int *sleepMs,
                              KStarsDateTime* testUTime,
                              std::function<bool ()> fcn,
                              const QDateTime &captureCompleteUTime = QDateTime());

        void initScheduler(const GeoLocation &geo, const QDateTime &startUTime, QTemporaryDir *dir,
                           const QVector<QString> &eslContents, const QVector<QString> &esqContents);
        void initTimeGeo(const GeoLocation &geo, const QDateTime &startUTime);
        void initFiles(QTemporaryDir *dir, const QVector<QString> &esls, const QVector<QString> &esqs);
        QString writeFiles(const QString &label, QTemporaryDir &dir,
                           const QVector<TestEkosSchedulerHelper::CaptureJob> &captureJob,
                           const QString &schedulerXML);

        void initJob(const KStarsDateTime &startUTime, const KStarsDateTime &jobStartUTime);

        void startupJobs(
            const GeoLocation &geo, const QDateTime &startUTime,
            QTemporaryDir *dir, const QVector<QString> &esls, const QVector<QString> &esqs,
            const QDateTime &wakeupTime, KStarsDateTime &endTestUTime, int &endSleepMs);
        void startupJobs2(
            const QDateTime &startUTime, const QDateTime &wakeupTime, KStarsDateTime &endTestUTime, int &endSleepMs);
        void startupJob(
            const GeoLocation &geo, const QDateTime &startUTime,
            QTemporaryDir *dir, const QString &esl, const QString &esq,
            const QDateTime &wakeupTime, KStarsDateTime &endTestUTime, int &endSleepMs);
        // Runs the mount, focus and align modules through the job startup. Waits for guiding too
        // unless waitForGuiding is false.
        void startModules(KStarsDateTime &testUTime, int &sleepMs, bool waitForGuiding = true);

        void disableSkyMap();
        int timeTolerance(int seconds);
        bool checkLastSlew(const SkyObject* targetObject);
        void printJobs(const QString &label);
        void loadGreedySchedule(bool first, const QString &targetName,
                                const TestEkosSchedulerHelper::StartupCondition &startupCondition,
                                const TestEkosSchedulerHelper::CompletionCondition &completionCondition,
                                QTemporaryDir &dir, const QVector<TestEkosSchedulerHelper::CaptureJob> &captureJob, int minAltitude = 30,
                                double maxMoonAltitude = 90.0,
                                const TestEkosSchedulerHelper::ScheduleSteps steps = {true, true, true, true}, bool enforceTwilight = true,
                                bool enforceHorizon = true, int errorDelay = 0);
        void makeFitsFiles(const QString &base, int num);

        QSharedPointer<Ekos::Scheduler> scheduler;
        QSharedPointer<Ekos::MockFocus> focuser;
        QSharedPointer<Ekos::MockMount> mount;
        QSharedPointer<Ekos::MockCapture> capture;
        QSharedPointer<Ekos::MockAlign> align;
        QSharedPointer<Ekos::MockGuide> guider;
        QSharedPointer<Ekos::MockEkos> ekos;

        TestEkosSchedulerHelper::StartupCondition m_startupCondition;
        TestEkosSchedulerHelper::CompletionCondition m_completionCondition;
        QElapsedTimer testTimer;

        // Scheduler log lines received since the last weather test job started.
        QStringList m_schedulerLog;
        // Mount slews issued before a weather alert, and whether iterateDuringWeatherHold()
        // saw the scheduler run a job, the post-startup phase or a slew while it should hold.
        int m_weatherSlewBaseline { 0 };
        QString m_weatherHoldViolation;
};

#endif // HAVE_INDI
#endif // TESTEKOSSCHEDULEROPS_H
