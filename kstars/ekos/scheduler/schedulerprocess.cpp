/*
    SPDX-FileCopyrightText: 2023 Wolfgang Reissenberger <sterne-jaeger@openfuture.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "schedulerprocess.h"
#include "schedulermodulestate.h"
#include "scheduleradaptor.h"
#include "greedyscheduler.h"
#include "schedulerutils.h"
#include "schedulerjob.h"
#include "schedulersafetymonitor.h"
#include "taskqueue/queue/queuemanager.h"
#include "taskqueue/queue/queueexecutor.h"
#include "taskqueue/queue/queueitem.h"
#include "ekos/capture/sequencejob.h"
#include "Options.h"
#include "ksmessagebox.h"
#include "ksnotification.h"
#include "kstars.h"
#include "kstarsdata.h"
#include "indi/indistd.h"
#include "indi/indimount.h"
#include "ekos/analyze/analyze.h"
#include "ekos/manager/meridianflipstate.h"
#include "skymapcomposite.h"
#include "mosaiccomponent.h"
#include "mosaictiles.h"
#include "ekos/auxiliary/opticaltrainmanager.h"
#include "ekos/auxiliary/stellarsolverprofile.h"
#include <ekos_scheduler_debug.h>

#include <QtDBus/QDBusReply>
#include <QtDBus/QDBusInterface>
#include <QCoreApplication>
#include <QEventLoop>
#include <QScopeGuard>

#define RESTART_GUIDING_DELAY_MS  5000

// This is a temporary debugging printout introduced while gaining experience developing
// the unit tests in test_ekos_scheduler_ops.cpp.
// All these printouts should be eventually removed.

namespace Ekos
{
SchedulerProcess::SchedulerProcess(QSharedPointer<SchedulerModuleState> state, const QString &ekosPathStr,
                                   const QString &ekosInterfaceStr, QueueManager *queueManager, QueueExecutor *queueExecutor)
    : QObject(KStars::Instance()), m_queueManager(queueManager), m_queueExecutor(queueExecutor)
{
    setObjectName("SchedulerProcess");
    m_moduleState = state;
    m_GreedyScheduler = new GreedyScheduler();

    // Connect queue executor signals if available
    if (m_queueExecutor)
    {
        connect(m_queueExecutor, &QueueExecutor::completed, this, &SchedulerProcess::queueExecutionCompleted);
        connect(m_queueExecutor, &QueueExecutor::itemFailed, this, &SchedulerProcess::queueItemFailed);
    }
    connect(KConfigDialog::exists("settings"), &KConfigDialog::settingsChanged, this, &SchedulerProcess::applyConfig);

    // Connect simulation clock scale
    connect(KStarsData::Instance()->clock(), &SimClock::scaleChanged, this, &SchedulerProcess::simClockScaleChanged);
    connect(KStarsData::Instance()->clock(), &SimClock::timeChanged, this, &SchedulerProcess::simClockTimeChanged);

    // connection to state machine events
    connect(moduleState().data(), &SchedulerModuleState::schedulerStateChanged, this, &SchedulerProcess::newStatus);
    connect(moduleState().data(), &SchedulerModuleState::newLog, this, &SchedulerProcess::appendLogText);

    // Set up DBus interfaces
    new SchedulerAdaptor(this);
    QDBusConnection::sessionBus().unregisterObject(schedulerProcessPathString);
    if (!QDBusConnection::sessionBus().registerObject(schedulerProcessPathString, this))
        qCDebug(KSTARS_EKOS_SCHEDULER) << QString("SchedulerProcess failed to register with dbus");

    setEkosInterface(new QDBusInterface(kstarsInterfaceString, ekosPathStr, ekosInterfaceStr,
                                        QDBusConnection::sessionBus(), this));
    setIndiInterface(new QDBusInterface(kstarsInterfaceString, INDIPathString, INDIInterfaceString,
                                        QDBusConnection::sessionBus(), this));
    QDBusConnection::sessionBus().connect(kstarsInterfaceString, ekosPathStr, ekosInterfaceStr, "indiStatusChanged",
                                          this, SLOT(setINDICommunicationStatus(Ekos::CommunicationStatus)));
    QDBusConnection::sessionBus().connect(kstarsInterfaceString, ekosPathStr, ekosInterfaceStr, "ekosStatusChanged",
                                          this, SLOT(setEkosCommunicationStatus(Ekos::CommunicationStatus)));
    QDBusConnection::sessionBus().connect(kstarsInterfaceString, ekosPathStr, ekosInterfaceStr, "newModule", this,
                                          SLOT(registerNewModule(QString)));
    QDBusConnection::sessionBus().connect(kstarsInterfaceString, ekosPathStr, ekosInterfaceStr, "newDevice", this,
                                          SLOT(registerNewDevice(QString, int)));

    m_WeatherShutdownTimer.setSingleShot(true);
    connect(&m_WeatherShutdownTimer, &QTimer::timeout, this, &SchedulerProcess::startShutdownDueToWeather);

    // Initialize standalone safety monitor monitoring (before equipment profile starts)
    if (Options::schedulerWeather())
    {
        QString connectionString = Options::schedulerSafetyMonitorConnectionString();
        if (!connectionString.isEmpty())
        {
            m_StandaloneSafetyMonitor = new SchedulerSafetyMonitor(this);
            connect(m_StandaloneSafetyMonitor, &SchedulerSafetyMonitor::newSafetyStatus, this, &SchedulerProcess::setSafetyStatus);
            connect(m_StandaloneSafetyMonitor, &SchedulerSafetyMonitor::newLog, this, &SchedulerProcess::appendLogText);
            m_StandaloneSafetyMonitor->initStandaloneSafetyMonitor(connectionString);
        }
    }
}

SchedulerProcess::~SchedulerProcess()
{
    // Clean up standalone safety monitor monitoring
    if (m_StandaloneSafetyMonitor)
    {
        delete m_StandaloneSafetyMonitor;
        m_StandaloneSafetyMonitor = nullptr;
    }

    qCDebug(KSTARS_EKOS_SCHEDULER) << "SchedulerProcess destructor: Standalone safety monitor cleanup complete";
}

SchedulerState SchedulerProcess::status()
{
    return moduleState()->schedulerState();
}

void SchedulerProcess::execute()
{
    switch (moduleState()->schedulerState())
    {
        case SCHEDULER_IDLE:
            qCInfo(KSTARS_EKOS_SCHEDULER) << "Scheduler is starting...";

            moduleState()->setSchedulerState(SCHEDULER_RUNNING);
            moduleState()->setupNextIteration(RUN_SCHEDULER);

            appendLogText(i18n("Scheduler started."));
            qCDebug(KSTARS_EKOS_SCHEDULER) << "Scheduler started.";
            break;

        case SCHEDULER_PAUSED:
            moduleState()->setSchedulerState(SCHEDULER_RUNNING);
            moduleState()->setupNextIteration(RUN_SCHEDULER);

            appendLogText(i18n("Scheduler resuming."));
            qCDebug(KSTARS_EKOS_SCHEDULER) << "Scheduler resuming.";
            break;

        default:
            break;
    }

}

// FindNextJob (probably misnamed) deals with what to do when jobs end.
// For instance, if they complete their capture sequence, they may
// (a) be done, (b) be part of a repeat N times, or (c) be part of a loop forever.
// Similarly, if jobs are aborted they may (a) restart right away, (b) restart after a delay, (c) be ended.
void SchedulerProcess::findNextJob()
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED)
    {
        // everything finished, we can pause
        setPaused();
        return;
    }

    Q_ASSERT_X(activeJob()->getState() == SCHEDJOB_ERROR ||
               activeJob()->getState() == SCHEDJOB_ABORTED ||
               activeJob()->getState() == SCHEDJOB_COMPLETE ||
               activeJob()->getState() == SCHEDJOB_IDLE,
               __FUNCTION__, "Finding next job requires current to be in error, aborted, idle or complete");

    // Reset failed count
    moduleState()->resetAlignFailureCount();
    moduleState()->resetGuideFailureCount();
    moduleState()->resetGuidingStageTimer();
    moduleState()->resetFocusFailureCount();
    moduleState()->resetCaptureFailureCount();
    moduleState()->resetSlewFailureCount();

    if (activeJob()->getState() == SCHEDJOB_ERROR || activeJob()->getState() == SCHEDJOB_ABORTED)
    {
        Q_EMIT jobEnded(activeJob()->getName(), activeJob()->getStopReason());
        moduleState()->resetCaptureBatch();
        // Stop Guiding if it was used
        stopGuiding();

        if (activeJob()->getState() == SCHEDJOB_ERROR)
            appendLogText(i18n("Job '%1' is terminated due to errors.", activeJob()->getName()));
        else
            appendLogText(i18n("Job '%1' is aborted.", activeJob()->getName()));

        // Always reset job stage
        moduleState()->updateJobStage(SCHEDSTAGE_IDLE);

        // Restart aborted jobs immediately, if error handling strategy is set to "restart immediately"
        // but only if the job could resume.
        bool canResume = false;
        if (Options::errorHandlingStrategy() == ERROR_RESTART_IMMEDIATELY &&
                (activeJob()->getState() == SCHEDJOB_ABORTED ||
                 (activeJob()->getState() == SCHEDJOB_ERROR && Options::rescheduleErrors())))
        {
            const auto oldState = activeJob()->getState();
            activeJob()->setState(SCHEDJOB_SCHEDULED);
            // Need to add a few seconds, since greedy scheduler doesn't like bumping jobs that just changed state.
            canResume = getGreedyScheduler()->checkJob(moduleState()->jobs(), SchedulerModuleState::getLocalTime().addSecs(30),
                        activeJob());
            activeJob()->setState(oldState);
        }
        if (canResume)
        {
            // reset the state so that it will be restarted
            activeJob()->setState(SCHEDJOB_SCHEDULED);

            appendLogText(i18n("Waiting %1 seconds to restart job '%2'.", Options::errorHandlingStrategyDelay(),
                               activeJob()->getName()));

            // wait the given delay until the jobs will be evaluated again
            moduleState()->setupNextIteration(RUN_WAKEUP, std::lround((Options::errorHandlingStrategyDelay() * 1000) /
                                              KStarsData::Instance()->clock()->scale()));
            Q_EMIT changeSleepLabel(i18n("Scheduler waits for a retry."));
            return;
        }

        // otherwise start re-evaluation
        moduleState()->setActiveJob(nullptr);
        moduleState()->setupNextIteration(RUN_SCHEDULER);
    }
    else if (activeJob()->getState() == SCHEDJOB_IDLE)
    {
        Q_EMIT jobEnded(activeJob()->getName(), activeJob()->getStopReason());

        // job constraints no longer valid, start re-evaluation
        moduleState()->setActiveJob(nullptr);
        moduleState()->setupNextIteration(RUN_SCHEDULER);
    }
    // Job is complete, so check completion criteria to optimize processing
    // In any case, we're done whether the job completed successfully or not.
    else if (activeJob()->getCompletionCondition() == FINISH_SEQUENCE)
    {
        Q_EMIT jobEnded(activeJob()->getName(), activeJob()->getStopReason());

        // FINISH_SEQUENCE jobs are complete and should not restart
        // Mark them as COMPLETE (not IDLE) to prevent them from being marked as ABORTED on scheduler stop
        // GreedyScheduler filters out COMPLETE jobs from re-evaluation anyway
        for(auto &a_job : moduleState()->jobs())
            if (a_job == activeJob() || a_job->isDuplicateOf(activeJob()))
                a_job->setState(SCHEDJOB_COMPLETE);

        moduleState()->resetCaptureBatch();
        // Stop Guiding if it was used
        stopGuiding();

        appendLogText(i18n("Job '%1' is complete.", activeJob()->getName()));

        // Always reset job stage
        moduleState()->updateJobStage(SCHEDSTAGE_IDLE);

        moduleState()->setActiveJob(nullptr);
        moduleState()->setupNextIteration(RUN_SCHEDULER);
    }
    else if (activeJob()->getCompletionCondition() == FINISH_REPEAT &&
             (activeJob()->getRepeatsRemaining() <= 1))
    {
        /* If the job is about to repeat, decrease its repeat count and reset its start time */
        if (activeJob()->getRepeatsRemaining() > 0)
        {
            // If we can remember job progress, this is done in estimateJobTime()
            if (!Options::rememberJobProgress())
            {
                activeJob()->setRepeatsRemaining(activeJob()->getRepeatsRemaining() - 1);
                activeJob()->setCompletedIterations(activeJob()->getCompletedIterations() + 1);
            }
            activeJob()->setStartupTime(QDateTime());
        }

        /* Mark the job idle as well as all its duplicates for re-evaluation */
        for (auto a_job : moduleState()->jobs())
            if (a_job == activeJob() || a_job->isDuplicateOf(activeJob()))
                a_job->setState(SCHEDJOB_IDLE);

        /* Re-evaluate all jobs, without selecting a new job */
        evaluateJobs(true);

        /* If current job is actually complete because of previous duplicates, prepare for next job */
        if (activeJob() == nullptr || activeJob()->getRepeatsRemaining() == 0)
        {
            stopCurrentJobAction();

            if (activeJob() != nullptr)
            {
                Q_EMIT jobEnded(activeJob()->getName(), activeJob()->getStopReason());
                appendLogText(i18np("Job '%1' is complete after #%2 batch.",
                                    "Job '%1' is complete after #%2 batches.",
                                    activeJob()->getName(), activeJob()->getRepeatsRequired()));
                if (!canCountCaptures(*activeJob()))
                    activeJob()->setState(SCHEDJOB_COMPLETE);
                moduleState()->setActiveJob(nullptr);
            }
            moduleState()->setupNextIteration(RUN_SCHEDULER);
        }
        /* If job requires more work, continue current observation */
        else
        {
            /* FIXME: raise priority to allow other jobs to schedule in-between */
            if (executeJob(activeJob()) == false)
                return;

            /* JM 2020-08-23: If user opts to force realign instead of for each job then we force this FIRST */
            if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN && Options::forceAlignmentBeforeJob())
            {
                stopGuiding();
                moduleState()->updateJobStage(SCHEDSTAGE_ALIGNING);
                startAstrometry();
            }
            /* If we are guiding, continue capturing */
            else if ( (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE) )
            {
                moduleState()->updateJobStage(SCHEDSTAGE_CAPTURING);
                startCapture();
            }
            /* If we are not guiding, but using alignment, realign */
            else if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN)
            {
                moduleState()->updateJobStage(SCHEDSTAGE_ALIGNING);
                startAstrometry();
            }
            /* Else if we are neither guiding nor using alignment, slew back to target */
            else if (activeJob()->getStepPipeline() & SchedulerJob::USE_TRACK)
            {
                moduleState()->updateJobStage(SCHEDSTAGE_SLEWING);
                startSlew();
            }
            /* Else just start capturing */
            else
            {
                moduleState()->updateJobStage(SCHEDSTAGE_CAPTURING);
                startCapture();
            }

            appendLogText(i18np("Job '%1' is repeating, #%2 batch remaining.",
                                "Job '%1' is repeating, #%2 batches remaining.",
                                activeJob()->getName(), activeJob()->getRepeatsRemaining()));
            /* getActiveJob() remains the same */
            moduleState()->setupNextIteration(RUN_JOBCHECK);
        }
    }
    else if ((activeJob()->getCompletionCondition() == FINISH_LOOP) ||
             (activeJob()->getCompletionCondition() == FINISH_REPEAT &&
              activeJob()->getRepeatsRemaining() > 0))
    {
        /* If the job is about to repeat, decrease its repeat count and reset its start time */
        if ((activeJob()->getCompletionCondition() == FINISH_REPEAT) &&
                (activeJob()->getRepeatsRemaining() > 1))
        {
            // If we can remember job progress, this is done in estimateJobTime()
            if (!Options::rememberJobProgress())
            {
                activeJob()->setRepeatsRemaining(activeJob()->getRepeatsRemaining() - 1);
                activeJob()->setCompletedIterations(activeJob()->getCompletedIterations() + 1);
            }
            activeJob()->setStartupTime(QDateTime());
        }

        if (executeJob(activeJob()) == false)
            return;

        if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN && Options::forceAlignmentBeforeJob())
        {
            stopGuiding();
            moduleState()->updateJobStage(SCHEDSTAGE_ALIGNING);
            startAstrometry();
        }
        else
        {
            moduleState()->updateJobStage(SCHEDSTAGE_CAPTURING);
            startCapture();
        }

        moduleState()->increaseCaptureBatch();

        if (activeJob()->getCompletionCondition() == FINISH_REPEAT )
            appendLogText(i18np("Job '%1' is repeating, #%2 batch remaining.",
                                "Job '%1' is repeating, #%2 batches remaining.",
                                activeJob()->getName(), activeJob()->getRepeatsRemaining()));
        else
            appendLogText(i18n("Job '%1' is repeating, looping indefinitely.", activeJob()->getName()));

        /* getActiveJob() remains the same */
        moduleState()->setupNextIteration(RUN_JOBCHECK);
    }
    else if (activeJob()->getCompletionCondition() == FINISH_AT)
    {
        if (SchedulerModuleState::getLocalTime().secsTo(activeJob()->getFinishAtTime()) <= 0)
        {
            Q_EMIT jobEnded(activeJob()->getName(), activeJob()->getStopReason());

            /* Mark the job idle as well as all its duplicates for re-evaluation */
            for (auto a_job : moduleState()->jobs())
                if (a_job == activeJob() || a_job->isDuplicateOf(activeJob()))
                    a_job->setState(SCHEDJOB_IDLE);
            stopCurrentJobAction();

            moduleState()->resetCaptureBatch();

            appendLogText(i18np("Job '%1' stopping, reached completion time with #%2 batch done.",
                                "Job '%1' stopping, reached completion time with #%2 batches done.",
                                activeJob()->getName(), moduleState()->captureBatch() + 1));

            // Always reset job stage
            moduleState()->updateJobStage(SCHEDSTAGE_IDLE);

            moduleState()->setActiveJob(nullptr);
            moduleState()->setupNextIteration(RUN_SCHEDULER);
        }
        else
        {
            if (executeJob(activeJob()) == false)
                return;

            if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN && Options::forceAlignmentBeforeJob())
            {
                stopGuiding();
                moduleState()->updateJobStage(SCHEDSTAGE_ALIGNING);
                startAstrometry();
            }
            else
            {
                moduleState()->updateJobStage(SCHEDSTAGE_CAPTURING);
                startCapture();
            }

            moduleState()->increaseCaptureBatch();

            appendLogText(i18np("Job '%1' completed #%2 batch before completion time, restarted.",
                                "Job '%1' completed #%2 batches before completion time, restarted.",
                                activeJob()->getName(), moduleState()->captureBatch()));
            /* getActiveJob() remains the same */
            moduleState()->setupNextIteration(RUN_JOBCHECK);
        }
    }
    else
    {
        /* Unexpected situation, mitigate by resetting the job and restarting the scheduler timer */
        qCDebug(KSTARS_EKOS_SCHEDULER) << "BUGBUG! Job '" << activeJob()->getName() <<
                                          "' timer elapsed, but no action to be taken.";

        // Always reset job stage
        moduleState()->updateJobStage(SCHEDSTAGE_IDLE);

        moduleState()->setActiveJob(nullptr);
        moduleState()->setupNextIteration(RUN_SCHEDULER);
    }
}

void Ekos::SchedulerProcess::stopCapturing(QString train, bool followersOnly)
{
    if (train == "" && followersOnly)
    {
        for (auto key : m_activeJobs.keys())
        {
            // abort capturing of all jobs except for the lead job
            SchedulerJob *job = m_activeJobs[key];
            if (! job->isLead())
            {
                QList<QVariant> dbusargs;
                dbusargs.append(job->getOpticalTrain());
                captureInterface()->callWithArgumentList(QDBus::BlockWithGui, "abort", dbusargs);
                job->setState(SCHEDJOB_ABORTED);
            }
        }
    }
    else
    {
        QList<QVariant> dbusargs;
        dbusargs.append(train);
        captureInterface()->callWithArgumentList(QDBus::BlockWithGui, "abort", dbusargs);

        // set all relevant jobs to aborted
        for (auto job : m_activeJobs.values())
            if (train == "" || job->getOpticalTrain() == train)
                job->setState(SCHEDJOB_ABORTED);
    }
}

void SchedulerProcess::stopCurrentJobAction()
{
    if (nullptr != activeJob())
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Job '" << activeJob()->getName() << "' is stopping current action..." <<
                                       activeJob()->getStage();

        switch (activeJob()->getStage())
        {
            case SCHEDSTAGE_IDLE:
                break;

            case SCHEDSTAGE_SLEWING:
                mountInterface()->call(QDBus::AutoDetect, "abort");
                break;

            case SCHEDSTAGE_FOCUSING:
                focusInterface()->call(QDBus::AutoDetect, "abort");
                break;

            case SCHEDSTAGE_ALIGNING:
                alignInterface()->call(QDBus::AutoDetect, "abort");
                break;

            // N.B. Need to use BlockWithGui as proposed by Wolfgang
            // to ensure capture is properly aborted before taking any further actions.
            case SCHEDSTAGE_CAPTURING:
                stopCapturing();
                break;

            default:
                break;
        }

        /* Reset interrupted job stage */
        moduleState()->updateJobStage(SCHEDSTAGE_IDLE);
    }

    /* Guiding being a parallel process, check to stop it */
    stopGuiding();
}

void SchedulerProcess::wakeUpScheduler()
{
    if (moduleState()->preemptiveShutdown())
    {
        // If waking up from weather grace period, check if weather has improved
        if (moduleState()->weatherGracePeriodActive())
        {
            ISD::Weather::Status weatherStatus = moduleState()->weatherStatus();

            // Check if weather has improved
            if (weatherStatus == ISD::Weather::WEATHER_OK)
            {
                // Weather improved during grace period, proceed with recovery
                appendLogText(i18n("Weather has improved during grace period. Resuming operations."));
                moduleState()->setWeatherGracePeriodActive(false);
            }
            else
            {
                // Grace period has expired and weather is still bad
                if (Options::schedulerWeatherGracePeriod() == 0)
                {
                    // With no grace period this wakeup comes one second after the soft shutdown started.
                    // Let the pre-shutdown tasks (closing the dome, parking...) finish first: their
                    // completion marks the soft shutdown complete and sets STARTUP_POST_DEVICES, so
                    // that the post-startup tasks run again before the next job.
                    if (moduleState()->shutdownState() == SHUTDOWN_PRE_QUEUE_RUNNING)
                    {
                        moduleState()->setupNextIteration(RUN_WAKEUP, 1000);
                        return;
                    }

                    // Grace period of 0 means "wait indefinitely" - never give up, keep monitoring
                    // Equipment is already parked/shutdown from the initial soft-shutdown.
                    // Recovery is event-driven: setWeatherStatus() will trigger RUN_WAKEUP in 10ms when weather improves.
                    // startupState stays STARTUP_POST_DEVICES, so the post-startup tasks run before a job starts again.
                    appendLogText(i18n("Weather grace period is set to indefinite wait. Weather is still not OK, continuing to monitor..."));
                    moduleState()->setWeatherGracePeriodActive(false);
                    moduleState()->disablePreemptiveShutdown();
                    moduleState()->setWeatherShutdownMonitoring(true);
                    moduleState()->setShutdownState(SHUTDOWN_IDLE);
                    // Each monitoring wakeup re-evaluates the jobs in checkStatus() without starting one,
                    // and shuts down if none are left to wait for.
                    moduleState()->setupNextIteration(RUN_WAKEUP, 5 * 60 * 1000);
                    Q_EMIT schedulerSleeping(false, true);
                    return;
                }

                // Grace period > 0 and expired — proceed with full shutdown
                appendLogText(i18n("Weather grace period has expired with safety status still %1. Proceeding to complete shutdown.",
                                   (weatherStatus == ISD::Weather::WEATHER_WARNING) ? i18n("Warning") : i18n("Alert")));

                if (activeJob())
                    activeJob()->setState(SCHEDJOB_IDLE);

                // If we're going into FULL shutdown mode
                // we need to be able to begin startup later from IDLE
                // since we're not going to *stop* the scheduler officially.
                moduleState()->setStartupState(STARTUP_IDLE);
                // No need for grace period anymore
                moduleState()->setWeatherGracePeriodActive(false);
                // No need to preemptive shutdown
                moduleState()->disablePreemptiveShutdown();
                // Clear job
                moduleState()->setActiveJob(nullptr);
                // Arm weather monitoring so that completeShutdown() enters monitoring
                // mode (instead of calling stop()) after Ekos/INDI are torn down.
                // Without this flag, completeShutdown() falls through to stop() and
                // the scheduler fully dies — unable to auto-restart when weather clears.
                moduleState()->setWeatherShutdownMonitoring(true);
                // Proceed to remaining shutdown stages
                checkShutdownState();
                return;
            }
        }

        moduleState()->disablePreemptiveShutdown();
        appendLogText(i18n("Scheduler is awake."));

        // Recovery from a weather soft-shutdown.
        //
        // When startShutdownDueToWeather() runs the pre-shutdown queue and
        // queueExecutionCompleted() fires with weatherGracePeriodActive == true, it sets:
        //   startupState  = STARTUP_POST_DEVICES   (skip Ekos/INDI re-start, only unpark)
        //   shutdownState = SHUTDOWN_COMPLETE       (soft shutdown, Ekos/INDI still running)
        //
        // weatherGracePeriodActive() is already false here, whether the grace period timer
        // expired with weather OK (cleared above) or setWeatherStatus(WEATHER_OK) woke us up
        // (cleared there), so startupState is the indicator of this recovery.
        //
        // Do not run the post-startup queue here. The job may no longer be allowed to run
        // (end-at time, twilight or altitude passed during the alert). Re-evaluate the jobs
        // first: if one can run now, checkStatus() runs the post-startup queue through
        // checkStartupState(STARTUP_POST_DEVICES) before starting it, and if none can, it takes
        // the normal shutdown or sleep path instead.
        if (moduleState()->startupState() == STARTUP_POST_DEVICES ||
                moduleState()->startupState() == STARTUP_POST_DEVICES_RUNNING)
        {
            if (activeJob())
            {
                activeJob()->setState(SCHEDJOB_IDLE);
                moduleState()->setActiveJob(nullptr);
            }
            moduleState()->setShutdownState(SHUTDOWN_IDLE);
            moduleState()->setupNextIteration(RUN_SCHEDULER);
            return;
        }

        // Reset startup state when waking from preemptive shutdown.
        // This handles all cases where startup state needs to be reset:
        // - STARTUP_COMPLETE: pre-shutdown may have parked equipment, need post-startup queue
        // - STARTUP_ERROR: previous startup failed, need to retry from beginning
        // - Any intermediate state: need clean restart
        if (moduleState()->startupState() != STARTUP_IDLE)
        {
            qCDebug(KSTARS_EKOS_SCHEDULER) << "wakeUpScheduler: Resetting startup state from"
                                           << startupStateString(moduleState()->startupState()) << "to STARTUP_IDLE";
            moduleState()->setStartupState(STARTUP_IDLE);
            appendLogText(i18n("Resetting startup state."));
        }

        // Reset shutdown state when waking from preemptive shutdown.
        // If we don't reset it, checkStatus() will see SHUTDOWN_COMPLETE when the current
        // job finishes and call completeShutdown() -> stop(), aborting all remaining jobs
        // and skipping the pre-shutdown queue.
        if (moduleState()->shutdownState() != SHUTDOWN_IDLE)
        {
            qCDebug(KSTARS_EKOS_SCHEDULER) << "wakeUpScheduler: Resetting shutdown state from"
                                           << shutdownStateString(moduleState()->shutdownState()) << "to SHUTDOWN_IDLE";
            moduleState()->setShutdownState(SHUTDOWN_IDLE);
        }

        execute();
    }
    else
    {
        // Periodic check while waiting for safety to improve: let checkStatus() re-evaluate
        // the jobs. It keeps the observatory closed while a job is still waiting.
        if (moduleState()->weatherShutdownMonitoring())
        {
            moduleState()->setupNextIteration(RUN_SCHEDULER);
            return;
        }

        if (moduleState()->schedulerState() == SCHEDULER_RUNNING)
            appendLogText(i18n("Scheduler is awake. Jobs shall be started when ready..."));
        else
            appendLogText(i18n("Scheduler is awake. Jobs shall be started when scheduler is resumed."));

        moduleState()->setupNextIteration(RUN_SCHEDULER);
    }
}

void SchedulerProcess::start()
{
    // Reset latched startup error state for new scheduler session
    resetLatchedStartupErrorIfQueuesDisabled();

    // Clear the sequence file cache so any edits made while stopped are picked up.
    SchedulerUtils::clearSequenceQueueCache();

    // New scheduler session shouldn't inherit ABORT or ERROR states from the last one.
    // Exception: when resuming a paused scheduler, keep the state of the active job if it completed
    // while the scheduler was paused. findNextJob() leaves the end-of-job handling to the resume
    // (step #8 in checkStatus()). Resetting the job here would run it again with its old stage
    // instead, waiting for a capture that has already finished.
    const SchedulerJob *completedWhilePaused = nullptr;
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED && activeJob() != nullptr &&
            activeJob()->getState() == SCHEDJOB_COMPLETE)
        completedWhilePaused = activeJob();
    for (auto j : moduleState()->jobs())
    {
        if (j == completedWhilePaused)
            continue;
        j->setState(SCHEDJOB_IDLE);
        Q_EMIT updateJobTable(j);
    }

    // Reset startup state only if it's in an error or intermediate state.
    // STARTUP_COMPLETE is preserved so we don't re-run the startup procedure unnecessarily.
    // This handles the case where the previous run ended with STARTUP_ERROR
    // and the user manually presses Start to retry.
    if (moduleState()->startupState() != STARTUP_IDLE &&
            moduleState()->startupState() != STARTUP_COMPLETE)
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "start: Resetting startup state from"
                                       << startupStateString(moduleState()->startupState()) << "to STARTUP_IDLE";
        moduleState()->setStartupState(STARTUP_IDLE);
    }

    m_mountMotionWaitStart = QDateTime();
    m_shutdownWaitsForQueue = false;
    m_lastShutdownQueueError.clear();
    m_preShutdownQueueFailed = false;
    m_trackingOffRequestedAt = QDateTime();

    // The night is the wrong time to learn that the shutdown tasks are incomplete
    checkShutdownQueues();

    moduleState()->init();
    iterate();
}

void SchedulerProcess::stop()
{
    // do nothing if the scheduler is not running
    if (moduleState()->schedulerState() != SCHEDULER_RUNNING)
        return;

    qCInfo(KSTARS_EKOS_SCHEDULER) << "Scheduler is stopping...";

    // Stop running job and abort all others
    // in case of soft shutdown we skip this
    if (!moduleState()->preemptiveShutdown())
    {
        for (auto &oneJob : moduleState()->jobs())
        {
            if (oneJob == activeJob())
                stopCurrentJobAction();

            // Only mark jobs as aborted if they were actually interrupted
            // Jobs in COMPLETE state have finished and should not be marked as aborted
            // The condition (state <= SCHEDJOB_BUSY) excludes COMPLETE, ERROR, ABORTED, and INVALID
            if (oneJob->getState() <= SCHEDJOB_BUSY)
            {
                appendLogText(i18n("Job '%1' has not been processed upon scheduler stop, marking aborted.", oneJob->getName()));
                oneJob->setState(SCHEDJOB_ABORTED);
            }
        }
    }

    moduleState()->setupNextIteration(RUN_NOTHING);
    moduleState()->cancelGuidingTimer();
    moduleState()->tickleTimer().stop();
    m_mountMotionWaitStart = QDateTime();
    m_shutdownWaitsForQueue = false;

    moduleState()->setSchedulerState(SCHEDULER_IDLE);
    moduleState()->setParkWaitState(PARKWAIT_IDLE);
    moduleState()->setEkosState(EKOS_IDLE);
    moduleState()->setIndiState(INDI_IDLE);

    // Handle startup state reset based on shutdown type
    // For preemptive shutdown (weather/sleep), maintain POST_DEVICES to skip pre-startup on wakeup
    // For normal shutdown, reset to IDLE only if startup was complete to allow full sequence on restart
    if (!moduleState()->preemptiveShutdown())
    {
        // Normal shutdown: if startup completed, reset to IDLE so next run does full startup
        // This ensures post-startup queue (unparking) runs on every scheduler restart
        if (moduleState()->startupState() == STARTUP_COMPLETE)
            moduleState()->setStartupState(STARTUP_IDLE);
    }
    // For preemptive shutdown, startup state is managed by wakeUpScheduler() and weather recovery logic

    moduleState()->setShutdownState(SHUTDOWN_IDLE);

    moduleState()->setActiveJob(nullptr);
    moduleState()->resetFailureCounters();
    moduleState()->resetAutofocusCompleted();

    // Clear weather shutdown monitoring flag when stopping
    moduleState()->setWeatherShutdownMonitoring(false);

    // If soft shutdown, we return for now
    if (moduleState()->preemptiveShutdown())
    {
        QDateTime const now = SchedulerModuleState::getLocalTime();
        int const nextObservationTime = now.secsTo(moduleState()->preemptiveShutdownWakeupTime());
        moduleState()->setupNextIteration(RUN_WAKEUP,
                                          std::lround(((nextObservationTime + 1) * 1000)
                                                  / KStarsData::Instance()->clock()->scale()));
        // report success
        Q_EMIT schedulerStopped();
        return;
    }

    // Clear target name in capture interface upon stopping
    if (captureInterface().isNull() == false)
        captureInterface()->setProperty("targetName", QString());

    // scriptProcess is no longer used for shutdown.
    // The queue manager handles script execution.

    // report success
    Q_EMIT schedulerStopped();
}

void SchedulerProcess::stopByUser()
{
    // Aborting a capture keeps handling clicks, so a second press can get here while the first one still stops
    const bool before = m_stoppedByUser;
    m_stoppedByUser = true;
    stop();
    m_stoppedByUser = before;
}

void SchedulerProcess::removeAllJobs()
{
    // The load button is disabled while the scheduler runs, but EkosLive and D-Bus clients get here then too.
    // Stop what the active job is doing, as nothing else would once the job is forgotten.
    if (activeJob() != nullptr && (moduleState()->schedulerState() == SCHEDULER_RUNNING
                                   || moduleState()->schedulerState() == SCHEDULER_PAUSED))
        stopCurrentJobAction();

    Q_EMIT clearJobTable();

    // Forget the jobs before they are deleted. The mapping keeps the last job of each optical train even after it
    // has finished, and stopCapturing() would access it during the next run on another train.
    m_activeJobs.clear();
    moduleState()->setActiveJob(nullptr);

    qDeleteAll(moduleState()->jobs());
    moduleState()->mutlableJobs().clear();
    moduleState()->setCurrentPosition(-1);

    // Clients (e.g. EkosLive) keep the jobs last sent to them, so tell them that the queue is empty now
    Q_EMIT jobsUpdated(moduleState()->getJSONJobs());
}

bool SchedulerProcess::loadScheduler(const QString &fileURL)
{
    removeAllJobs();
    return appendEkosScheduleList(fileURL);
}

void SchedulerProcess::setSequence(const QString &sequenceFileURL)
{
    Q_EMIT changeCurrentSequence(sequenceFileURL);
}

void SchedulerProcess::resetAllJobs()
{
    if (moduleState()->schedulerState() == SCHEDULER_RUNNING)
        return;

    // Reset capture count of all jobs before re-evaluating
    for (auto job : moduleState()->jobs())
        job->setCompletedCount(0);

    // Evaluate all jobs, this refreshes storage and resets job states
    startJobEvaluation();
}

bool SchedulerProcess::shouldSchedulerSleep(SchedulerJob * job)
{
    Q_ASSERT_X(nullptr != job, __FUNCTION__,
               "There must be a valid current job for Scheduler to test sleep requirement");

    if (job->getLightFramesRequired() == false)
        return false;

    QDateTime const now = SchedulerModuleState::getLocalTime();
    int const nextObservationTime = now.secsTo(job->getStartupTime());

    // It is possible that the nextObservationTime is far away, but the reason is that
    // the user has edited the jobs, and now the active job is not the next thing scheduled.
    if (getGreedyScheduler()->getScheduledJob() != job)
        return false;

    // Check weather status before starting the job, if we're not already in preemptive shutdown
    if (Options::schedulerWeather())
    {
        ISD::Weather::Status weatherStatus = moduleState()->weatherStatus();
        // Do not evaluate job that are in the process of getting aborted or aborted or complete already
        if (m_WeatherShutdownTimer.isActive() == false && job->getState() < SCHEDJOB_ERROR &&
                (weatherStatus == ISD::Weather::WEATHER_WARNING || weatherStatus == ISD::Weather::WEATHER_ALERT))
        {
            // If we're already in grace period, just indicate we should sleep
            // The wakeup timer has already been scheduled by startShutdownDueToWeather()
            if (moduleState()->weatherGracePeriodActive())
            {
                appendLogText(i18n("Job '%1' cannot start, weather grace period is active.",
                                   job->getName()));
                return true;
            }

            startShutdownDueToWeather();
            return true;
        }
    }
    else
        moduleState()->setWeatherGracePeriodActive(false);

    // If start up procedure is complete and the user selected pre-emptive shutdown, let us check if the next observation time exceed
    // the pre-emptive shutdown time in hours (default 2). If it exceeds that, we perform complete shutdown until next job is ready
    if (moduleState()->startupState() == STARTUP_COMPLETE &&
            Options::preemptiveShutdown() &&
            nextObservationTime > (Options::preemptiveShutdownTime() * 3600))
    {
        appendLogText(i18n(
                          "Job '%1' scheduled for execution at %2. "
                          "Observatory scheduled for shutdown until next job is ready.",
                          job->getName(), job->getStartupTime().toString()));
        moduleState()->enablePreemptiveShutdown(job->getStartupTime());

        // Set up the wakeup timer to prevent scheduler from immediately re-checking
        // and getting stuck in a loop logging the same message repeatedly
        moduleState()->setupNextIteration(RUN_WAKEUP,
                                          std::lround(((nextObservationTime + 1) * 1000) / KStarsData::Instance()->clock()->scale()));

        checkShutdownState();
        Q_EMIT schedulerSleeping(true, false);
        return true;
    }
    // Otherwise, sleep until job is ready
    /* FIXME: if not parking, stop tracking maybe? this would prevent crashes or scheduler stops from leaving the mount to track and bump the pier */
    // If start up procedure is already complete, and we didn't issue any parking commands before and parking is checked and enabled
    // Then we park the mount until next job is ready. But only if the job uses TRACK as its first step, otherwise we cannot get into position again.
    // This is also only performed if next job is due more than the default lead time (5 minutes).
    // If job is due sooner than that is not worth parking and we simply go into sleep or wait modes.
    else if (nextObservationTime > Options::leadTime() * 60 &&
             moduleState()->startupState() == STARTUP_COMPLETE &&
             moduleState()->parkWaitState() == PARKWAIT_IDLE &&
             (job->getStepPipeline() & SchedulerJob::USE_TRACK))
    {
        // Don't park while a meridian flip or slew is pending, check again on the next iteration
        // (returning true keeps the job from being executed).
        if (!waitForMountMotion())
        {
            moduleState()->setupNextIteration(RUN_SCHEDULER);
            return true;
        }

        appendLogText(i18n(
                          "Job '%1' scheduled for execution at %2. "
                          "Parking the mount until the job is ready.",
                          job->getName(), job->getStartupTime().toString()));

        // Use queue manager to park mount programmatically (only if startup queue is enabled)
        if (Options::schedulerStartupEnabled() && m_queueManager && m_queueExecutor)
        {
            // Only add a new park task if the executor is not already running one
            if (!m_queueExecutor->isRunning())
            {
                bool parkStarted = false;
                if (m_queueManager->addMountParkTask())
                {
                    qCInfo(KSTARS_EKOS_SCHEDULER) << "Park task added, starting queue executor.";
                    parkStarted = m_queueExecutor->start();
                    // The executor refused the task: remove it, so that it doesn't run later with another queue
                    if (!parkStarted)
                        m_queueManager->removeItem(m_queueManager->count() - 1);
                }
                if (!parkStarted)
                {
                    appendLogText(i18n("Warning: the park task could not be started, parking the mount directly."));
                    mountInterface()->call(QDBus::AutoDetect, "park");
                }
            }
            // else: park task already in progress, fall through to sleep below
        }
        else
        {
            // Queue disabled or unavailable - park directly via DBus
            qCInfo(KSTARS_EKOS_SCHEDULER) << "Startup queue disabled or unavailable, parking mount directly via DBus.";
            mountInterface()->call(QDBus::AutoDetect, "park");
        }

        // Sleep until the job is due regardless of whether the park task is new or already in progress.
        // Without this the scheduler busy-loops every second instead of sleeping.
        moduleState()->setupNextIteration(RUN_WAKEUP,
                                          std::lround(((nextObservationTime + 1) * 1000)
                                                  / KStarsData::Instance()->clock()->scale()));
        Q_EMIT schedulerSleeping(false, true);
        return true;
    }
    else if (nextObservationTime > Options::leadTime() * 60)
    {
        auto log = i18n("Sleeping until observation job %1 is ready at %2", job->getName(),
                        now.addSecs(nextObservationTime + 1).toString());
        appendLogText(log);
        KSNotification::event(QLatin1String("SchedulerSleeping"), log, KSNotification::Scheduler,
                              KSNotification::Info);

        // Warn the user if the next job is really far away - 60/5 = 12 times the lead time
        if (nextObservationTime > Options::leadTime() * 60 * 12 && !Options::preemptiveShutdown())
        {
            dms delay(static_cast<double>(nextObservationTime * 15.0 / 3600.0));
            appendLogText(i18n(
                              "Warning: Job '%1' is %2 away from now, you may want to enable Preemptive Shutdown.",
                              job->getName(), delay.toHMSString()));
        }

        /* FIXME: stop tracking now */

        // Wake up when job is due.
        // FIXME: Implement waking up periodically before job is due for weather check.
        // int const nextWakeup = nextObservationTime < 60 ? nextObservationTime : 60;
        moduleState()->setupNextIteration(RUN_WAKEUP,
                                          std::lround(((nextObservationTime + 1) * 1000) / KStarsData::Instance()->clock()->scale()));

        Q_EMIT schedulerSleeping(false, true);
        return true;
    }

    return false;
}

void SchedulerProcess::startSlew()
{
    Q_ASSERT_X(nullptr != activeJob(), __FUNCTION__, "Job starting slewing must be valid");

    // If the mount was parked by a pause or the end-user, unpark before slewing
    if (isMountParked())
    {
        if (Options::schedulerStartupEnabled() && m_queueManager && m_queueExecutor)
        {
            // Guard: if an unpark task is already running, wait for it to complete
            if (m_queueExecutor->isRunning())
                return;

            if (m_queueManager->addMountUnparkTask())
            {
                appendLogText(i18n("Mount is parked, adding unpark task before slewing."));
                if (m_queueExecutor->start())  // actually run the unpark task
                    return;
                // The executor refused the task: remove it, so that it doesn't run later with another queue
                m_queueManager->removeItem(m_queueManager->count() - 1);
            }
            // Without the unpark task the job would wait here forever: unpark directly and slew
            appendLogText(i18n("Warning: the unpark task could not be started, unparking the mount directly."));
            mountInterface()->call(QDBus::AutoDetect, "unpark");
        }
        else
        {
            // Queue disabled or unavailable - unpark directly via DBus
            qCInfo(KSTARS_EKOS_SCHEDULER) << "Startup queue disabled or unavailable, unparking mount directly via DBus.";
            mountInterface()->call(QDBus::AutoDetect, "unpark");
        }
    }

    if (Options::resetMountModelBeforeJob())
    {
        mountInterface()->call(QDBus::AutoDetect, "resetModel");
    }

    SkyPoint target = activeJob()->getTargetCoords();
    QList<QVariant> telescopeSlew;
    telescopeSlew.append(target.ra().Hours());
    telescopeSlew.append(target.dec().Degrees());

    // Remembered for a slew that ends without tracking, see switchTrackingOnAtTarget()
    m_slewTarget = SkyPoint(target.ra().Hours(), target.dec().Degrees());
    m_slewTrackingRequested = false;

    QDBusReply<bool> const slewModeReply = mountInterface()->callWithArgumentList(QDBus::AutoDetect, "slew",
                                           telescopeSlew);

    if (slewModeReply.error().type() != QDBusError::NoError)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' slew request received DBUS error: %2").arg(
                                              activeJob()->getName(), QDBusError::errorString(slewModeReply.error().type()));
        if (!manageConnectionLoss())
            activeJob()->setState(SCHEDJOB_ERROR);
    }
    else
    {
        moduleState()->updateJobStage(SCHEDSTAGE_SLEWING);
        appendLogText(i18n("Job '%1' is slewing to target.", activeJob()->getName()));
    }
}

void SchedulerProcess::startFocusing()
{
    Q_ASSERT_X(nullptr != activeJob(), __FUNCTION__, "Job starting focusing must be valid");
    // 2017-09-30 Jasem: We're skipping post align focusing now as it can be performed
    // when first focus request is made in capture module
    if (activeJob()->getStage() == SCHEDSTAGE_RESLEWING_COMPLETE ||
            activeJob()->getStage() == SCHEDSTAGE_POSTALIGN_FOCUSING)
    {
        // Clear the HFR limit value set in the capture module
        captureInterface()->call(QDBus::AutoDetect, "clearAutoFocusHFR");
        // Reset Focus frame so that next frame take a full-resolution capture first.
        focusInterface()->call(QDBus::AutoDetect, "resetFrame");
        moduleState()->updateJobStage(SCHEDSTAGE_POSTALIGN_FOCUSING_COMPLETE);
        getNextAction();
        return;
    }

    if (activeJob()->getOpticalTrain() != "")
        m_activeJobs.insert(activeJob()->getOpticalTrain(), activeJob());
    else
    {
        QVariant opticalTrain = captureInterface()->property("opticalTrain");

        if (opticalTrain.isValid() == false)
        {
            qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' opticalTrain request failed.").arg(activeJob()->getName());
            if (!manageConnectionLoss())
            {
                activeJob()->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            return;
        }
        // use the default optical train for the active job
        m_activeJobs.insert(opticalTrain.toString(), activeJob());
        activeJob()->setOpticalTrain(opticalTrain.toString());
    }

    // start focusing of the lead job
    startFocusing(activeJob());
    // start focusing of all follower jobds
    for (auto follower : activeJob()->followerJobs())
    {
        m_activeJobs.insert(follower->getOpticalTrain(), follower);
        startFocusing(follower);
    }
}


void SchedulerProcess::startFocusing(SchedulerJob *job)
{
    //ensure that the camera module is created for all involved trains
    QList<QVariant> findCameraPositionArgs;
    findCameraPositionArgs.append(job->getOpticalTrain());
    findCameraPositionArgs.append( true );
    captureInterface()->callWithArgumentList( QDBus::AutoDetect, "findCameraPosition", findCameraPositionArgs );

    // Check if autofocus is supported
    QDBusReply<bool> boolReply;
    QList<QVariant> dBusArgs;
    dBusArgs.append(job->getOpticalTrain());
    boolReply = focusInterface()->callWithArgumentList(QDBus::AutoDetect, "canAutoFocus", dBusArgs);

    if (boolReply.error().type() != QDBusError::NoError)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' canAutoFocus request received DBUS error: %2").arg(
                                              job->getName(), QDBusError::errorString(boolReply.error().type()));
        if (!manageConnectionLoss())
        {
            job->setState(SCHEDJOB_ERROR);
            findNextJob();
        }
        return;
    }

    if (boolReply.value() == false)
    {
        appendLogText(i18n("Warning: job '%1' is unable to proceed with autofocus on train '%2', not supported.",
                           job->getName(), job->getOpticalTrain()));
        job->setStepPipeline(
            static_cast<SchedulerJob::StepPipeline>(job->getStepPipeline() & ~SchedulerJob::USE_FOCUS));
        moduleState()->setAutofocusCompleted(job->getOpticalTrain(), true);
        if (moduleState()->autofocusCompleted())
        {
            moduleState()->updateJobStage(SCHEDSTAGE_FOCUS_COMPLETE);
            getNextAction();
            return;
        }

        // Other trains are still focusing: wait for them, but never start autofocus on this train
        moduleState()->updateJobStage(SCHEDSTAGE_FOCUSING);
        moduleState()->startCurrentOperationTimer();
        return;
    }

    QDBusMessage reply;

    // Clear the HFR limit value set in the capture module
    if ((reply = captureInterface()->callWithArgumentList(QDBus::AutoDetect, "clearAutoFocusHFR",
                 dBusArgs)).type() == QDBusMessage::ErrorMessage)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' clearAutoFocusHFR request received DBUS error: %2").arg(
                                              job->getName(), reply.errorMessage());
        if (!manageConnectionLoss())
        {
            job->setState(SCHEDJOB_ERROR);
            findNextJob();
        }
        return;
    }

    // We always need to reset frame first
    if ((reply = focusInterface()->callWithArgumentList(QDBus::AutoDetect, "resetFrame",
                 dBusArgs)).type() == QDBusMessage::ErrorMessage)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' resetFrame request received DBUS error: %2").arg(
                                              job->getName(), reply.errorMessage());
        if (!manageConnectionLoss())
        {
            job->setState(SCHEDJOB_ERROR);
            findNextJob();
        }
        return;
    }


    // If we have a LIGHT filter set, let's set it.
    if (!job->getInitialFilter().isEmpty())
    {
        dBusArgs.clear();
        dBusArgs.append(job->getInitialFilter());
        dBusArgs.append(job->getOpticalTrain());
        if ((reply = focusInterface()->callWithArgumentList(QDBus::AutoDetect, "setFilter",
                     dBusArgs)).type() == QDBusMessage::ErrorMessage)
        {
            qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' setFilter request received DBUS error: %1").arg(
                                                  job->getName(), reply.errorMessage());
            if (!manageConnectionLoss())
            {
                job->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            return;
        }
    }

    dBusArgs.clear();
    dBusArgs.append(job->getOpticalTrain());
    boolReply = focusInterface()->callWithArgumentList(QDBus::AutoDetect, "useFullField", dBusArgs);

    if (boolReply.error().type() != QDBusError::NoError)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' useFullField request received DBUS error: %2").arg(
                                              job->getName(), QDBusError::errorString(boolReply.error().type()));
        if (!manageConnectionLoss())
        {
            job->setState(SCHEDJOB_ERROR);
            findNextJob();
        }
        return;
    }

    if (boolReply.value() == false)
    {
        // Set autostar if full field option is false
        dBusArgs.clear();
        dBusArgs.append(true);
        dBusArgs.append(job->getOpticalTrain());
        if ((reply = focusInterface()->callWithArgumentList(QDBus::AutoDetect, "setAutoStarEnabled", dBusArgs)).type() ==
                QDBusMessage::ErrorMessage)
        {
            qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' setAutoFocusStar request received DBUS error: %1").arg(
                                                  job->getName(), reply.errorMessage());
            if (!manageConnectionLoss())
            {
                job->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            return;
        }
    }

    // Start auto-focus
    dBusArgs.clear();
    dBusArgs.append(job->getOpticalTrain());
    if ((reply = focusInterface()->callWithArgumentList(QDBus::AutoDetect, "start",
                 dBusArgs)).type() == QDBusMessage::ErrorMessage)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' startFocus request received DBUS error: %2").arg(
                                              job->getName(), reply.errorMessage());
        if (!manageConnectionLoss())
        {
            job->setState(SCHEDJOB_ERROR);
            findNextJob();
        }
        return;
    }

    moduleState()->updateJobStage(SCHEDSTAGE_FOCUSING);
    appendLogText(i18n("Job '%1' is focusing.", job->getName()));
    moduleState()->startCurrentOperationTimer();
}

void SchedulerProcess::startAstrometry()
{
    Q_ASSERT_X(nullptr != activeJob(), __FUNCTION__, "Job starting aligning must be valid");

    QDBusMessage reply;
    setSolverAction(Align::GOTO_SLEW);

    // Always turn update coords on
    //QVariant arg(true);
    //alignInterface->call(QDBus::AutoDetect, "setUpdateCoords", arg);

    // Reset the solver speedup (using the last successful index file and healpix for the
    // pointing check) when re-aligning.
    moduleState()->setIndexToUse(-1);
    moduleState()->setHealpixToUse(-1);

    // If FITS file is specified, then we use load and slew
    if (activeJob()->getFITSFile().isEmpty() == false)
    {
        auto path = activeJob()->getFITSFile().toString(QUrl::PreferLocalFile);
        // check if the file exists
        if (QFile::exists(path) == false)
        {
            appendLogText(i18n("Warning: job '%1' target FITS file does not exist.", activeJob()->getName()));
            activeJob()->setState(SCHEDJOB_ERROR);
            findNextJob();
            return;
        }

        QList<QVariant> solveArgs;
        solveArgs.append(path);

        if ((reply = alignInterface()->callWithArgumentList(QDBus::AutoDetect, "loadAndSlew", solveArgs)).type() ==
                QDBusMessage::ErrorMessage)
        {
            appendLogText(i18n("Warning: job '%1' loadAndSlew request received DBUS error: %2",
                               activeJob()->getName(), reply.errorMessage()));
            if (!manageConnectionLoss())
            {
                activeJob()->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            return;
        }
        else if (reply.arguments().first().toBool() == false)
        {
            appendLogText(i18n("Warning: job '%1' loadAndSlew request failed.", activeJob()->getName()));
            activeJob()->setState(SCHEDJOB_ABORTED);
            findNextJob();
            return;
        }

        appendLogText(i18n("Job '%1' is plate solving %2.", activeJob()->getName(), activeJob()->getFITSFile().fileName()));
    }
    else
    {
        // JM 2020.08.20: Send J2000 TargetCoords to Align module so that we always resort back to the
        // target original targets even if we drifted away due to any reason like guiding calibration failures.
        const SkyPoint targetCoords = activeJob()->getTargetCoords();
        QList<QVariant> targetArgs, rotationArgs;
        targetArgs << targetCoords.ra0().Hours() << targetCoords.dec0().Degrees();
        rotationArgs << activeJob()->getPositionAngle();

        if ((reply = alignInterface()->callWithArgumentList(QDBus::AutoDetect, "setTargetCoords",
                     targetArgs)).type() == QDBusMessage::ErrorMessage)
        {
            appendLogText(i18n("Warning: job '%1' setTargetCoords request received DBUS error: %2",
                               activeJob()->getName(), reply.errorMessage()));
            if (!manageConnectionLoss())
            {
                activeJob()->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            return;
        }

        // Only send if it has valid value.
        if (activeJob()->getPositionAngle() >= -180)
        {
            if ((reply = alignInterface()->callWithArgumentList(QDBus::AutoDetect, "setTargetPositionAngle",
                         rotationArgs)).type() == QDBusMessage::ErrorMessage)
            {
                appendLogText(i18n("Warning: job '%1' setTargetPositionAngle request received DBUS error: %2").arg(
                                  activeJob()->getName(), reply.errorMessage()));
                if (!manageConnectionLoss())
                {
                    activeJob()->setState(SCHEDJOB_ERROR);
                    findNextJob();
                }
                return;
            }
        }

        if ((reply = alignInterface()->call(QDBus::AutoDetect, "captureAndSolve")).type() == QDBusMessage::ErrorMessage)
        {
            appendLogText(i18n("Warning: job '%1' captureAndSolve request received DBUS error: %2").arg(
                              activeJob()->getName(), reply.errorMessage()));
            if (!manageConnectionLoss())
            {
                activeJob()->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            return;
        }
        else if (reply.arguments().first().toBool() == false)
        {
            appendLogText(i18n("Warning: job '%1' captureAndSolve request failed.", activeJob()->getName()));
            activeJob()->setState(SCHEDJOB_ABORTED);
            findNextJob();
            return;
        }

        appendLogText(i18n("Job '%1' is capturing and plate solving.", activeJob()->getName()));
    }

    /* FIXME: not supposed to modify the job */
    moduleState()->updateJobStage(SCHEDSTAGE_ALIGNING);
    moduleState()->startCurrentOperationTimer();
}

void SchedulerProcess::startGuiding(bool resetCalibration)
{
    Q_ASSERT_X(nullptr != activeJob(), __FUNCTION__, "Job starting guiding must be valid");

    // avoid starting the guider twice
    if (resetCalibration == false && getGuidingStatus() == GUIDE_GUIDING)
    {
        moduleState()->updateJobStage(SCHEDSTAGE_GUIDING_COMPLETE);
        appendLogText(i18n("Guiding already running for %1, starting next scheduler action...", activeJob()->getName()));
        getNextAction();
        moduleState()->startCurrentOperationTimer();
        return;
    }

    // Connect Guider
    guideInterface()->call(QDBus::AutoDetect, "connectGuider");

    // Set Auto Star to true
    QVariant arg(true);
    guideInterface()->call(QDBus::AutoDetect, "setAutoStarEnabled", arg);

    // Only reset calibration on trouble
    // and if we are allowed to reset calibration (true by default)
    if (resetCalibration && Options::resetGuideCalibration())
    {
        guideInterface()->call(QDBus::AutoDetect, "clearCalibration");
    }

    guideInterface()->call(QDBus::AutoDetect, "guide");

    moduleState()->updateJobStage(SCHEDSTAGE_GUIDING);

    appendLogText(i18n("Starting guiding procedure for %1 ...", activeJob()->getName()));

    // Start the wall-clock timer for the guiding stage (only records on first call,
    // not reset on retries — used to detect infinite guide-retry loops).
    moduleState()->startGuidingStageTimer();
    moduleState()->startCurrentOperationTimer();
}

void SchedulerProcess::stopGuiding()
{
    if (!guideInterface())
        return;

    // Tell guider to abort if the current job requires guiding - end-user may enable guiding manually before observation
    if (nullptr != activeJob() && (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE))
    {
        qCInfo(KSTARS_EKOS_SCHEDULER) << QString("Job '%1' is stopping guiding...").arg(activeJob()->getName());
        guideInterface()->call(QDBus::AutoDetect, "abort");
        moduleState()->resetGuideFailureCount();
        // abort all follower jobs
        stopCapturing("", true);
    }

    // In any case, stop the automatic guider restart
    if (moduleState()->isGuidingTimerActive())
        moduleState()->cancelGuidingTimer();
}

void SchedulerProcess::processGuidingTimer()
{
    if ((moduleState()->restartGuidingInterval() > 0) &&
            (moduleState()->restartGuidingTime().msecsTo(KStarsData::Instance()->ut()) > moduleState()->restartGuidingInterval()))
    {
        moduleState()->cancelGuidingTimer();
        startGuiding(true);
    }
}

void SchedulerProcess::startCapture(bool restart)
{
    Q_ASSERT_X(nullptr != activeJob(), __FUNCTION__, "Job starting capturing must be valid");

    // A capture that was interrupted, e.g. by a guiding failure, resumes its sequence once guiding runs again.
    // Loading the sequence again would start it over from the first row.
    restart = restart || moduleState()->captureRestartPending();

    // ensure that guiding is running before we start capturing
    if (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE && getGuidingStatus() != GUIDE_GUIDING)
    {
        // guiding should run, but it doesn't. So start guiding first, and capture after it
        moduleState()->setCaptureRestartPending(restart);
        moduleState()->updateJobStage(SCHEDSTAGE_GUIDING);
        startGuiding();
        return;
    }

    moduleState()->setCaptureRestartPending(false);
    startSingleCapture(activeJob(), restart);
    for (auto follower : activeJob()->followerJobs())
    {
        // start follower jobs that scheduled or that were already capturing, but stopped
        if (follower->getState() == SCHEDJOB_SCHEDULED || (follower->getStage() == SCHEDSTAGE_CAPTURING && follower->isStopped()))
        {
            follower->setState(SCHEDJOB_BUSY);
            follower->setStage(SCHEDSTAGE_CAPTURING);
            startSingleCapture(follower, restart);
        }
    }

    moduleState()->updateJobStage(SCHEDSTAGE_CAPTURING);

    KSNotification::event(QLatin1String("EkosScheduledImagingStart"),
                          i18n("Ekos job (%1) - Capture started", activeJob()->getName()), KSNotification::Scheduler);

    if (moduleState()->captureBatch() > 0)
        appendLogText(i18n("Job '%1' capture is in progress (batch #%2)...", activeJob()->getName(),
                           moduleState()->captureBatch() + 1));
    else
        appendLogText(i18n("Job '%1' capture is in progress...", activeJob()->getName()));

    moduleState()->startCurrentOperationTimer();
}

void SchedulerProcess::startSingleCapture(SchedulerJob *job, bool restart)
{
    captureInterface()->setProperty("targetName", job->getName());

    QString url = job->getSequenceFile().toLocalFile();
    QVariant train(job->getOpticalTrain());

    // Refresh the job's captured frames map from the module state before restarting
    if (restart == true)
    {
        SchedulerUtils::estimateJobTime(job, moduleState()->capturedFramesCount(), this);
    }

    if (restart == false)
    {
        QList<QVariant> dbusargs;
        QVariant isLead(job->isLead());
        // override targets from sequence queue file
        QVariant targetName(job->getName());
        dbusargs.append(url);
        dbusargs.append(train);
        dbusargs.append(isLead);
        dbusargs.append(targetName);
        QDBusReply<bool> const captureReply = captureInterface()->callWithArgumentList(QDBus::AutoDetect,
                                              "loadSequenceQueue",
                                              dbusargs);
        if (captureReply.error().type() != QDBusError::NoError)
        {
            qCCritical(KSTARS_EKOS_SCHEDULER) <<
                                              QString("Warning: job '%1' loadSequenceQueue request received DBUS error: %1").arg(job->getName()).arg(
                                                  captureReply.error().message());
            if (!manageConnectionLoss())
                job->setState(SCHEDJOB_ERROR);
            return;
        }
        // Check if loading sequence fails for whatever reason
        else if (captureReply.value() == false)
        {
            qCCritical(KSTARS_EKOS_SCHEDULER) <<
                                              QString("Warning: job '%1' loadSequenceQueue request failed").arg(job->getName());
            if (!manageConnectionLoss())
                job->setState(SCHEDJOB_ERROR);
            return;
        }
    }

    const CapturedFramesMap fMap = job->getCapturedFramesMap();

    for (auto &e : fMap.keys())
    {
        QList<QVariant> dbusargs;
        QDBusMessage reply;
        dbusargs.append(e);
        dbusargs.append(fMap.value(e));
        dbusargs.append(train);

        if ((reply = captureInterface()->callWithArgumentList(QDBus::Block, "setCapturedFramesMap",
                     dbusargs)).type() ==
                QDBusMessage::ErrorMessage)
        {
            qCCritical(KSTARS_EKOS_SCHEDULER) <<
                                              QString("Warning: job '%1' setCapturedFramesCount request received DBUS error: %1").arg(job->getName()).arg(
                                                  reply.errorMessage());
            if (!manageConnectionLoss())
                job->setState(SCHEDJOB_ERROR);
            return;
        }
    }

    // Start capture process
    QList<QVariant> dbusargs;
    dbusargs.append(train);

    QDBusReply<QString> const startReply = captureInterface()->callWithArgumentList(QDBus::AutoDetect, "start",
                                           dbusargs);

    if (startReply.error().type() != QDBusError::NoError)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) <<
                                          QString("Warning: job '%1' start request received DBUS error: %1").arg(job->getName()).arg(
                                              startReply.error().message());
        if (!manageConnectionLoss())
            job->setState(SCHEDJOB_ERROR);
        return;
    }

    QString trainName = startReply.value();
    m_activeJobs[trainName] = job;
    // set the
}

void SchedulerProcess::setSolverAction(Align::GotoMode mode)
{
    QVariant gotoMode(static_cast<int>(mode));
    alignInterface()->call(QDBus::AutoDetect, "setSolverAction", gotoMode);
}

void SchedulerProcess::loadProfiles()
{
    qCDebug(KSTARS_EKOS_SCHEDULER) << "Loading profiles";
    QDBusReply<QStringList> profiles = ekosInterface()->call(QDBus::AutoDetect, "getProfiles");

    if (profiles.error().type() == QDBusError::NoError)
        moduleState()->updateProfiles(profiles);
}


bool SchedulerProcess::checkEkosState()
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED)
        return false;

    switch (moduleState()->ekosState())
    {
        case EKOS_IDLE:
        {
            if (moduleState()->ekosCommunicationStatus() == Ekos::Success)
            {
                moduleState()->setEkosState(EKOS_READY);
                return true;
            }
            else
            {
                ekosInterface()->call(QDBus::AutoDetect, "start");
                moduleState()->setEkosState(EKOS_STARTING);
                moduleState()->startCurrentOperationTimer();

                qCInfo(KSTARS_EKOS_SCHEDULER) << "Ekos communication status is" << moduleState()->ekosCommunicationStatus() <<
                                                 "Starting Ekos...";

                return false;
            }
        }

        case EKOS_STARTING:
        {
            if (moduleState()->ekosCommunicationStatus() == Ekos::Success)
            {
                appendLogText(i18n("Ekos started."));
                moduleState()->resetEkosConnectFailureCount();
                moduleState()->setEkosState(EKOS_READY);
                return true;
            }
            else if (moduleState()->ekosCommunicationStatus() == Ekos::Error)
            {
                if (moduleState()->increaseEkosConnectFailureCount())
                {
                    appendLogText(i18n("Starting Ekos failed. Retrying..."));
                    ekosInterface()->call(QDBus::AutoDetect, "start");
                    return false;
                }

                appendLogText(i18n("Starting Ekos failed."));
                stop();
                return false;
            }
            else if (moduleState()->ekosCommunicationStatus() == Ekos::Idle)
                return false;
            // If a minute passed, give up
            else if (moduleState()->getCurrentOperationMsec() > (60 * 1000))
            {
                if (moduleState()->increaseEkosConnectFailureCount())
                {
                    appendLogText(i18n("Starting Ekos timed out. Retrying..."));
                    ekosInterface()->call(QDBus::AutoDetect, "stop");
                    QTimer::singleShot(1000, this, [&]()
                    {
                        ekosInterface()->call(QDBus::AutoDetect, "start");
                        moduleState()->startCurrentOperationTimer();
                    });
                    return false;
                }

                appendLogText(i18n("Starting Ekos timed out."));
                stop();
                return false;
            }
        }
        break;

        case EKOS_STOPPING:
        {
            if (moduleState()->ekosCommunicationStatus() == Ekos::Idle)
            {
                appendLogText(i18n("Ekos stopped."));
                moduleState()->setEkosState(EKOS_IDLE);
                return true;
            }
        }
        break;

        case EKOS_READY:
            return true;
    }
    return false;
}

bool SchedulerProcess::checkINDIState()
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED)
        return false;

    switch (moduleState()->indiState())
    {
        case INDI_IDLE:
        {
            if (moduleState()->indiCommunicationStatus() == Ekos::Success)
            {
                moduleState()->setIndiState(INDI_PROPERTY_CHECK);
                moduleState()->resetIndiConnectFailureCount();
                qCDebug(KSTARS_EKOS_SCHEDULER) << "Checking INDI Properties...";
            }
            else
            {
                qCDebug(KSTARS_EKOS_SCHEDULER) << "Connecting INDI devices...";
                ekosInterface()->call(QDBus::AutoDetect, "connectDevices");
                moduleState()->setIndiState(INDI_CONNECTING);

                moduleState()->startCurrentOperationTimer();
            }
        }
        break;

        case INDI_CONNECTING:
        {
            if (moduleState()->indiCommunicationStatus() == Ekos::Success)
            {
                appendLogText(i18n("INDI devices connected."));
                moduleState()->setIndiState(INDI_PROPERTY_CHECK);
            }
            else if (moduleState()->indiCommunicationStatus() == Ekos::Error)
            {
                if (moduleState()->increaseIndiConnectFailureCount() <= moduleState()->maxFailureAttempts())
                {
                    appendLogText(i18n("One or more INDI devices failed to connect. Retrying..."));
                    ekosInterface()->call(QDBus::AutoDetect, "connectDevices");
                }
                else
                {
                    appendLogText(i18n("One or more INDI devices failed to connect. Check INDI control panel for details."));
                    stop();
                }
            }
            // If 30 seconds passed, we retry
            else if (moduleState()->getCurrentOperationMsec() > (30 * 1000))
            {
                if (moduleState()->increaseIndiConnectFailureCount() <= moduleState()->maxFailureAttempts())
                {
                    appendLogText(i18n("One or more INDI devices timed out. Retrying..."));
                    ekosInterface()->call(QDBus::AutoDetect, "connectDevices");
                    moduleState()->startCurrentOperationTimer();
                }
                else
                {
                    appendLogText(i18n("One or more INDI devices timed out. Check INDI control panel for details."));
                    stop();
                }
            }
        }
        break;

        case INDI_DISCONNECTING:
        {
            if (moduleState()->indiCommunicationStatus() == Ekos::Idle)
            {
                appendLogText(i18n("INDI devices disconnected."));
                moduleState()->setIndiState(INDI_IDLE);
                return true;
            }
        }
        break;

        case INDI_PROPERTY_CHECK:
        {
            qCDebug(KSTARS_EKOS_SCHEDULER) << "Checking INDI properties.";
            // Unparking procedures are now handled by the startup queue, so these explicit checks are removed.
            // The queue manager will handle device readiness.

            // capture interface is required at all times to proceed.
            if (captureInterface().isNull())
                return false;

            if (moduleState()->captureReady() == false)
            {
                QVariant hasCoolerControl = captureInterface()->property("coolerControl");
                qCDebug(KSTARS_EKOS_SCHEDULER) << "Cooler control" << (!hasCoolerControl.isValid() ? "invalid" :
                                               (hasCoolerControl.toBool() ? "True" : "Faklse"));
                if (hasCoolerControl.isValid())
                    moduleState()->setCaptureReady(true);
                else
                    qCWarning(KSTARS_EKOS_SCHEDULER) << "Capture module is not ready yet...";
            }

            moduleState()->setIndiState(INDI_READY);
            moduleState()->resetIndiConnectFailureCount();

            return proceedToPostStartup();
        }

        case INDI_READY:
            // The startup state can be reset to STARTUP_IDLE while INDI stays connected, e.g. when
            // resuming a paused scheduler. The property check above is not run again in that case,
            // so the startup has to move on from here, or it never reaches STARTUP_COMPLETE and the
            // scheduler neither parks the mount nor shuts down when it has to wait for the next job.
            return proceedToPostStartup();
    }

    return false;
}

bool SchedulerProcess::proceedToPostStartup()
{
    // If we were waiting for INDI during startup, transition to post-devices phase
    if (moduleState()->startupState() == STARTUP_PRE_DEVICES)
    {
        appendLogText(i18n("INDI devices ready. Proceeding to post-startup phase..."));
        moduleState()->setStartupState(STARTUP_POST_DEVICES);
        // Return false so the scheduler re-enters checkStartupState() on the next tick
        // and properly executes the STARTUP_POST_DEVICES phase (post-startup queue)
        // before proceeding to executeJob(). Without this, the race between
        // checkINDIState() setting STARTUP_POST_DEVICES and checkStartupState() seeing it
        // causes the post-startup queue (e.g. unpark mount) to be skipped when Ekos/INDI
        // is already running from the previous night.
        return false;
    }

    return true;
}

bool SchedulerProcess::completeShutdown()
{
    // Clear the queue BEFORE disconnecting devices to prevent crashes
    // This releases device pointers while devices are still valid
    if (m_queueManager && moduleState()->indiState() != INDI_IDLE)
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Clearing queue manager before device disconnection...";
        m_queueManager->clear();
    }

    // If INDI is not done disconnecting, try again later
    if (moduleState()->indiState() == INDI_DISCONNECTING
            && checkINDIState() == false)
        return false;

    // Safety net: if the pre-shutdown tasks failed and left the mount unparked, switch tracking off before INDI is
    // disconnected or the shutdown ends. Some drivers keep tracking after a disconnect.
    const bool disconnectFollows = moduleState()->weatherGracePeriodActive() == false &&
                                   moduleState()->indiState() != INDI_IDLE && Options::stopEkosAfterShutdown();
    if (switchTrackingOffIfUnparked(disconnectFollows) == false)
        return false;

    // If we are in weather grace period, never shutdown completely
    if (moduleState()->weatherGracePeriodActive() == false)
    {
        // Disconnect INDI if required first
        if (moduleState()->indiState() != INDI_IDLE && Options::stopEkosAfterShutdown())
        {
            disconnectINDI();
            return false;
        }

        // If Ekos is not done stopping, try again later
        if (moduleState()->ekosState() == EKOS_STOPPING && checkEkosState() == false)
            return false;

        // Stop Ekos if required.
        if (moduleState()->ekosState() != EKOS_IDLE && Options::stopEkosAfterShutdown())
        {
            stopEkos();
            return false;
        }

        // Check if we need to stop Ekos/INDI or if they're already stopped
        bool ekosIndiHandled = (moduleState()->ekosState() == EKOS_IDLE && moduleState()->indiState() == INDI_IDLE) ||
                               !Options::stopEkosAfterShutdown();

        if (ekosIndiHandled)
        {
            // Only run post-shutdown queue if we came from pre-shutdown (not if we're already done)
            if (moduleState()->shutdownState() != SHUTDOWN_POST_QUEUE_RUNNING &&
                    moduleState()->shutdownState() != SHUTDOWN_COMPLETE)
            {
                // Phase 2: Execute post-shutdown tasks (after Ekos/INDI stop)
                if (Options::schedulerShutdownEnabled() && m_queueManager && !moduleState()->postShutdownScriptURL().isEmpty())
                {
                    QString queueFile = moduleState()->postShutdownScriptURL().toLocalFile();
                    if (loadShutdownQueue(queueFile, false))
                    {
                        if (m_queueManager->count() > 0)
                        {
                            appendLogText(i18n("Executing post-shutdown tasks from %1...", queueFile));
                            moduleState()->setShutdownState(SHUTDOWN_POST_QUEUE_RUNNING);
                            m_queueExecutor->start();
                            return false;
                        }
                        else
                        {
                            // Queue loaded but is empty - consider shutdown complete
                            appendLogText(i18n("Post-shutdown queue is empty, shutdown complete."));
                            moduleState()->setShutdownState(SHUTDOWN_COMPLETE);
                        }
                    }
                    else
                    {
                        moduleState()->setShutdownState(SHUTDOWN_ERROR);
                        return false;
                    }
                }
                else
                {
                    // No post-shutdown queue configured - shutdown is complete
                    moduleState()->setShutdownState(SHUTDOWN_COMPLETE);
                }
            }
        }
    }

    // A failed shutdown task (e.g. the park) is reported even though the remaining steps completed
    if (reportShutdownQueueFailure() == false)
    {
        if (moduleState()->shutdownState() == SHUTDOWN_COMPLETE)
            appendLogText(i18n("Shutdown complete."));
        else
            appendLogText(i18n("Shutdown procedure failed, aborting..."));
    }

    // If we're in weather shutdown monitoring mode, keep scheduler running
    if (moduleState()->weatherShutdownMonitoring())
    {
        appendLogText(i18n("Entering weather monitoring mode. Waiting for weather to improve..."));
        // Reset shutdown state to prevent repeated calls to completeShutdown()
        moduleState()->setShutdownState(SHUTDOWN_IDLE);
        // Use a minimum 5-minute safety-net interval when grace period is 0 (indefinite wait).
        // Primary recovery is event-driven via setWeatherStatus() which triggers RUN_WAKEUP in 10ms.
        const int monitoringInterval = Options::schedulerWeatherGracePeriod() > 0
                                       ? static_cast<int>(Options::schedulerWeatherGracePeriod() * 60000)
                                       : 5 * 60 * 1000;
        moduleState()->setupNextIteration(RUN_WAKEUP, monitoringInterval);
        Q_EMIT schedulerSleeping(false, true);
        return true;
    }

    // Stop Scheduler
    stop();

    return true;
}

bool SchedulerProcess::loadShutdownQueue(const QString &queueFile, bool preShutdown)
{
    const bool loaded = m_queueManager->loadQueue(queueFile, QueueManager::LOAD_VALID_TASKS);
    const QStringList skipped = m_queueManager->loadErrors();
    if (loaded && skipped.isEmpty())
        return true;

    QString error = preShutdown ? i18n("Failed to load pre-shutdown queue from %1", queueFile)
                    : i18n("Failed to load post-shutdown queue from %1", queueFile);
    if (skipped.isEmpty() == false)
        error = i18nc("what failed, then the reason", "%1: %2", error, skipped.join(QLatin1String("; ")));
    appendLogText(error);
    if (m_lastShutdownQueueError.isEmpty())
        m_lastShutdownQueueError = error;
    if (preShutdown)
        m_preShutdownQueueFailed = true;

    // Closing what can be closed is safer than doing nothing, the failure is reported when the shutdown ends
    if (loaded && m_queueManager->count() > 0)
    {
        appendLogText(i18n("Running the other shutdown tasks."));
        return true;
    }
    return false;
}

void SchedulerProcess::checkShutdownQueues()
{
    if (Options::schedulerShutdownEnabled() == false)
        return;

    for (const QUrl &url :
            {
                moduleState()->preShutdownScriptURL(), moduleState()->postShutdownScriptURL()
            })
    {
        if (url.isEmpty())
            continue;
        // not the Scheduler's own queue, it may hold tasks
        QueueManager queue;
        const QString queueFile = url.toLocalFile();
        if (queue.loadQueue(queueFile, QueueManager::LOAD_VALID_TASKS) == false)
            appendLogText(i18n("Warning: shutdown queue %1 cannot be loaded.", queueFile));
        else if (queue.loadErrors().isEmpty() == false)
            appendLogText(i18n("Warning: shutdown queue %1 has tasks that cannot run: %2", queueFile,
                               queue.loadErrors().join(QLatin1String("; "))));
    }
}

bool SchedulerProcess::reportShutdownQueueFailure()
{
    if (m_lastShutdownQueueError.isEmpty())
        return false;

    const QString message = i18n("Shutdown procedure failed: %1", m_lastShutdownQueueError);
    appendLogText(message);
    KSNotification::event(QLatin1String("ObservatoryShutdownFailed"), message, KSNotification::Scheduler,
                          KSNotification::Alert);
    // Report it once
    m_lastShutdownQueueError.clear();
    return true;
}

bool SchedulerProcess::switchTrackingOffIfUnparked(bool disconnectFollows)
{
    // Nothing failed, or the safety net already ran in this shutdown
    if (m_preShutdownQueueFailed == false)
        return true;

    // Every "go on" ends the safety net for this shutdown
    auto done = [this]()
    {
        m_preShutdownQueueFailed = false;
        m_trackingOffRequestedAt = QDateTime();
        return true;
    };

    // The status the mount module reports, MOUNT_ERROR if it can't be read
    auto mountStatus = [this]() -> ISD::Mount::Status
    {
        if (mountInterface().isNull())
            return ISD::Mount::MOUNT_ERROR;
        const QVariant status = mountInterface()->property("status");
        return status.isValid() ? static_cast<ISD::Mount::Status>(status.toInt()) : ISD::Mount::MOUNT_ERROR;
    };

    // Tracking off was sent: wait until the mount no longer reports tracking
    if (m_trackingOffRequestedAt.isValid())
    {
        const qint64 waitedS = m_trackingOffRequestedAt.secsTo(SchedulerModuleState::getLocalTime());
        const ISD::Mount::Status status = mountStatus();
        if (status != ISD::Mount::MOUNT_TRACKING)
        {
            qCInfo(KSTARS_EKOS_SCHEDULER) << "Mount status" << static_cast<int>(status) << waitedS << "s after switching tracking off.";
            appendLogText(i18n("The mount no longer reports tracking."));
            return done();
        }
        if (waitedS < TRACKING_OFF_TIMEOUT_S)
            return false;

        appendLogText(i18np("Warning: the mount still reports tracking after %1 second, it may keep tracking after the shutdown.",
                            "Warning: the mount still reports tracking after %1 seconds, it may keep tracking after the shutdown.",
                            TRACKING_OFF_TIMEOUT_S));
        return done();
    }

    if (mountInterface().isNull())
        return done();

    // Not through isMountParked(): it handles a D-Bus error as a connection loss and disconnects INDI
    const QVariant canPark = mountInterface()->property("canPark");
    const QVariant parkStatus = mountInterface()->property("parkStatus");
    const bool parked = canPark.toBool() && parkStatus.isValid() && parkStatus.toInt() == ISD::PARK_PARKED;
    if (parked || mountStatus() != ISD::Mount::MOUNT_TRACKING)
        return done();

    if (disconnectFollows)
        appendLogText(i18n("Warning: the mount is not parked, switching tracking off before disconnecting."));
    else
        appendLogText(i18n("Warning: the mount is not parked, switching tracking off."));

    // Only TELESCOPE_TRACK_STATE: no abort, slew or park. False if there is no mount or no tracking control.
    QDBusReply<bool> const reply = mountInterface()->call(QDBus::AutoDetect, "setTracking", false);
    if (reply.isValid() == false || reply.value() == false)
    {
        appendLogText(i18n("Warning: tracking can't be switched off, the mount may keep tracking after the shutdown."));
        return done();
    }

    m_trackingOffRequestedAt = SchedulerModuleState::getLocalTime();
    return false;
}

void SchedulerProcess::disconnectINDI()
{
    qCInfo(KSTARS_EKOS_SCHEDULER) << "Disconnecting INDI...";
    moduleState()->setIndiState(INDI_DISCONNECTING);
    ekosInterface()->call(QDBus::AutoDetect, "disconnectDevices");
}

void SchedulerProcess::stopEkos()
{
    qCInfo(KSTARS_EKOS_SCHEDULER) << "Stopping Ekos...";
    moduleState()->setEkosState(EKOS_STOPPING);
    moduleState()->resetEkosConnectFailureCount();
    ekosInterface()->call(QDBus::AutoDetect, "stop");
    moduleState()->setMountReady(false);
    moduleState()->setCaptureReady(false);
    moduleState()->setDomeReady(false);
    moduleState()->setCapReady(false);
}

bool SchedulerProcess::manageConnectionLoss()
{
    if (SCHEDULER_RUNNING != moduleState()->schedulerState())
        return false;

    // Don't manage loss if Ekos is actually down in the state machine
    switch (moduleState()->ekosState())
    {
        case EKOS_IDLE:
        case EKOS_STOPPING:
            return false;

        default:
            break;
    }

    // Don't manage loss if INDI is actually down in the state machine
    switch (moduleState()->indiState())
    {
        case INDI_IDLE:
        case INDI_DISCONNECTING:
            return false;

        default:
            break;
    }

    // If Ekos is assumed to be up, check its state
    //QDBusReply<int> const isEkosStarted = ekosInterface->call(QDBus::AutoDetect, "getEkosStartingStatus");
    if (moduleState()->ekosCommunicationStatus() == Ekos::Success)
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << QString("Ekos is currently connected, checking INDI before mitigating connection loss.");

        // If INDI is assumed to be up, check its state
        if (moduleState()->isINDIConnected())
        {
            // If both Ekos and INDI are assumed up, and are actually up, no mitigation needed, this is a DBus interface error
            qCDebug(KSTARS_EKOS_SCHEDULER) << QString("INDI is currently connected, no connection loss mitigation needed.");
            return false;
        }
    }

    // Stop actions of the current job
    stopCurrentJobAction();

    // Acknowledge INDI and Ekos disconnections
    disconnectINDI();
    stopEkos();

    // Let the Scheduler attempt to connect INDI again
    return true;

}

bool SchedulerProcess::checkStartupState()
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED)
        return false;

    const bool observatoryStarted = moduleState()->ekosCommunicationStatus() == Ekos::Success &&
                                    moduleState()->isINDIConnected();

    // STARTUP_COMPLETE only remains valid while the observatory is still up. If Ekos/INDI was
    // stopped outside the scheduler, re-enter the startup state machine from IDLE so pre-startup
    // tasks are executed again.
    if (moduleState()->startupState() == STARTUP_COMPLETE && !observatoryStarted)
        moduleState()->setStartupState(STARTUP_IDLE);

    switch (moduleState()->startupState())
    {
        case STARTUP_IDLE:
        {
            KSNotification::event(QLatin1String("ObservatoryStartup"), i18n("Observatory is in the startup process"),
                                  KSNotification::Scheduler);

            qCDebug(KSTARS_EKOS_SCHEDULER) << "Startup Idle. Starting startup process...";

            if (moduleState()->currentProfile() != i18n("Default"))
            {
                QList<QVariant> profile;
                profile.append(moduleState()->currentProfile());
                ekosInterface()->callWithArgumentList(QDBus::AutoDetect, "setProfile", profile);
            }

            // Phase 1: Execute pre-startup tasks (before Ekos/INDI start)
            if (Options::schedulerStartupEnabled() && m_queueManager && !moduleState()->preStartupScriptURL().isEmpty())
            {
                QString queueFile = moduleState()->preStartupScriptURL().toLocalFile();
                if (m_queueManager->loadQueue(queueFile))
                {
                    if (m_queueManager->count() > 0)
                    {
                        appendLogText(i18n("Executing pre-startup tasks from %1...", queueFile));
                        moduleState()->setStartupState(STARTUP_PRE_DEVICES_RUNNING);
                        m_queueExecutor->start();
                        return false;
                    }
                }
                else
                {
                    appendLogText(i18n("Failed to load pre-startup queue from %1", queueFile));
                    moduleState()->setStartupState(STARTUP_ERROR);
                    return false;
                }
            }
            // No pre-startup queue or empty, proceed directly to start Ekos/INDI
            appendLogText(i18n("No pre-startup tasks, pre-startup phase complete. Starting Ekos..."));
            moduleState()->setStartupState(STARTUP_PRE_DEVICES);
            return false;
        }

        case STARTUP_PRE_DEVICES_RUNNING:
            // Wait for pre-startup queue to complete (queueExecutionCompleted signal will transition to STARTUP_PRE_DEVICES)
            return false;

        case STARTUP_PRE_DEVICES:
            // Pre-device tasks complete (or skipped), now allow Ekos/INDI startup to proceed
            // Return true to let checkEkosState() and checkINDIState() take over
            return true;

        case STARTUP_POST_DEVICES:
        {
            // Phase 2: Execute post-startup tasks (after INDI devices ready)
            if (Options::schedulerStartupEnabled() && m_queueManager && !moduleState()->postStartupScriptURL().isEmpty())
            {
                QString queueFile = moduleState()->postStartupScriptURL().toLocalFile();
                if (m_queueManager->loadQueue(queueFile))
                {
                    if (m_queueManager->count() > 0)
                    {
                        appendLogText(i18n("Executing post-startup tasks from %1...", queueFile));
                        moduleState()->setStartupState(STARTUP_POST_DEVICES_RUNNING);
                        m_queueExecutor->start();
                        return false;
                    }
                }
                else
                {
                    appendLogText(i18n("Failed to load post-startup tasks from %1", queueFile));
                    moduleState()->setStartupState(STARTUP_ERROR);
                    return false;
                }
            }
            // No post-startup queue or empty, proceed to complete
            appendLogText(i18n("No post-startup tasks, startup complete."));
            moduleState()->setStartupState(STARTUP_COMPLETE);
            return true;
        }

        case STARTUP_POST_DEVICES_RUNNING:
            // Waiting for post-startup queue execution to complete via signals
            return false;

        case STARTUP_COMPLETE:
            return true;

        case STARTUP_ERROR:
            showStartupQueueFailurePopup();
            stop();
            return true;
    }

    return false;
}

bool SchedulerProcess::checkShutdownState()
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED)
        return false;

    const bool observatoryStarted = moduleState()->ekosCommunicationStatus() == Ekos::Success ||
                                    moduleState()->isINDIConnected() ||
                                    moduleState()->ekosState() != EKOS_IDLE ||
                                    moduleState()->indiState() != INDI_IDLE;

    // SHUTDOWN_COMPLETE only remains valid while the observatory is still down. If Ekos or INDI
    // is running again, re-enter shutdown from IDLE so the pre-shutdown queue runs against the
    // live setup before any disconnect/stop steps.
    if (moduleState()->shutdownState() == SHUTDOWN_COMPLETE && observatoryStarted)
        moduleState()->setShutdownState(SHUTDOWN_IDLE);

    switch (moduleState()->shutdownState())
    {
        case SHUTDOWN_IDLE:
        {
            // Don't start the shutdown while a meridian flip or slew is pending: the pre-shutdown tasks would
            // try to park the mount, and the driver refuses a park while slewing. Check again every iteration.
            if (observatoryStarted)
            {
                // The same while other tasks still run, e.g. the startup tasks when a safety alert arrives: the
                // tasks of the shutdown would be added to that queue and run in the wrong state, or not at all.
                const bool waited = m_mountMotionWaitStart.isValid() || m_shutdownWaitsForQueue;
                if (!waitForRunningQueue() || !waitForMountMotion())
                {
                    moduleState()->setupNextIteration(RUN_SHUTDOWN);
                    return false;
                }
                // The wait replaced the iteration the caller had set up. Restore it: a preemptive or weather
                // shutdown sleeps until its wakeup time, the shutdown at the end of the schedule continues with
                // the scheduler iteration.
                if (waited)
                {
                    if (moduleState()->preemptiveShutdown())
                    {
                        const QDateTime now = SchedulerModuleState::getLocalTime();
                        const qint64 secs = std::max<qint64>(0, now.secsTo(moduleState()->preemptiveShutdownWakeupTime()));
                        const double scale = KStarsData::Instance()->clock()->scale();
                        moduleState()->setupNextIteration(RUN_WAKEUP, std::lround(((secs + 1) * 1000) / scale));
                    }
                    else
                        moduleState()->setupNextIteration(RUN_SCHEDULER);
                }
            }

            // A new shutdown starts, forget a failure of an earlier one
            m_lastShutdownQueueError.clear();
            m_preShutdownQueueFailed = false;
            m_trackingOffRequestedAt = QDateTime();

            KSNotification::event(QLatin1String("ObservatoryShutdown"), i18n("Observatory is in the shutdown process"),
                                  KSNotification::Scheduler);

            qCDebug(KSTARS_EKOS_SCHEDULER) << "Shutdown Idle. Starting shutdown process...";

            // If the observatory was never started (Ekos/INDI not running), there is nothing
            // to shut down: no pre-shutdown tasks to execute, no mount/dome to park, and no
            // Ekos/INDI processes to stop.  Go straight to SHUTDOWN_COMPLETE.
            // Do NOT set STARTUP_POST_DEVICES here: the observatory was never started, so
            // when conditions improve the full startup sequence (including launching Ekos)
            // must run.  Leaving startupState at STARTUP_IDLE achieves exactly that.
            if (!observatoryStarted)
            {
                appendLogText(i18n("Observatory was not started, skipping shutdown procedure."));
                moduleState()->setShutdownState(SHUTDOWN_COMPLETE);
                return true;
            }

            // Phase 1: Execute pre-shutdown tasks (before Ekos/INDI stop)
            if (Options::schedulerShutdownEnabled() && m_queueManager && !moduleState()->preShutdownScriptURL().isEmpty())
            {
                QString queueFile = moduleState()->preShutdownScriptURL().toLocalFile();
                if (loadShutdownQueue(queueFile, true))
                {
                    if (m_queueManager->count() > 0)
                    {
                        appendLogText(i18n("Executing pre-shutdown tasks from %1...", queueFile));
                        moduleState()->setShutdownState(SHUTDOWN_PRE_QUEUE_RUNNING);
                        m_queueExecutor->start();
                        return false;
                    }
                }
                else
                {
                    moduleState()->setShutdownState(SHUTDOWN_ERROR);
                    // A weather shutdown sleeps until the grace period ends: report the failure now
                    moduleState()->setupNextIteration(RUN_SHUTDOWN);
                    return false;
                }
            }
            // No pre-shutdown queue configured, or the queue file loaded with zero tasks.
            //
            // For a weather soft-shutdown (grace period active), Ekos/INDI are intentionally
            // kept running, so the "shutdown" is immediately complete from the scheduler's
            // perspective.  Set SHUTDOWN_COMPLETE + STARTUP_POST_DEVICES (the recovery
            // signal) here, mirroring what queueExecutionCompleted() does when a pre-shutdown
            // queue finishes with weatherGracePeriodActive == true.
            //
            // Without this branch the code would advance to SHUTDOWN_STOPPING_EKOS, which
            // requires a subsequent scheduler iteration to call completeShutdown().  In unit
            // tests the iteration timer is not running during QTest::qWait(), so
            // completeShutdown() is never reached and shutdownState stays at
            // SHUTDOWN_STOPPING_EKOS indefinitely.
            if (moduleState()->weatherGracePeriodActive())
            {
                appendLogText(i18n("No pre-shutdown tasks during weather grace period; soft shutdown complete."));
                moduleState()->setShutdownState(SHUTDOWN_COMPLETE);
                moduleState()->setStartupState(STARTUP_POST_DEVICES);
                return true;
            }

            // Normal (non-grace-period) shutdown: advance to SHUTDOWN_STOPPING_EKOS
            // and switch the scheduler timer to RUN_SHUTDOWN so completeShutdown() is called
            // on the very next iteration. Without this, SHUTDOWN_IDLE would be re-entered
            // forever because the caller (checkStatus / RUN_SCHEDULER) never drives the
            // state machine past IDLE when the return value is just ignored.
            appendLogText(i18n("No pre-shutdown tasks, proceeding to stop Ekos/INDI."));
            moduleState()->setShutdownState(SHUTDOWN_STOPPING_EKOS);
            moduleState()->setupNextIteration(RUN_SHUTDOWN);
            return true;
        }

        case SHUTDOWN_PRE_QUEUE_RUNNING:
            // Waiting for pre-shutdown queue execution to complete via signals
            return false;

        case SHUTDOWN_STOPPING_EKOS:
            // Pre-shutdown tasks complete, now stop Ekos/INDI and execute post-shutdown tasks
            // This is handled by completeShutdown()
            return completeShutdown();

        case SHUTDOWN_POST_QUEUE_RUNNING:
            // Waiting for post-shutdown queue execution to complete via signals
            return false;

        case SHUTDOWN_COMPLETE:
            return true;

        case SHUTDOWN_ERROR:
            // The shutdown ends here and INDI stays connected: the tracking safety net first (see completeShutdown())
            if (switchTrackingOffIfUnparked(false) == false)
            {
                moduleState()->setupNextIteration(RUN_SHUTDOWN);
                return false;
            }
            reportShutdownQueueFailure();
            stop();
            return true;
    }

    return false;
}

bool SchedulerProcess::mountMotionPending(QString &reason)
{
    if (mountInterface().isNull())
        return false;

    // An invalid value (e.g. a mount module without this property) leaves only the slew check
    const QVariant flipStatus = mountInterface()->property("meridianFlipStatus");
    if (flipStatus.isValid())
    {
        switch (static_cast<MeridianFlipState::MeridianFlipMountState>(flipStatus.toInt()))
        {
            case MeridianFlipState::MOUNT_FLIP_PLANNED:
            case MeridianFlipState::MOUNT_FLIP_WAITING:
            case MeridianFlipState::MOUNT_FLIP_ACCEPTED:
            case MeridianFlipState::MOUNT_FLIP_RUNNING:
                reason = i18n("Waiting for the meridian flip to finish before parking the mount...");
                return true;
            default:
                break;
        }
    }

    const QVariant status = mountInterface()->property("status");
    if (status.isValid())
    {
        switch (static_cast<ISD::Mount::Status>(status.toInt()))
        {
            case ISD::Mount::MOUNT_SLEWING:
            case ISD::Mount::MOUNT_MOVING:
                reason = i18n("Waiting for the mount to stop slewing before parking...");
                return true;
            default:
                break;
        }
    }

    return false;
}

bool SchedulerProcess::waitForRunningQueue()
{
    if (m_queueExecutor == nullptr || m_queueExecutor->isRunning() == false)
    {
        m_shutdownWaitsForQueue = false;
        return true;
    }

    if (m_shutdownWaitsForQueue == false)
    {
        m_shutdownWaitsForQueue = true;
        appendLogText(i18n("Waiting for the running tasks to finish before the shutdown starts."));
    }
    return false;
}

bool SchedulerProcess::waitForMountMotion()
{
    QString reason;
    if (mountMotionPending(reason) == false)
    {
        if (m_mountMotionWaitStart.isValid())
            qCInfo(KSTARS_EKOS_SCHEDULER) << "Mount motion finished after"
                                          << m_mountMotionWaitStart.secsTo(SchedulerModuleState::getLocalTime()) << "s.";
        m_mountMotionWaitStart = QDateTime();
        return true;
    }

    const QDateTime now = SchedulerModuleState::getLocalTime();
    const int timeout = mountMotionWaitTimeout();
    if (m_mountMotionWaitStart.isValid() == false)
    {
        m_mountMotionWaitStart = now;
        appendLogText(reason);
        // The shorter limit of a weather shutdown, which also delays closing the dome
        if (timeout != MOUNT_MOTION_WAIT_TIMEOUT_S)
            appendLogText(i18np("Safety alert: waiting at most %1 minute for the mount, then continuing the shutdown.",
                                "Safety alert: waiting at most %1 minutes for the mount, then continuing the shutdown.",
                                timeout / 60));
        return false;
    }

    if (m_mountMotionWaitStart.secsTo(now) >= timeout)
    {
        appendLogText(i18np("Warning: the mount is still busy after %1 minute, continuing.",
                            "Warning: the mount is still busy after %1 minutes, continuing.",
                            timeout / 60));
        // Both callers go on with the shutdown or park in this call, so a later one waits again
        m_mountMotionWaitStart = QDateTime();
        return true;
    }

    return false;
}

int SchedulerProcess::mountMotionWaitTimeout() const
{
    // A weather alert started the soft shutdown (grace period), or its grace period expired and the full shutdown
    // follows (monitoring). Waiting the full time there would also delay closing the dome.
    if (moduleState()->weatherGracePeriodActive() || moduleState()->weatherShutdownMonitoring())
        return WEATHER_MOUNT_MOTION_WAIT_TIMEOUT_S;

    return MOUNT_MOTION_WAIT_TIMEOUT_S;
}

bool SchedulerProcess::checkParkWaitState()
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED)
        return false;

    // Parking/unparking is now handled by the queue manager.
    // This function now only checks for error states.
    switch (moduleState()->parkWaitState())
    {
        case PARKWAIT_IDLE:
            return true;

        case PARKWAIT_ERROR:
            appendLogText(i18n("Park/unpark procedure failed, aborting..."));
            stop();
            return true;

        default:
            // Should not reach here with the simplified enum
            return true;
    }
}

void SchedulerProcess::setPaused()
{
    moduleState()->setupNextIteration(RUN_NOTHING);
    appendLogText(i18n("Scheduler paused."));
    Q_EMIT schedulerPaused();
}

void SchedulerProcess::resetJobs()
{
    // Reset ALL scheduler jobs to IDLE and force-reset their completed count - no effect when progress is kept
    for (SchedulerJob * job : moduleState()->jobs())
    {
        job->reset();
        job->setCompletedCount(0);
    }

    // Unconditionally update the capture storage
    updateCompletedJobsCount(true);
}

void SchedulerProcess::selectActiveJob(const QList<SchedulerJob *> &jobs)
{
    auto finished_or_aborted = [](SchedulerJob const * const job)
    {
        SchedulerJobStatus const s = job->getState();
        return SCHEDJOB_ERROR <= s || SCHEDJOB_ABORTED == s;
    };

    /* This predicate matches jobs that are neither scheduled to run nor aborted */
    auto neither_scheduled_nor_aborted = [](SchedulerJob const * const job)
    {
        SchedulerJobStatus const s = job->getState();
        return SCHEDJOB_SCHEDULED != s && SCHEDJOB_ABORTED != s;
    };

    /* If there are no jobs left to run in the filtered list, stop evaluation */
    ErrorHandlingStrategy strategy = static_cast<ErrorHandlingStrategy>(Options::errorHandlingStrategy());
    qCDebug(KSTARS_EKOS_SCHEDULER) << "selectActiveJob: Evaluating jobs. Total jobs:" << jobs.count();
    for (const auto &job : jobs)
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "  Job:" << job->getName() << "State:" << SchedulerJob::jobStatusString(
                                           job->getState()) << "Stage:" << SchedulerJob::jobStageString(job->getStage());
    }

    if (jobs.isEmpty() || std::all_of(jobs.begin(), jobs.end(), neither_scheduled_nor_aborted))
    {
        appendLogText(i18n("No jobs left in the scheduler queue after evaluating."));
        moduleState()->setActiveJob(nullptr);
        qCDebug(KSTARS_EKOS_SCHEDULER) <<
        "selectActiveJob: No jobs left or all are neither scheduled nor aborted. Setting active job to nullptr.";
        return;
    }
    /* If there are only aborted jobs that can run, reschedule those and let Scheduler restart one loop */
    else if (std::all_of(jobs.begin(), jobs.end(), finished_or_aborted) &&
             strategy != ERROR_DONT_RESTART)
    {
        appendLogText(i18n("Only aborted jobs left in the scheduler queue after evaluating, rescheduling those."));
        std::for_each(jobs.begin(), jobs.end(), [](SchedulerJob * job)
        {
            if (SCHEDJOB_ABORTED == job->getState())
                job->setState(SCHEDJOB_EVALUATION);
        });

        return;
    }

    // GreedyScheduler::scheduleJobs() must be called first.
    SchedulerJob *scheduledJob = getGreedyScheduler()->getScheduledJob();
    if (!scheduledJob)
    {
        appendLogText(i18n("No jobs scheduled."));
        moduleState()->setActiveJob(nullptr);
        qCDebug(KSTARS_EKOS_SCHEDULER) <<
        "selectActiveJob: GreedyScheduler returned no scheduled job. Setting active job to nullptr.";
        return;
    }
    qCDebug(KSTARS_EKOS_SCHEDULER) << "selectActiveJob: Scheduled job:" << scheduledJob->getName() << "State:" <<
                                   SchedulerJob::jobStatusString(scheduledJob->getState()) << "Stage:" << SchedulerJob::jobStageString(
                                       scheduledJob->getStage());

    if (activeJob() != nullptr && scheduledJob != activeJob())
    {
        // Changing lead, therefore abort all follower jobs that are still running
        for (auto job : m_activeJobs.values())
            if (!job->isLead() && job->getState() == SCHEDJOB_BUSY)
                stopCapturing(job->getOpticalTrain(), false);

        // clear the mapping camera name --> scheduler job
        m_activeJobs.clear();
    }
    moduleState()->setActiveJob(scheduledJob);

}

void SchedulerProcess::startJobEvaluation()
{
    // Reset all jobs
    // other states too?
    if (SCHEDULER_RUNNING != moduleState()->schedulerState())
        resetJobs();

    // reset the iterations counter
    moduleState()->resetSequenceExecutionCounter();

    // And evaluate all pending jobs per the conditions set in each
    evaluateJobs(true);
}

void SchedulerProcess::evaluateJobs(bool evaluateOnly)
{
    qCDebug(KSTARS_EKOS_SCHEDULER) << "evaluateJobs: Starting evaluation. evaluateOnly:" << evaluateOnly;
    for (auto job : moduleState()->jobs())
        job->clearCache();

    /* Don't evaluate if list is empty */
    if (moduleState()->jobs().isEmpty())
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "evaluateJobs: Job list is empty. Skipping evaluation.";
        return;
    }
    /* Start by refreshing the number of captures already present - unneeded if not remembering job progress */
    if (Options::rememberJobProgress())
        updateCompletedJobsCount();

    moduleState()->calculateDawnDusk();

    qCDebug(KSTARS_EKOS_SCHEDULER) << "evaluateJobs: Before scheduling jobs with GreedyScheduler.";
    for (const auto &job : moduleState()->jobs())
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "  Job:" << job->getName() << "State:" << SchedulerJob::jobStatusString(
                                           job->getState()) << "Stage:" << SchedulerJob::jobStageString(job->getStage());
    }

    // An evaluation without selecting a new job only updates the plan, so the jobs that are running stay busy.
    // scheduleJobs() resets the state of every job it evaluates.
    QList<SchedulerJob *> busyJobs;
    if (evaluateOnly && (moduleState()->schedulerState() == SCHEDULER_RUNNING
                         || moduleState()->schedulerState() == SCHEDULER_PAUSED))
        for (auto job : moduleState()->jobs())
            if (job->getState() == SCHEDJOB_BUSY)
                busyJobs.append(job);

    getGreedyScheduler()->scheduleJobs(moduleState()->jobs(), SchedulerModuleState::getLocalTime(),
                                       moduleState()->capturedFramesCount(), this);

    // Leave the jobs alone that turned out to be complete or invalid
    for (auto job : busyJobs)
        if (job->getState() == SCHEDJOB_EVALUATION || job->getState() == SCHEDJOB_SCHEDULED)
            job->setState(SCHEDJOB_BUSY);

    qCDebug(KSTARS_EKOS_SCHEDULER) << "evaluateJobs: After scheduling jobs with GreedyScheduler.";
    for (const auto &job : moduleState()->jobs())
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "  Job:" << job->getName() << "State:" << SchedulerJob::jobStatusString(
                                           job->getState()) << "Stage:" << SchedulerJob::jobStageString(job->getStage());
    }

    // schedule or job states might have been changed, update the table

    if (!evaluateOnly && moduleState()->schedulerState() == SCHEDULER_RUNNING)
    {
        // At this step, we finished evaluating jobs.
        // We select the first job that has to be run, per schedule.
        qCDebug(KSTARS_EKOS_SCHEDULER) << "evaluateJobs: Scheduler is running and not evaluateOnly. Selecting active job.";
        selectActiveJob(moduleState()->jobs());
    }
    else
    {
        qCInfo(KSTARS_EKOS_SCHEDULER) << "Ekos finished evaluating jobs, no job selection required.";
        qCDebug(KSTARS_EKOS_SCHEDULER) << "evaluateJobs: evaluateOnly is" << evaluateOnly << "or scheduler is not running.";
    }

    Q_EMIT jobsUpdated(moduleState()->getJSONJobs());
    qCDebug(KSTARS_EKOS_SCHEDULER) << "evaluateJobs: Finished evaluation.";
}

bool SchedulerProcess::checkStatus()
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED)
    {
        if (activeJob() == nullptr)
        {
            setPaused();
            return false;
        }
        switch (activeJob()->getState())
        {
            case  SCHEDJOB_BUSY:
                // do nothing
                break;
            case  SCHEDJOB_COMPLETE:
                // start finding next job before pausing
                break;
            default:
                // in all other cases pause
                setPaused();
                break;
        }
    }

    // #1 If no current job selected, let's check if we need to shutdown or evaluate jobs
    if (activeJob() == nullptr)
    {
        // #2.1 If shutdown is already complete or in error, we need to stop
        if (moduleState()->shutdownState() == SHUTDOWN_COMPLETE
                || moduleState()->shutdownState() == SHUTDOWN_ERROR)
        {
            return completeShutdown();
        }

        // #2.2  Check if shutdown is in progress
        if (moduleState()->shutdownState() > SHUTDOWN_IDLE)
        {
            // If Ekos is not done stopping, try again later
            if (moduleState()->ekosState() == EKOS_STOPPING && checkEkosState() == false)
                return false;

            checkShutdownState();
            return false;
        }

        // #2.3 Check if park wait procedure is in progress
        if (checkParkWaitState() == false)
            return false;

        // #2.4 If not in shutdown state, evaluate the jobs
        evaluateJobs(false);

        // If we're in weather shutdown monitoring mode and a job is still waiting to run, keep sleeping
        // (weather status change will wake us). If no job is left, stop monitoring and shut down below,
        // whatever the weather: the observatory must not stay in its soft-shutdown state indefinitely.
        if (moduleState()->weatherShutdownMonitoring() && activeJob() == nullptr)
        {
            appendLogText(i18n("No jobs left to run while waiting for safety to improve."));
            moduleState()->setWeatherShutdownMonitoring(false);
        }
        else if (moduleState()->weatherShutdownMonitoring())
        {
            // Use a minimum 5-minute safety-net interval when grace period is 0 (indefinite wait).
            // Primary recovery is event-driven via setWeatherStatus() which triggers RUN_WAKEUP in 10ms.
            const int monitoringInterval = Options::schedulerWeatherGracePeriod() > 0
                                           ? static_cast<int>(Options::schedulerWeatherGracePeriod() * 60000)
                                           : 5 * 60 * 1000;
            moduleState()->setupNextIteration(RUN_WAKEUP, monitoringInterval);
            Q_EMIT schedulerSleeping(false, true);
            moduleState()->setActiveJob(nullptr);
            return false;
        }

        // #2.5 check if all jobs have completed and repeat is set
        if (nullptr == activeJob() && moduleState()->checkRepeatSequence())
        {
            // Reset all jobs
            resetJobs();
            // Re-evaluate all jobs to check whether there is at least one that might be executed
            evaluateJobs(false);
            // if there is an executable job, restart;
            if (activeJob())
            {
                moduleState()->increaseSequenceExecutionCounter();
                appendLogText(i18n("Starting job sequence iteration #%1", moduleState()->sequenceExecutionCounter()));
                return true;
            }
        }

        // #2.6 If there is no current job after evaluation, shutdown or stop
        if (nullptr == activeJob())
        {
            // Only execute shutdown procedures if the observatory has actually been started.
            // STARTUP_POST_DEVICES here means a weather soft-shutdown: Ekos/INDI are still running.
            if (moduleState()->startupState() == STARTUP_COMPLETE ||
                    moduleState()->startupState() == STARTUP_POST_DEVICES)
            {
                checkShutdownState();
            }
            else
            {
                // Observatory was never started and there are no jobs, stop the scheduler
                appendLogText(i18n("No executable jobs found. Stopping scheduler."));
                stop();
            }
            return false;
        }
    }
    // JM 2018-12-07: Check if we need to sleep
    else if (shouldSchedulerSleep(activeJob()) == false)
    {
        // #3 Check if startup procedure has failed.
        if (moduleState()->startupState() == STARTUP_ERROR)
        {
            // Stop Scheduler
            stop();
            return true;
        }

        // #4 Check if startup procedure is complete
        if (checkStartupState() == false)
            return false;

        // #5 Check if Ekos is started
        if (checkEkosState() == false)
            return false;

        // #6 Check if INDI devices are connected.
        if (checkINDIState() == false)
            return false;

        // #6.1 Check if park wait procedure is in progress - in the case we're waiting for a distant job
        if (checkParkWaitState() == false)
            return false;

        // #8 Check it it already completed (should only happen starting a paused job)
        //    Find the next job in this case, otherwise execute the current one
        if (activeJob() && activeJob()->getState() == SCHEDJOB_COMPLETE)
            findNextJob();

        // N.B. We explicitly do not check for return result here because regardless of execution result
        // we do not have any pending tasks further down.
        executeJob(activeJob());
        Q_EMIT updateJobTable();
    }

    return true;
}

void SchedulerProcess::getNextAction()
{
    qCDebug(KSTARS_EKOS_SCHEDULER) << "Get next action...";

    switch (activeJob()->getStage())
    {
        case SCHEDSTAGE_IDLE:
            if (activeJob()->getLightFramesRequired())
            {
                if (activeJob()->getStepPipeline() & SchedulerJob::USE_TRACK)
                    startSlew();
                else if (activeJob()->getStepPipeline() & SchedulerJob::USE_FOCUS && moduleState()->autofocusCompleted() == false)
                {
                    qCDebug(KSTARS_EKOS_SCHEDULER) << "startFocusing on 3485";
                    startFocusing();
                }
                else if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN)
                    startAstrometry();
                else if (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE)
                    if (getGuidingStatus() == GUIDE_GUIDING)
                    {
                        appendLogText(i18n("Guiding already running, directly start capturing."));
                        startCapture();
                    }
                    else
                        startGuiding();
                else
                    startCapture();
            }
            else
            {
                if (activeJob()->getStepPipeline())
                    appendLogText(
                        i18n("Job '%1' is proceeding directly to capture stage because only calibration frames are pending.",
                             activeJob()->getName()));
                startCapture();
            }

            break;

        case SCHEDSTAGE_SLEW_COMPLETE:
            if (activeJob()->getStepPipeline() & SchedulerJob::USE_FOCUS && moduleState()->autofocusCompleted() == false)
            {
                qCDebug(KSTARS_EKOS_SCHEDULER) << "startFocusing on 3514";
                startFocusing();
            }
            else if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN)
                startAstrometry();
            else if (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE)
                startGuiding();
            else
                startCapture();
            break;

        case SCHEDSTAGE_FOCUS_COMPLETE:
            if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN)
                startAstrometry();
            else if (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE)
                startGuiding();
            else
                startCapture();
            break;

        case SCHEDSTAGE_ALIGN_COMPLETE:
            moduleState()->updateJobStage(SCHEDSTAGE_RESLEWING);
            break;

        case SCHEDSTAGE_RESLEWING_COMPLETE:
            // If we have in-sequence-focus in the sequence file then we perform post alignment focusing so that the focus
            // frame is ready for the capture module in-sequence-focus procedure.
            if ((activeJob()->getStepPipeline() & SchedulerJob::USE_FOCUS) && activeJob()->getInSequenceFocus())
                // Post alignment re-focusing
            {
                qCDebug(KSTARS_EKOS_SCHEDULER) << "startFocusing on 3544";
                startFocusing();
            }
            else if (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE)
                startGuiding();
            else
                startCapture();
            break;

        case SCHEDSTAGE_POSTALIGN_FOCUSING_COMPLETE:
            if (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE)
                startGuiding();
            else
                startCapture();
            break;

        case SCHEDSTAGE_GUIDING_COMPLETE:
            startCapture();
            break;

        default:
            break;
    }
}

void SchedulerProcess::iterate()
{
    const int msSleep = runSchedulerIteration();
    if (msSleep < 0)
        return;

    auto &iterationTimer = moduleState()->iterationTimer();
    auto &tickleTimer = moduleState()->tickleTimer();

    connect(&iterationTimer, &QTimer::timeout, this, &SchedulerProcess::iterate, Qt::UniqueConnection);

    // Update the scheduler's altitude graph every hour, if the scheduler will be sleeping.
    constexpr int oneHour = 1000 * 3600;
    tickleTimer.stop();
    tickleTimer.disconnect();
    if (msSleep > oneHour)
    {
        connect(&tickleTimer, &QTimer::timeout, this, [this, oneHour]()
        {
            if (moduleState() && moduleState()->currentlySleeping())
            {
                moduleState()->tickleTimer().start(oneHour);
                Q_EMIT updateJobTable(nullptr);
            }
        });
        tickleTimer.setSingleShot(true);
        tickleTimer.start(oneHour);
    }
    iterationTimer.setSingleShot(true);
    iterationTimer.start(msSleep);

}

int SchedulerProcess::runSchedulerIteration()
{
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (moduleState()->startMSecs() == 0)
        moduleState()->setStartMSecs(now);

    //    printStates(QString("\nrunScheduler Iteration %1 @ %2")
    //                .arg(moduleState()->increaseSchedulerIteration())
    //                .arg((now - moduleState()->startMSecs()) / 1000.0, 1, 'f', 3));

    SchedulerTimerState keepTimerState = moduleState()->timerState();

    // TODO: At some point we should require that timerState and timerInterval
    // be explicitly set in all iterations. Not there yet, would require too much
    // refactoring of the scheduler. When we get there, we'd execute the following here:
    // timerState = RUN_NOTHING;    // don't like this comment, it should always set a state and interval!
    // timerInterval = -1;
    moduleState()->setIterationSetup(false);
    switch (keepTimerState)
    {
        case RUN_WAKEUP:
            changeSleepLabel("", false);
            wakeUpScheduler();
            break;
        case RUN_SCHEDULER:
            checkStatus();
            break;
        case RUN_JOBCHECK:
            checkJobStage();
            break;
        case RUN_SHUTDOWN:
            checkShutdownState();
            break;
        case RUN_NOTHING:
            moduleState()->setTimerInterval(-1);
            break;
    }
    if (!moduleState()->iterationSetup())
    {
        // See the above TODO.
        // Since iterations aren't yet always set up, we repeat the current
        // iteration type if one wasn't set up in the current iteration.
        // qCDebug(KSTARS_EKOS_SCHEDULER) << "Scheduler iteration never set up.";
        moduleState()->setTimerInterval(moduleState()->updatePeriodMs());
    }
    //    printStates(QString("End iteration, sleep %1: ").arg(moduleState()->timerInterval()));
    return moduleState()->timerInterval();
}

void SchedulerProcess::checkJobStage()
{
    // The job may be gone, e.g. when the list was cleared. Look for the next one instead of checking for ever.
    if (!activeJob())
    {
        qCWarning(KSTARS_EKOS_SCHEDULER) << "No active job to check, evaluating the jobs again.";
        moduleState()->setupNextIteration(RUN_SCHEDULER);
        return;
    }

    if (checkJobStageCounter == 0)
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Checking job stage for" << activeJob()->getName() << "startup" <<
                                       activeJob()->getStartupCondition() << activeJob()->getStartupTime().toString() << "state" << activeJob()->getState();
        if (checkJobStageCounter++ == 30)
            checkJobStageCounter = 0;
    }

    Q_EMIT syncGreedyParams();
    if (!getGreedyScheduler()->checkJob(moduleState()->leadJobs(), SchedulerModuleState::getLocalTime(), activeJob()))
    {
        activeJob()->setState(SCHEDJOB_IDLE);
        stopCurrentJobAction();
        findNextJob();
        return;
    }
    checkJobStageEpilogue();
}

void SchedulerProcess::checkJobStageEpilogue()
{
    if (!activeJob())
        return;

    // Do not process if we are in soft shutdown mode
    if (moduleState()->weatherGracePeriodActive())
        return;

    // #5 Check system status to improve robustness
    // This handles external events such as disconnections or end-user manipulating INDI panel
    if (!checkStatus())
        return;

    // checkStatus() may have just started a weather soft-shutdown, which releases the job:
    // do not go on to start the next job step.
    if (!activeJob() || moduleState()->weatherGracePeriodActive())
        return;

    // #5b Check the guiding timer, and possibly restart guiding.
    processGuidingTimer();

    // #6 Check each stage is processing properly
    // FIXME: Vanishing property should trigger a call to its event callback
    if (!activeJob()) return;
    switch (activeJob()->getStage())
    {
        case SCHEDSTAGE_IDLE:
            // Job is just starting.
            Q_EMIT jobStarted(activeJob()->getName());
            getNextAction();
            break;

        case SCHEDSTAGE_ALIGNING:
            // Let's make sure align module does not become unresponsive
            if (moduleState()->getCurrentOperationMsec() > static_cast<int>(ALIGN_INACTIVITY_TIMEOUT))
            {
                QVariant const status = alignInterface()->property("status");
                Ekos::AlignState alignStatus = static_cast<Ekos::AlignState>(status.toInt());

                if (alignStatus == Ekos::ALIGN_IDLE)
                {
                    if (moduleState()->increaseAlignFailureCount())
                    {
                        qCDebug(KSTARS_EKOS_SCHEDULER) << "Align module timed out. Restarting request...";
                        startAstrometry();
                    }
                    else
                    {
                        appendLogText(i18n("Warning: job '%1' alignment procedure failed, marking aborted.", activeJob()->getName()));
                        activeJob()->setState(SCHEDJOB_ABORTED);
                        findNextJob();
                    }
                }
                else
                    moduleState()->startCurrentOperationTimer();
            }
            break;

        case SCHEDSTAGE_CAPTURING:
            // Let's make sure capture module does not become unresponsive
            if (moduleState()->getCurrentOperationMsec() > static_cast<int>(CAPTURE_INACTIVITY_TIMEOUT))
            {
                QVariant const status = captureInterface()->property("status");
                Ekos::CaptureState captureStatus = static_cast<Ekos::CaptureState>(status.toInt());

                if (captureStatus == Ekos::CAPTURE_IDLE)
                {
                    if (moduleState()->increaseCaptureFailureCount())
                    {
                        qCDebug(KSTARS_EKOS_SCHEDULER) << "capture module timed out. Restarting request...";
                        startCapture();
                    }
                    else
                    {
                        appendLogText(i18n("Warning: job '%1' capture procedure failed, marking aborted.", activeJob()->getName()));
                        activeJob()->setState(SCHEDJOB_ABORTED);
                        findNextJob();
                    }
                }
                else moduleState()->startCurrentOperationTimer();
            }
            break;

        case SCHEDSTAGE_FOCUSING:
            // Let's make sure focus module does not become unresponsive
            if (moduleState()->getCurrentOperationMsec() > static_cast<int>(FOCUS_INACTIVITY_TIMEOUT))
            {
                bool success = true;
                for (auto trainname : m_activeJobs.keys())
                {
                    QList<QVariant> dbusargs;
                    dbusargs.append(trainname);
                    QDBusReply<Ekos::FocusState> statusReply = focusInterface()->callWithArgumentList(QDBus::AutoDetect, "status", dbusargs);
                    if (statusReply.error().type() != QDBusError::NoError)
                    {
                        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: job '%1' status request received DBUS error: %2").arg(
                                                              m_activeJobs[trainname]->getName(), QDBusError::errorString(statusReply.error().type()));
                        success = false;
                    }
                    if (success == false && !manageConnectionLoss())
                    {
                        activeJob()->setState(SCHEDJOB_ERROR);
                        findNextJob();
                        return;
                    }
                    Ekos::FocusState focusStatus = statusReply.value();
                    if (focusStatus == Ekos::FOCUS_IDLE || focusStatus == Ekos::FOCUS_WAITING)
                    {
                        if (moduleState()->increaseFocusFailureCount(trainname))
                        {
                            qCDebug(KSTARS_EKOS_SCHEDULER) << "Focus module timed out. Restarting request...";
                            startFocusing(m_activeJobs[trainname]);
                        }
                        else
                            success = false;
                    }
                }

                if (success == false)
                {
                    appendLogText(i18n("Warning: job '%1' focusing procedure failed, marking aborted.", activeJob()->getName()));
                    activeJob()->setState(SCHEDJOB_ABORTED);
                    findNextJob();
                }
            }
            else moduleState()->startCurrentOperationTimer();
            break;

        case SCHEDSTAGE_GUIDING:
            // Safety net: if the total time spent in the guiding stage exceeds the
            // capture operations timeout, abort the job and move on. This catches infinite
            // retry loops where PHD2 calibration timeouts + transient GUIDE_GUIDING states
            // keep resetting the failure counter, preventing the normal MAX_FAILURE_ATTEMPTS
            // mechanism from working.
            if (moduleState()->guidingStageTotalMsec() > static_cast<qint64>(Options::captureOperationsTimeout()) * 1000)
            {
                appendLogText(i18n("Warning: job '%1' guiding stage exceeded operations timeout (%2 seconds), marking aborted.",
                                   activeJob()->getName(), Options::captureOperationsTimeout()));
                stopGuiding();
                activeJob()->setState(SCHEDJOB_ERROR);
                findNextJob();
                break;
            }
            // Let's make sure guide module does not become unresponsive
            if (moduleState()->getCurrentOperationMsec() > GUIDE_INACTIVITY_TIMEOUT)
            {
                GuideState guideStatus = getGuidingStatus();

                if (guideStatus == Ekos::GUIDE_IDLE || guideStatus == Ekos::GUIDE_CONNECTED || guideStatus == Ekos::GUIDE_DISCONNECTED)
                {
                    if (moduleState()->increaseGuideFailureCount())
                    {
                        qCDebug(KSTARS_EKOS_SCHEDULER) << "guide module timed out. Restarting request...";
                        startGuiding();
                    }
                    else
                    {
                        appendLogText(i18n("Warning: job '%1' guiding procedure failed, marking aborted.", activeJob()->getName()));
                        activeJob()->setState(SCHEDJOB_ABORTED);
                        findNextJob();
                    }
                }
                else moduleState()->startCurrentOperationTimer();
            }
            break;

        case SCHEDSTAGE_SLEWING:
        case SCHEDSTAGE_RESLEWING:
            // While slewing or re-slewing, check slew status can still be obtained
        {
            QVariant const slewStatus = mountInterface()->property("status");

            if (slewStatus.isValid())
            {
                // Send the slew status periodically to avoid the situation where the mount is already at location and does not send any event
                // FIXME: in that case, filter TRACKING events only?
                ISD::Mount::Status const status = static_cast<ISD::Mount::Status>(slewStatus.toInt());
                setMountStatus(status);
            }
            else
            {
                appendLogText(i18n("Warning: job '%1' lost connection to the mount, attempting to reconnect.", activeJob()->getName()));
                if (!manageConnectionLoss())
                    activeJob()->setState(SCHEDJOB_ERROR);
                return;
            }
        }
        break;

        case SCHEDSTAGE_SLEW_COMPLETE:
        case SCHEDSTAGE_RESLEWING_COMPLETE:
            // When done slewing or re-slewing and we use a dome, only shift to the next action when the dome is done moving
            if (moduleState()->domeReady())
            {
                QVariant const isDomeMoving = domeInterface()->property("isMoving");

                if (!isDomeMoving.isValid())
                {
                    appendLogText(i18n("Warning: job '%1' lost connection to the dome, attempting to reconnect.", activeJob()->getName()));
                    if (!manageConnectionLoss())
                        activeJob()->setState(SCHEDJOB_ERROR);
                    return;
                }

                if (!isDomeMoving.value<bool>())
                    getNextAction();
            }
            else getNextAction();
            break;

        default:
            break;
    }
}

void SchedulerProcess::applyConfig()
{
    moduleState()->calculateDawnDusk();

    if (SCHEDULER_RUNNING != moduleState()->schedulerState())
    {
        evaluateJobs(true);
    }
}

bool SchedulerProcess::executeJob(SchedulerJob * job)
{
    if (job == nullptr)
        return false;

    // Don't execute the current job if it is already busy
    if (activeJob() == job && SCHEDJOB_BUSY == activeJob()->getState())
        return false;

    moduleState()->setActiveJob(job);

    // If we already started, we check when the next object is scheduled at.
    // If it is more than 30 minutes in the future, we park the mount if that is supported
    // and we unpark when it is due to start.
    //int const nextObservationTime = now.secsTo(getActiveJob()->getStartupTime());

    // If the time to wait is greater than the lead time (5 minutes by default)
    // then we sleep, otherwise we wait. It's the same thing, just different labels.
    if (shouldSchedulerSleep(activeJob()))
        return false;
    // If job schedule isn't now, wait - continuing to execute would cancel a parking attempt
    else if (0 < SchedulerModuleState::getLocalTime().secsTo(activeJob()->getStartupTime()))
        return false;

    // From this point job can be executed now

    // A wait for mount motion that was left (e.g. the weather improved during a shutdown wait) is over,
    // so that the next shutdown or park gets its full wait time
    m_mountMotionWaitStart = QDateTime();

    // Each job run gets the full guiding stage time. A stop or pause during the guiding stage doesn't go
    // through findNextJob(), so the timer of the interrupted run would otherwise still be running and the
    // next run would abort its guiding at once.
    moduleState()->resetGuidingStageTimer();

    if (job->getCompletionCondition() == FINISH_SEQUENCE && Options::rememberJobProgress())
        captureInterface()->setProperty("targetName", job->getName());

    moduleState()->calculateDawnDusk();

    // Reset autofocus so that focus step is applied properly when checked
    // When the focus step is not checked, the capture module will eventually run focus periodically
    moduleState()->setAutofocusCompleted(job->getOpticalTrain(), false);

    qCInfo(KSTARS_EKOS_SCHEDULER) << "Executing Job " << activeJob()->getName();

    activeJob()->setState(SCHEDJOB_BUSY);
    Q_EMIT jobsUpdated(moduleState()->getJSONJobs());

    KSNotification::event(QLatin1String("EkosSchedulerJobStart"),
                          i18n("Ekos job started (%1)", activeJob()->getName()), KSNotification::Scheduler);

    // No need to continue evaluating jobs as we already have one.
    moduleState()->setupNextIteration(RUN_JOBCHECK);
    return true;
}

bool SchedulerProcess::saveScheduler(const QUrl &fileURL)
{
    QFile file;
    file.setFileName(fileURL.toLocalFile());

    if (!file.open(QIODevice::WriteOnly))
    {
        QString message = i18n("Unable to write to file %1", fileURL.toLocalFile());
        KSNotification::sorry(message, i18n("Could Not Open File"));
        return false;
    }

    QTextStream outstream(&file);

    // We serialize sequence data to XML using the C locale
    QLocale cLocale = QLocale::c();

    outstream << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>" << Qt::endl;
    outstream << "<SchedulerList version='2.2'>" << Qt::endl;
    // ensure to escape special XML characters
    outstream << "<Profile>" << QString(entityXML(strdup(moduleState()->currentProfile().toStdString().c_str()))) <<
                 "</Profile>" << Qt::endl;

    auto tiles = KStarsData::Instance()->skyComposite()->mosaicComponent()->tiles();
    bool useMosaicInfo = !tiles->sequenceFile().isEmpty();

    if (useMosaicInfo)
    {
        outstream << "<Mosaic>" << Qt::endl;
        outstream << "<Target>" << tiles->targetName() << "</Target>" << Qt::endl;
        outstream << "<Group>" << tiles->group() << "</Group>" << Qt::endl;

        auto ccValue = tiles->completionCondition();
        auto ccArg = tiles->completionConditionArg();
        if (ccValue == "FinishSequence")
            outstream << "<FinishSequence/>" << Qt::endl;
        else if (ccValue == "FinishLoop")
            outstream << "<FinishLoop/>" << Qt::endl;
        else if (ccValue == "FinishRepeat")
            outstream << "<FinishRepeat>" << ccArg << "</FinishRepeat>" << Qt::endl;

        outstream << "<Sequence>" << tiles->sequenceFile() << "</Sequence>" << Qt::endl;
        outstream << "<Directory>" << tiles->outputDirectory() << "</Directory>" << Qt::endl;

        outstream << "<FocusEveryN>" << tiles->focusEveryN() << "</FocusEveryN>" << Qt::endl;
        outstream << "<AlignEveryN>" << tiles->alignEveryN() << "</AlignEveryN>" << Qt::endl;
        if (tiles->isTrackChecked())
            outstream << "<TrackChecked/>" << Qt::endl;
        if (tiles->isFocusChecked())
            outstream << "<FocusChecked/>" << Qt::endl;
        if (tiles->isAlignChecked())
            outstream << "<AlignChecked/>" << Qt::endl;
        if (tiles->isGuideChecked())
            outstream << "<GuideChecked/>" << Qt::endl;
        outstream << "<Overlap>" << cLocale.toString(tiles->overlap()) << "</Overlap>" << Qt::endl;
        outstream << "<CenterRA>" << cLocale.toString(tiles->ra0().Hours()) << "</CenterRA>" << Qt::endl;
        outstream << "<CenterDE>" << cLocale.toString(tiles->dec0().Degrees()) << "</CenterDE>" << Qt::endl;
        outstream << "<GridW>" << tiles->gridSize().width() << "</GridW>" << Qt::endl;
        outstream << "<GridH>" << tiles->gridSize().height() << "</GridH>" << Qt::endl;
        outstream << "<FOVW>" << cLocale.toString(tiles->mosaicFOV().width()) << "</FOVW>" << Qt::endl;
        outstream << "<FOVH>" << cLocale.toString(tiles->mosaicFOV().height()) << "</FOVH>" << Qt::endl;
        outstream << "<CameraFOVW>" << cLocale.toString(tiles->cameraFOV().width()) << "</CameraFOVW>" << Qt::endl;
        outstream << "<CameraFOVH>" << cLocale.toString(tiles->cameraFOV().height()) << "</CameraFOVH>" << Qt::endl;
        outstream << "</Mosaic>" << Qt::endl;
    }

    int index = 0;
    for (auto &job : moduleState()->jobs())
    {
        outstream << "<Job>" << Qt::endl;

        // ensure to escape special XML characters
        outstream << "<JobType lead='" << (job->isLead() ? "true" : "false") << "'/>" << Qt::endl;
        if (job->isLead())
        {
            outstream << "<Name>" << QString(entityXML(strdup(job->getName().toStdString().c_str()))) << "</Name>" << Qt::endl;
            outstream << "<Group>" << QString(entityXML(strdup(job->getGroup().toStdString().c_str()))) << "</Group>" << Qt::endl;
            outstream << "<Coordinates>" << Qt::endl;
            outstream << "<J2000RA>" << cLocale.toString(job->getTargetCoords().ra0().Hours()) << "</J2000RA>" << Qt::endl;
            outstream << "<J2000DE>" << cLocale.toString(job->getTargetCoords().dec0().Degrees()) << "</J2000DE>" << Qt::endl;
            outstream << "</Coordinates>" << Qt::endl;
        }

        if (! job->getOpticalTrain().isEmpty())
            outstream << "<OpticalTrain>" << QString(entityXML(strdup(job->getOpticalTrain().toStdString().c_str()))) <<
                         "</OpticalTrain>" << Qt::endl;

        if (job->isLead() && job->getFITSFile().isValid() && job->getFITSFile().isEmpty() == false)
            outstream << "<FITS>" << job->getFITSFile().toLocalFile() << "</FITS>" << Qt::endl;
        else
            outstream << "<PositionAngle>" << job->getPositionAngle() << "</PositionAngle>" << Qt::endl;

        outstream << "<Sequence>" << job->getSequenceFile().toLocalFile() << "</Sequence>" << Qt::endl;

        if (useMosaicInfo && index < tiles->tiles().size())
        {
            auto oneTile = tiles->tiles().at(index++);
            outstream << "<TileCenter>" << Qt::endl;
            outstream << "<X>" << cLocale.toString(oneTile->center.x()) << "</X>" << Qt::endl;
            outstream << "<Y>" << cLocale.toString(oneTile->center.y()) << "</Y>" << Qt::endl;
            outstream << "<Rotation>" << cLocale.toString(oneTile->rotation) << "</Rotation>" << Qt::endl;
            outstream << "</TileCenter>" << Qt::endl;
        }

        if (job->isLead())
        {
            outstream << "<StartupCondition>" << Qt::endl;
            if (job->getFileStartupCondition() == START_ASAP)
                outstream << "<Condition>ASAP</Condition>" << Qt::endl;
            else if (job->getFileStartupCondition() == START_AT)
                outstream << "<Condition value='" << job->getStartAtTime().toString(Qt::ISODate) << "'>At</Condition>"
                          << Qt::endl;
            outstream << "</StartupCondition>" << Qt::endl;

            outstream << "<Constraints>" << Qt::endl;
            if (job->hasMinAltitude())
                outstream << "<Constraint value='" << cLocale.toString(job->getMinAltitude()) << "'>MinimumAltitude</Constraint>" <<
                          Qt::endl;
            if (job->getMinMoonSeparation() > 0)
                outstream << "<Constraint value='" << cLocale.toString(job->getMinMoonSeparation()) << "'>MoonSeparation</Constraint>"
                          << Qt::endl;
            if (job->getMaxMoonAltitude() < 90)
                outstream << "<Constraint value='" << cLocale.toString(job->getMaxMoonAltitude()) << "'>MoonMaxAltitude</Constraint>"
                          << Qt::endl;
            if (job->getEnforceTwilight())
                outstream << "<Constraint>EnforceTwilight</Constraint>" << Qt::endl;
            if (job->getEnforceArtificialHorizon())
                outstream << "<Constraint>EnforceArtificialHorizon</Constraint>" << Qt::endl;
            outstream << "</Constraints>" << Qt::endl;
        }

        outstream << "<CompletionCondition>" << Qt::endl;
        if (job->getCompletionCondition() == FINISH_SEQUENCE)
            outstream << "<Condition>Sequence</Condition>" << Qt::endl;
        else if (job->getCompletionCondition() == FINISH_REPEAT)
            outstream << "<Condition value='" << cLocale.toString(job->getRepeatsRequired()) << "'>Repeat</Condition>" << Qt::endl;
        else if (job->getCompletionCondition() == FINISH_LOOP)
            outstream << "<Condition>Loop</Condition>" << Qt::endl;
        else if (job->getCompletionCondition() == FINISH_AT)
            outstream << "<Condition value='" << job->getFinishAtTime().toString(Qt::ISODate) << "'>At</Condition>"
                      << Qt::endl;
        outstream << "</CompletionCondition>" << Qt::endl;

        if (job->isLead())
        {
            outstream << "<Steps>" << Qt::endl;
            if (job->getStepPipeline() & SchedulerJob::USE_TRACK)
                outstream << "<Step>Track</Step>" << Qt::endl;
            if (job->getStepPipeline() & SchedulerJob::USE_FOCUS)
                outstream << "<Step>Focus</Step>" << Qt::endl;
            if (job->getStepPipeline() & SchedulerJob::USE_ALIGN)
                outstream << "<Step>Align</Step>" << Qt::endl;
            if (job->getStepPipeline() & SchedulerJob::USE_GUIDE)
                outstream << "<Step>Guide</Step>" << Qt::endl;
            outstream << "</Steps>" << Qt::endl;
        }
        outstream << "</Job>" << Qt::endl;
    }

    outstream << "<SchedulerAlgorithm value='" << ALGORITHM_GREEDY << "'/>" << Qt::endl;
    outstream << "<ErrorHandlingStrategy value='" << Options::errorHandlingStrategy() << "'>" << Qt::endl;
    if (Options::rescheduleErrors())
        outstream << "<RescheduleErrors />" << Qt::endl;
    outstream << "<delay>" << Options::errorHandlingStrategyDelay() << "</delay>" << Qt::endl;
    outstream << "</ErrorHandlingStrategy>" << Qt::endl;

    outstream << "<StartupProcedure enabled='" << (Options::schedulerStartupEnabled() ? "true" : "false") << "'>" << Qt::endl;
    if (moduleState()->preStartupScriptURL().isEmpty() == false)
        outstream << "<PreStartupQueue>" << moduleState()->preStartupScriptURL().toString(QUrl::PreferLocalFile) <<
                     "</PreStartupQueue>" << Qt::endl;
    if (moduleState()->postStartupScriptURL().isEmpty() == false)
        outstream << "<PostStartupQueue>" << moduleState()->postStartupScriptURL().toString(QUrl::PreferLocalFile) <<
                     "</PostStartupQueue>" << Qt::endl;
    outstream << "</StartupProcedure>" << Qt::endl;

    outstream << "<ShutdownProcedure enabled='" << (Options::schedulerShutdownEnabled() ? "true" : "false") << "'>" << Qt::endl;
    if (moduleState()->preShutdownScriptURL().isEmpty() == false)
        outstream << "<PreShutdownQueue>" << moduleState()->preShutdownScriptURL().toString(QUrl::PreferLocalFile) <<
                     "</PreShutdownQueue>" << Qt::endl;
    if (moduleState()->postShutdownScriptURL().isEmpty() == false)
        outstream << "<PostShutdownQueue>" << moduleState()->postShutdownScriptURL().toString(QUrl::PreferLocalFile) <<
                     "</PostShutdownQueue>" << Qt::endl;
    outstream << "</ShutdownProcedure>" << Qt::endl;

    outstream << "</SchedulerList>" << Qt::endl;

    appendLogText(i18n("Scheduler list saved to %1", fileURL.toLocalFile()));
    file.close();
    moduleState()->setDirty(false);
    return true;
}

void SchedulerProcess::checkAlignment(const QVariantMap &metadata, const QString &trainname)
{
    // check if the metadata comes from the lead job
    if (activeJob() == nullptr || (activeJob()->getOpticalTrain() != "" &&  activeJob()->getOpticalTrain() != trainname))
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Ignoring metadata from train =" << trainname << "for alignment check.";
        return;
    }

    // If the scheduler is idle or shutting down, or if the active job no longer requires light frames,
    // do not proceed with alignment check.
    if (moduleState()->schedulerState() == SCHEDULER_IDLE ||
            moduleState()->schedulerState() == SCHEDULER_SHUTDOWN ||
            !activeJob()->getLightFramesRequired())
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Job" << activeJob()->getName() <<
                                          "is complete or scheduler is stopping, skipping alignment check.";
        return;
    }

    if (activeJob()->getStepPipeline() & SchedulerJob::USE_ALIGN &&
            metadata["type"].toInt() == FRAME_LIGHT &&
            Options::alignCheckFrequency() > 0 &&
            moduleState()->increaseSolverIteration() >= Options::alignCheckFrequency())
    {
        moduleState()->resetSolverIteration();

        auto filename = metadata["filename"].toString();
        auto exposure = metadata["exposure"].toDouble();

        qCDebug(KSTARS_EKOS_SCHEDULER) << "Checking alignment on train =" << trainname << "for" << filename;

        constexpr double minSolverSeconds = 5.0;
        double solverTimeout = std::max(exposure - 2, minSolverSeconds);
        if (solverTimeout >= minSolverSeconds)
        {
            auto profiles = getDefaultAlignOptionsProfiles();
            // The selected profile may be one of the user's own profiles, which are not among the defaults
            const uint index = Options::solveOptionsProfile();
            SSolver::Parameters parameters = index < static_cast<uint>(profiles.size()) ? profiles.at(index) :
                                             profiles.first();

            // Double search radius
            parameters.search_radius = parameters.search_radius * 2;
            m_Solver.reset(new SolverUtils(parameters, solverTimeout),  &QObject::deleteLater);
            connect(m_Solver.get(), &SolverUtils::done, this, &Ekos::SchedulerProcess::solverDone, Qt::UniqueConnection);
            //connect(m_Solver.get(), &SolverUtils::newLog, this, &Ekos::Scheduler::appendLogText, Qt::UniqueConnection);

            auto width = metadata["width"].toUInt() / (metadata["binx"].isValid() ? metadata["binx"].toUInt() : 1);
            auto height = metadata["height"].toUInt() / (metadata["biny"].isValid() ? metadata["biny"].toUInt() : 1);

            auto lowScale = Options::astrometryImageScaleLow();
            auto highScale = Options::astrometryImageScaleHigh();

            // solver utils uses arcsecs per pixel only
            if (Options::astrometryImageScaleUnits() == SSolver::DEG_WIDTH)
            {
                lowScale = (lowScale * 3600) / std::max(width, height);
                highScale = (highScale * 3600) / std::min(width, height);
            }
            else if (Options::astrometryImageScaleUnits() == SSolver::ARCMIN_WIDTH)
            {
                lowScale = (lowScale * 60) / std::max(width, height);
                highScale = (highScale * 60) / std::min(width, height);
            }

            m_Solver->useScale(Options::astrometryUseImageScale(), lowScale, highScale);
            m_Solver->usePosition(Options::astrometryUsePosition(), activeJob()->getTargetCoords().ra().Degrees(),
                                  activeJob()->getTargetCoords().dec().Degrees());
            m_Solver->setHealpix(moduleState()->indexToUse(), moduleState()->healpixToUse());
            m_Solver->runSolver(filename);
        }
    }
}

void SchedulerProcess::solverDone(bool timedOut, bool success, const FITSImage::Solution &solution, double elapsedSeconds)
{
    disconnect(m_Solver.get(), &SolverUtils::done, this, &Ekos::SchedulerProcess::solverDone);

    if (!activeJob())
        return;

    QString healpixString = "";
    if (moduleState()->indexToUse() != -1 || moduleState()->healpixToUse() != -1)
        healpixString = QString("Healpix %1 Index %2").arg(moduleState()->healpixToUse()).arg(moduleState()->indexToUse());

    if (timedOut || !success)
    {
        // Don't use the previous index and healpix next time we solve.
        moduleState()->setIndexToUse(-1);
        moduleState()->setHealpixToUse(-1);
    }
    else
    {
        int index, healpix;
        // Get the index and healpix from the successful solve.
        m_Solver->getSolutionHealpix(&index, &healpix);
        moduleState()->setIndexToUse(index);
        moduleState()->setHealpixToUse(healpix);
    }

    if (timedOut)
        appendLogText(i18n("Solver timed out: %1s %2", QString("%L1").arg(elapsedSeconds, 0, 'f', 1), healpixString));
    else if (!success)
        appendLogText(i18n("Solver failed: %1s %2", QString("%L1").arg(elapsedSeconds, 0, 'f', 1), healpixString));
    else
    {
        const double ra = solution.ra;
        const double dec = solution.dec;

        const auto target = activeJob()->getTargetCoords();

        SkyPoint alignCoord;
        alignCoord.setRA0(ra / 15.0);
        alignCoord.setDec0(dec);
        alignCoord.apparentCoord(static_cast<long double>(J2000), KStars::Instance()->data()->ut().djd());
        alignCoord.EquatorialToHorizontal(KStarsData::Instance()->lst(), KStarsData::Instance()->geo()->lat());
        // Scale the RA difference by cos(dec) to get the true angular (great-circle) separation.
        // Lines of RA converge toward the poles, so a raw RA-coordinate difference overstates the
        // actual on-sky separation more and more as declination increases.
        const double diffRa = (alignCoord.ra().deltaAngle(target.ra())).Degrees() * 3600 * cos(target.dec().radians());
        const double diffDec = (alignCoord.dec().deltaAngle(target.dec())).Degrees() * 3600;

        // This is an approximation, probably ok for small angles.
        const double diffTotal = hypot(diffRa, diffDec);

        // Also grab the mount's own raw reported position (as opposed to the plate-solved
        // one above) so a log can distinguish a real optical/mechanical shift from a mount
        // reporting/sync quirk: if the two disagree, the mount thinks it's somewhere it isn't.
        const SkyPoint mountCoord = mountCoords();

        // Note--the RA output is in DMS. This is because we're looking at differences in arcseconds
        // and HMS coordinates are misleading (one HMS second is really 6 arc-seconds).
        qCDebug(KSTARS_EKOS_SCHEDULER) <<
                                       QString("Target Distance: %1\" Target (RA: %2 DE: %3) Current (RA: %4 DE: %5) Mount (RA: %6 DE: %7) %8 solved in %9s")
                                       .arg(QString("%L1").arg(diffTotal, 0, 'f', 0),
                                            target.ra().toDMSString(),
                                            target.dec().toDMSString(),
                                            alignCoord.ra().toDMSString(),
                                            alignCoord.dec().toDMSString(),
                                            mountCoord.ra().toDMSString(),
                                            mountCoord.dec().toDMSString(),
                                            healpixString,
                                            QString("%L1").arg(elapsedSeconds, 0, 'f', 2));
        Q_EMIT targetDistance(diffTotal);

        // If we exceed align check threshold, we abort and re-align.
        if (diffTotal / 60 > Options::alignCheckThreshold())
        {
            appendLogText(i18n("Captured frame is %1 arcminutes away from target, re-aligning...", QString::number(diffTotal / 60.0,
                               'f', 1)));
            stopCurrentJobAction();
            startAstrometry();
        }
    }
}

void SchedulerProcess::queueExecutionCompleted()
{
    if (moduleState()->startupState() == STARTUP_PRE_DEVICES_RUNNING)
    {
        appendLogText(i18n("Pre-startup queue completed successfully. Starting Ekos..."));
        // Pre-startup tasks done, transition to state that will start Ekos/INDI
        moduleState()->setStartupState(STARTUP_PRE_DEVICES);
        return;
    }

    if (moduleState()->startupState() == STARTUP_POST_DEVICES_RUNNING)
    {
        appendLogText(i18n("Post-startup queue completed successfully."));
        moduleState()->setStartupState(STARTUP_COMPLETE);

        // The shutdown that waits for these tasks goes next, not a job
        if (m_shutdownWaitsForQueue)
        {
            moduleState()->setupNextIteration(RUN_SHUTDOWN);
            return;
        }

        // If we just completed post-startup queue after weather recovery (not during normal startup),
        // we need to explicitly resume scheduler execution since we returned early from wakeUpScheduler()
        if (moduleState()->schedulerState() == SCHEDULER_IDLE || moduleState()->schedulerState() == SCHEDULER_PAUSED)
        {
            appendLogText(i18n("Resuming scheduler after safety recovery startup tasks..."));
            execute();
        }
        else if (moduleState()->schedulerState() == SCHEDULER_RUNNING)
        {
            // Scheduler is already running (e.g. weather recovery while scheduler was active).
            // Force a RUN_SCHEDULER iteration so checkStatus() evaluates jobs.
            // Without this, execute() is a no-op when schedulerState is already RUNNING, and the
            // scheduler never proceeds past the post-startup queue completion.
            moduleState()->setupNextIteration(RUN_SCHEDULER);
        }
        return;
    }

    if (moduleState()->shutdownState() == SHUTDOWN_PRE_QUEUE_RUNNING)
    {
        appendLogText(i18n("Pre-shutdown queue completed successfully."));
        // In case we have shutdown due to weather event
        // Mark shutdown as complete since it is only a soft-shutdown
        if (moduleState()->weatherGracePeriodActive())
        {
            qCDebug(KSTARS_EKOS_SCHEDULER) <<
            "queueExecutionCompleted: Weather grace period active, setting shutdownState to SHUTDOWN_COMPLETE";
            moduleState()->setShutdownState(SHUTDOWN_COMPLETE);
            // Tasks that could not be created did not run
            reportShutdownQueueFailure();
            // Because this is only a soft shutdown
            // Reset startup stage to POST_DEVICES we do not need to run
            // any pre-INDI steps.
            qCDebug(KSTARS_EKOS_SCHEDULER) <<
            "queueExecutionCompleted: Setting startupState to STARTUP_POST_DEVICES for weather recovery";
            moduleState()->setStartupState(STARTUP_POST_DEVICES);
        }
        else
        {
            // Pre-shutdown complete, now proceed to stop Ekos/INDI
            moduleState()->setShutdownState(SHUTDOWN_STOPPING_EKOS);
            // Switch the scheduler timer to RUN_SHUTDOWN so checkShutdownState() is called
            // repeatedly until Ekos/INDI are fully stopped. This is critical for preemptive
            // shutdown (sleep/weather) where the timer is in RUN_WAKEUP mode and would
            // otherwise never process SHUTDOWN_STOPPING_EKOS. In a normal shutdown the timer
            // is already RUN_SHUTDOWN, so this is effectively a no-op.
            moduleState()->setupNextIteration(RUN_SHUTDOWN);
        }
        return;
    }

    if (moduleState()->shutdownState() == SHUTDOWN_POST_QUEUE_RUNNING)
    {
        appendLogText(i18n("Post-shutdown queue completed successfully."));
        moduleState()->setShutdownState(SHUTDOWN_COMPLETE);
        // Immediately finalize shutdown: log completion, stop the scheduler (or enter
        // weather monitoring mode). Without this call the RUN_SHUTDOWN timer fires ~1 s
        // later, the guard at the top of checkShutdownState() sees SHUTDOWN_COMPLETE
        // while INDI is still connected (stopEkosAfterShutdown == false) and resets the
        // state back to SHUTDOWN_IDLE, causing an infinite shutdown loop.
        completeShutdown();
        return;
    }
}

void SchedulerProcess::queueItemFailed(QueueItem *item, const QString &error)
{
    // Remember the first failed shutdown task, the end of the shutdown reports it
    auto latchShutdownQueueError = [this, item, &error]()
    {
        if (m_lastShutdownQueueError.isEmpty() == false)
            return;
        const QString taskName = item ? item->name() : QString();
        m_lastShutdownQueueError = taskName.isEmpty() ? error
                                   : i18nc("name of the failed task, then its error message", "%1: %2", taskName, error);
    };

    if (moduleState()->startupState() == STARTUP_PRE_DEVICES_RUNNING
            || moduleState()->startupState() == STARTUP_POST_DEVICES_RUNNING)
    {
        // Latch the error for display in popup
        m_lastStartupQueueError = error;
        appendLogText(i18n("Startup queue failed: %1", error));
        moduleState()->setStartupState(STARTUP_ERROR);
        return;
    }

    if (moduleState()->shutdownState() == SHUTDOWN_PRE_QUEUE_RUNNING)
    {
        appendLogText(i18n("Pre-shutdown queue failed: %1", error));
        latchShutdownQueueError();
        m_preShutdownQueueFailed = true;
        moduleState()->setShutdownState(SHUTDOWN_ERROR);
        return;
    }

    if (moduleState()->shutdownState() == SHUTDOWN_POST_QUEUE_RUNNING)
    {
        appendLogText(i18n("Post-shutdown queue failed: %1", error));
        latchShutdownQueueError();
        moduleState()->setShutdownState(SHUTDOWN_ERROR);
        return;
    }

    // Fallback: task failed during active job execution (e.g., an inline unpark task added by
    // startSlew() when the post-startup queue was skipped). Without this, the executor stops
    // running (isRunning() == false), isMountParked() still returns true, and the scheduler
    // re-adds a new unpark task on every tick — creating an infinite 1-second retry loop.
    // Aborting the job lets the scheduler re-evaluate and retry after the configured delay.
    if (activeJob())
    {
        appendLogText(i18n("Warning: task failed during job '%1': %2. Marking job aborted.", activeJob()->getName(), error));
        activeJob()->setState(SCHEDJOB_ABORTED);
        findNextJob();
    }
}

bool SchedulerProcess::appendEkosScheduleList(const QString &fileURL)
{
    SchedulerState const old_state = moduleState()->schedulerState();
    moduleState()->setSchedulerState(SCHEDULER_LOADING);

    QFile sFile;
    sFile.setFileName(fileURL);

    if (!sFile.open(QIODevice::ReadOnly))
    {
        QString message = i18n("Unable to open file %1", fileURL);
        KSNotification::sorry(message, i18n("Could Not Open File"));
        moduleState()->setSchedulerState(old_state);
        return false;
    }

    LilXML *xmlParser = newLilXML();
    char errmsg[MAXRBUF];
    XMLEle *root = nullptr;
    XMLEle *ep   = nullptr;
    XMLEle *subEP = nullptr;
    char c;

    // We expect all data read from the XML to be in the C locale - QLocale::c()
    QLocale cLocale = QLocale::c();

    // remember previous job
    SchedulerJob *lastLead = nullptr;

    // retrieve optical trains names to ensure that only known trains are used
    const QStringList allTrainNames = OpticalTrainManager::Instance()->getTrainNames();
    QStringList remainingTrainNames = allTrainNames;

    while (sFile.getChar(&c))
    {
        root = readXMLEle(xmlParser, c, errmsg);

        if (root)
        {
            for (ep = nextXMLEle(root, 1); ep != nullptr; ep = nextXMLEle(root, 0))
            {
                const char *tag = tagXMLEle(ep);
                if (!strcmp(tag, "Job"))
                {
                    SchedulerJob *newJob = SchedulerUtils::createJob(ep, lastLead);
                    // remember new lead if such one has been created
                    if (newJob->isLead())
                    {
                        lastLead = newJob;
                        // reset usable train names
                        remainingTrainNames = allTrainNames;
                    }
                    // check train name
                    const QString trainname = newJob->getOpticalTrain();
                    bool allowedName = (newJob->isLead() && trainname.isEmpty()) || allTrainNames.contains(trainname);
                    bool availableName = (newJob->isLead() && trainname.isEmpty()) || !remainingTrainNames.isEmpty();

                    if (!allowedName && availableName)
                    {
                        const QString message = trainname.isEmpty() ?
                                                i18n("Warning: train name is empty, selecting \"%1\".", remainingTrainNames.first()) :
                                                i18n("Warning: train name %2 does not exist, selecting \"%1\".", remainingTrainNames.first(), trainname);
                        appendLogText(message);
                        if(KMessageBox::warningContinueCancel(nullptr, message, i18n("Select optical train"), KStandardGuiItem::cont(),
                                                              KStandardGuiItem::cancel(), "correct_missing_train_warning") != KMessageBox::Continue)
                            break;

                        newJob->setOpticalTrain(remainingTrainNames.first());
                        remainingTrainNames.removeFirst();
                    }
                    else if (!availableName)
                    {
                        const QString message = i18n("Warning: no available train name for scheduler job, select the optical train name manually.");
                        appendLogText(message);

                        if(KMessageBox::warningContinueCancel(nullptr, message, i18n("Select optical train"), KStandardGuiItem::cont(),
                                                              KStandardGuiItem::cancel(), "correct_missing_train_warning") != KMessageBox::Continue)
                            break;
                    }

                    Q_EMIT addJob(newJob);
                }
                else if (!strcmp(tag, "Mosaic"))
                {
                    // If we have mosaic info, load it up.
                    auto tiles = KStarsData::Instance()->skyComposite()->mosaicComponent()->tiles();
                    tiles->fromXML(fileURL);
                }
                else if (!strcmp(tag, "Profile"))
                {
                    moduleState()->setCurrentProfile(pcdataXMLEle(ep));
                }
                // disabled, there is only one algorithm
                else if (!strcmp(tag, "SchedulerAlgorithm"))
                {
                    int algIndex = cLocale.toInt(findXMLAttValu(ep, "value"));
                    if (algIndex != ALGORITHM_GREEDY)
                        appendLogText(i18n("Warning: The Classic scheduler algorithm has been retired. Switching you to the Greedy algorithm."));
                }
                else if (!strcmp(tag, "ErrorHandlingStrategy"))
                {
                    Options::setErrorHandlingStrategy(static_cast<ErrorHandlingStrategy>(cLocale.toInt(findXMLAttValu(ep,
                                                      "value"))));

                    subEP = findXMLEle(ep, "delay");
                    if (subEP)
                    {
                        Options::setErrorHandlingStrategyDelay(cLocale.toInt(pcdataXMLEle(subEP)));
                    }
                    subEP = findXMLEle(ep, "RescheduleErrors");
                    Options::setRescheduleErrors(subEP != nullptr);
                }
                else if (!strcmp(tag, "StartupProcedure"))
                {
                    // Read the enabled attribute
                    const char *enabledStr = findXMLAttValu(ep, "enabled");
                    if (enabledStr[0] != '\0')
                        Options::setSchedulerStartupEnabled(!strcmp(enabledStr, "true"));

                    XMLEle *procedure;
                    for (procedure = nextXMLEle(ep, 1); procedure != nullptr; procedure = nextXMLEle(ep, 0))
                    {
                        const char *proc = tagXMLEle(procedure);

                        if (!strcmp(proc, "PreStartupQueue"))
                        {
                            moduleState()->setPreStartupScriptURL(QUrl::fromUserInput(pcdataXMLEle(procedure)));
                        }
                        else if (!strcmp(proc, "PostStartupQueue"))
                        {
                            moduleState()->setPostStartupScriptURL(QUrl::fromUserInput(pcdataXMLEle(procedure)));
                        }
                    }
                }
                else if (!strcmp(tag, "ShutdownProcedure"))
                {
                    // Read the enabled attribute
                    const char *enabledStr = findXMLAttValu(ep, "enabled");
                    if (enabledStr[0] != '\0')
                        Options::setSchedulerShutdownEnabled(!strcmp(enabledStr, "true"));

                    XMLEle *procedure;

                    for (procedure = nextXMLEle(ep, 1); procedure != nullptr; procedure = nextXMLEle(ep, 0))
                    {
                        const char *proc = tagXMLEle(procedure);

                        if (!strcmp(proc, "PreShutdownQueue"))
                        {
                            moduleState()->setPreShutdownScriptURL(QUrl::fromUserInput(pcdataXMLEle(procedure)));
                        }
                        else if (!strcmp(proc, "PostShutdownQueue"))
                        {
                            moduleState()->setPostShutdownScriptURL(QUrl::fromUserInput(pcdataXMLEle(procedure)));
                        }
                    }
                }
            }
            delXMLEle(root);
            Q_EMIT syncGUIToGeneralSettings();
        }
        else if (errmsg[0])
        {
            appendLogText(QString(errmsg));
            delLilXML(xmlParser);
            moduleState()->setSchedulerState(old_state);
            return false;
        }
    }

    moduleState()->setDirty(false);
    delLilXML(xmlParser);
    Q_EMIT updateSchedulerURL(fileURL);

    moduleState()->setSchedulerState(old_state);
    return true;
}

void SchedulerProcess::appendLogText(const QString &logentry)
{
    if (logentry.isEmpty())
        return;

    /* FIXME: user settings for log length */
    int const max_log_count = 2000;
    if (moduleState()->logText().size() > max_log_count)
        moduleState()->logText().removeLast();

    moduleState()->logText().prepend(i18nc("log entry; %1 is the date, %2 is the text", "%1 %2",
                                           SchedulerModuleState::getLocalTime().toString("yyyy-MM-ddThh:mm:ss"), logentry));

    qCInfo(KSTARS_EKOS_SCHEDULER) << logentry;

    Q_EMIT newLog(logentry);
}

void SchedulerProcess::clearLog()
{
    moduleState()->logText().clear();
    Q_EMIT newLog(QString());
}

void SchedulerProcess::setAlignStatus(AlignState status)
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED || activeJob() == nullptr)
        return;

    qCDebug(KSTARS_EKOS_SCHEDULER) << "Align State" << Ekos::getAlignStatusString(status);

    /* If current job is scheduled and has not started yet, wait */
    if (SCHEDJOB_SCHEDULED == activeJob()->getState())
    {
        QDateTime const now = SchedulerModuleState::getLocalTime();
        if (now < activeJob()->getStartupTime())
            return;
    }

    if (activeJob()->getStage() == SCHEDSTAGE_ALIGNING)
    {
        // Is solver complete?
        if (status == Ekos::ALIGN_COMPLETE)
        {
            appendLogText(i18n("Job '%1' alignment is complete.", activeJob()->getName()));
            moduleState()->resetAlignFailureCount();

            moduleState()->updateJobStage(SCHEDSTAGE_ALIGN_COMPLETE);

            // If we solved a FITS file, let's use its center coords as our target.
            if (activeJob()->getFITSFile().isEmpty() == false)
            {
                QDBusReply<QList<double >> solutionReply = alignInterface()->call("getTargetCoords");
                if (solutionReply.isValid())
                {
                    QList<double> const values = solutionReply.value();
                    activeJob()->setTargetCoords(dms(values[0] * 15.0), dms(values[1]), KStarsData::Instance()->ut().djd());
                }
            }
            getNextAction();
        }
        else if (status == Ekos::ALIGN_FAILED || status == Ekos::ALIGN_ABORTED)
        {
            appendLogText(i18n("Warning: job '%1' alignment failed.", activeJob()->getName()));

            if (moduleState()->increaseAlignFailureCount())
            {
                if (Options::resetMountModelOnAlignFail() && moduleState()->maxFailureAttempts() - 1 < moduleState()->alignFailureCount())
                {
                    appendLogText(i18n("Warning: job '%1' forcing mount model reset after failing alignment #%2.", activeJob()->getName(),
                                       moduleState()->alignFailureCount()));
                    mountInterface()->call(QDBus::AutoDetect, "resetModel");
                }
                appendLogText(i18n("Restarting %1 alignment procedure...", activeJob()->getName()));
                startAstrometry();
            }
            else
            {
                appendLogText(i18n("Warning: job '%1' alignment procedure failed, marking aborted.", activeJob()->getName()));
                activeJob()->setState(SCHEDJOB_ABORTED);

                findNextJob();
            }
        }
    }
}

void SchedulerProcess::setGuideStatus(GuideState status)
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED || activeJob() == nullptr)
        return;

    qCDebug(KSTARS_EKOS_SCHEDULER) << "Guide State" << Ekos::getGuideStatusString(status);

    /* If current job is scheduled and has not started yet, wait */
    if (SCHEDJOB_SCHEDULED == activeJob()->getState())
    {
        QDateTime const now = SchedulerModuleState::getLocalTime();
        if (now < activeJob()->getStartupTime())
            return;
    }

    if (activeJob()->getStage() == SCHEDSTAGE_GUIDING)
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Calibration & Guide stage...";

        // If calibration stage complete?
        if (status == Ekos::GUIDE_GUIDING)
        {
            appendLogText(i18n("Job '%1' guiding is in progress.", activeJob()->getName()));
            moduleState()->resetGuideFailureCount();
            // if guiding recovered while we are waiting, abort the restart
            moduleState()->cancelGuidingTimer();
            // Guiding succeeded — reset the stage timer for this target
            moduleState()->resetGuidingStageTimer();

            moduleState()->updateJobStage(SCHEDSTAGE_GUIDING_COMPLETE);
            getNextAction();
        }
        else if (status == Ekos::GUIDE_CALIBRATION_ERROR ||
                 status == Ekos::GUIDE_ABORTED)
        {
            if (status == Ekos::GUIDE_ABORTED)
                appendLogText(i18n("Warning: job '%1' guiding failed.", activeJob()->getName()));
            else
                appendLogText(i18n("Warning: job '%1' calibration failed.", activeJob()->getName()));

            // if the timer for restarting the guiding is already running, we do nothing and
            // wait for the action triggered by the timer. This way we avoid that a small guiding problem
            // abort the scheduler job

            if (moduleState()->isGuidingTimerActive())
                return;

            if (moduleState()->increaseGuideFailureCount())
            {
                if (status == Ekos::GUIDE_CALIBRATION_ERROR &&
                        Options::realignAfterCalibrationFailure())
                {
                    appendLogText(i18n("Restarting %1 alignment procedure...", activeJob()->getName()));
                    startAstrometry();
                }
                else
                {
                    appendLogText(i18n("Job '%1' is guiding, guiding procedure will be restarted in %2 seconds.", activeJob()->getName(),
                                       (RESTART_GUIDING_DELAY_MS * moduleState()->guideFailureCount()) / 1000));
                    moduleState()->startGuidingTimer(RESTART_GUIDING_DELAY_MS * moduleState()->guideFailureCount());
                }
            }
            else
            {
                appendLogText(i18n("Warning: job '%1' guiding procedure failed, marking aborted.", activeJob()->getName()));
                activeJob()->setState(SCHEDJOB_ABORTED);

                findNextJob();
            }
        }
    }
}

void SchedulerProcess::setCaptureStatus(CaptureState status, const QString &trainname)
{
    // Capture may report IMAGE_RECEIVED, IDLE and COMPLETE in a burst, and the later ones can be
    // dispatched by the processEvents() call in updateCompletedJobsCount() while it counts the frames
    // for IMAGE_RECEIVED. Handling COMPLETE then would restart a repeating job with the last frame
    // not yet counted, capturing one extra frame. Replay these updates once counting is done.
    if (m_updatingJobCount)
    {
        m_pendingCaptureStatus.append({status, trainname});
        return;
    }

    if (activeJob() == nullptr || !m_activeJobs.contains(trainname))
        return;

    qCDebug(KSTARS_EKOS_SCHEDULER) << "Capture State" << Ekos::getCaptureStatusString(status) << "train =" << trainname;

    SchedulerJob *job = m_activeJobs[trainname];

    /* If current job is scheduled and has not started yet, wait */
    if (SCHEDJOB_SCHEDULED == job->getState())
    {
        QDateTime const now = SchedulerModuleState::getLocalTime();
        if (now < job->getStartupTime())
            return;
    }

    if (job->getStage() == SCHEDSTAGE_CAPTURING)
    {
        if (status == Ekos::CAPTURE_PROGRESS && (job->getStepPipeline() & SchedulerJob::USE_ALIGN))
        {
            // alignment is only relevant for the lead job
            if (job->isLead())
            {
                // JM 2021.09.20
                // Re-set target coords in align module
                // When capture starts, alignment module automatically rests target coords to mount coords.
                // However, we want to keep align module target synced with the scheduler target and not
                // the mount coord
                const SkyPoint targetCoords = activeJob()->getTargetCoords();
                QList<QVariant> targetArgs;
                targetArgs << targetCoords.ra0().Hours() << targetCoords.dec0().Degrees();
                alignInterface()->callWithArgumentList(QDBus::AutoDetect, "setTargetCoords", targetArgs);
            }
        }
        else if (status == Ekos::CAPTURE_ABORTED)
        {
            appendLogText(i18n("[%2] Warning: job '%1' failed to capture target.", job->getName(), trainname));

            if (job->isLead())
            {
                // if capturing on the lead has failed for less than MAX_FAILURE_ATTEMPTS times
                if (moduleState()->increaseCaptureFailureCount())
                {
                    job->setState(SCHEDJOB_ABORTED);

                    // If capture failed due to guiding error, let's try to restart that
                    if (activeJob()->getStepPipeline() & SchedulerJob::USE_GUIDE)
                    {
                        // Check if it is guiding related.
                        Ekos::GuideState gStatus = getGuidingStatus();
                        if (gStatus == Ekos::GUIDE_ABORTED ||
                                gStatus == Ekos::GUIDE_CALIBRATION_ERROR ||
                                gStatus == GUIDE_DITHERING_ERROR)
                        {
                            appendLogText(i18n("[%2] Job '%1' is capturing, is restarting its guiding procedure (attempt #%3 of %4).",
                                               activeJob()->getName(), trainname,
                                               moduleState()->captureFailureCount(), moduleState()->maxFailureAttempts()));
                            // Resume the interrupted sequence once guiding runs again
                            moduleState()->setCaptureRestartPending(true);
                            startGuiding(true);
                            return;
                        }
                    }

                    /* FIXME: it's not clear whether it is actually possible to continue capturing when capture fails this way */
                    appendLogText(i18n("Warning: job '%1' failed its capture procedure, restarting capture.", activeJob()->getName()));
                    startCapture(true);
                }
                else
                {
                    /* FIXME: it's not clear whether this situation can be recovered at all */
                    appendLogText(i18n("[%2] Warning: job '%1' failed its capture procedure, marking aborted.", job->getName(), trainname));
                    activeJob()->setState(SCHEDJOB_ABORTED);
                    // abort follower capture jobs as well
                    stopCapturing("", true);

                    findNextJob();
                }
            }
            else
            {
                if (job->leadJob()->getStage() == SCHEDSTAGE_CAPTURING)
                {
                    // recover only when the lead job is capturing.
                    appendLogText(i18n("[%2] Follower job '%1' has been aborted, is restarting.", job->getName(), trainname));
                    job->setState(SCHEDJOB_ABORTED);
                    startSingleCapture(job, true);
                }
                else
                {
                    appendLogText(i18n("[%2] Follower job '%1' has been aborted.", job->getName(), trainname));
                    job->setState(SCHEDJOB_ABORTED);
                }
            }
        }
        else if (status == Ekos::CAPTURE_COMPLETE)
        {
            KSNotification::event(QLatin1String("EkosScheduledImagingFinished"),
                                  i18n("[%2] Job (%1) - Capture finished", job->getName(), trainname), KSNotification::Scheduler);

            if (job->isLead())
            {
                activeJob()->setState(SCHEDJOB_COMPLETE);
                findNextJob();
            }
            else
            {
                // Re-evaluate all jobs, without selecting a new job
                evaluateJobs(true);

                if (job->getCompletionCondition() == FINISH_LOOP ||
                        (job->getCompletionCondition() == FINISH_REPEAT && job->getRepeatsRemaining() > 0))
                {
                    job->setState(SCHEDJOB_BUSY);
                    startSingleCapture(job, false);
                }
                else
                {
                    // follower job is complete
                    job->setState(SCHEDJOB_COMPLETE);
                    job->setStage(SCHEDSTAGE_COMPLETE);
                }
            }
        }
        else if (status == Ekos::CAPTURE_IMAGE_RECEIVED)
        {
            // We received a new image, but we don't know precisely where so update the storage map and re-estimate job times.
            // FIXME: rework this once capture storage is reworked
            if (Options::rememberJobProgress())
            {
                updateCompletedJobsCount(true);

                for (const auto &job : moduleState()->jobs())
                    SchedulerUtils::estimateJobTime(job, moduleState()->capturedFramesCount(), this);
            }
            // Else if we don't remember the progress on jobs, increase the completed count for the current job only - no cross-checks
            else
                activeJob()->setCompletedCount(job->getCompletedCount() + 1);

            // reset the failure counter only if the image comes from the lead job
            if (job->isLead())
                moduleState()->resetCaptureFailureCount();

            Q_EMIT jobsUpdated(moduleState()->getJSONJobs());
        }
    }
}

void SchedulerProcess::setFocusStatus(FocusState status, const QString &trainname)
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED || activeJob() == nullptr)
        return;

    qCDebug(KSTARS_EKOS_SCHEDULER) << "Train " << trainname << "focus state" << Ekos::getFocusStatusString(status);

    // ensure that there is an active job with the given train name
    if (m_activeJobs.contains(trainname) == false)
        return;

    SchedulerJob *currentJob = m_activeJobs[trainname];

    /* If current job is scheduled and has not started yet, wait */
    if (SCHEDJOB_SCHEDULED == activeJob()->getState())
    {
        QDateTime const now = SchedulerModuleState::getLocalTime();
        if (now < activeJob()->getStartupTime())
            return;
    }

    if (activeJob()->getStage() == SCHEDSTAGE_FOCUSING)
    {
        // Is focus complete?
        if (status == Ekos::FOCUS_COMPLETE)
        {
            appendLogText(i18n("Job '%1' focusing train '%2' is complete.", currentJob->getName(), trainname));

            moduleState()->setAutofocusCompleted(trainname, true);

            if (moduleState()->autofocusCompleted())
            {
                moduleState()->updateJobStage(SCHEDSTAGE_FOCUS_COMPLETE);
                getNextAction();
            }
        }
        else if (status == Ekos::FOCUS_FAILED || status == Ekos::FOCUS_ABORTED)
        {
            appendLogText(i18n("Warning: job '%1' focusing failed.", currentJob->getName()));

            if (moduleState()->increaseFocusFailureCount(trainname))
            {
                appendLogText(i18n("Job '%1' for train '%2' is restarting its focusing procedure.", currentJob->getName(), trainname));
                startFocusing(currentJob);
            }
            else
            {
                appendLogText(i18n("Warning: job '%1' on train '%2' focusing procedure failed, marking aborted.", activeJob()->getName(),
                                   trainname));
                activeJob()->setState(SCHEDJOB_ABORTED);

                findNextJob();
            }
        }
    }
}

void SchedulerProcess::setMountStatus(ISD::Mount::Status status)
{
    if (moduleState()->schedulerState() == SCHEDULER_PAUSED || activeJob() == nullptr)
        return;

    // avoid log flooding
    if (m_lastMountStatus != status)
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Mount State changed to" << ISD::Mount::getMountStatusString(status);

    m_lastMountStatus = status;

    /* If current job is scheduled and has not started yet, wait */
    if (SCHEDJOB_SCHEDULED == activeJob()->getState())
        if (static_cast<QDateTime const>(SchedulerModuleState::getLocalTime()) < activeJob()->getStartupTime())
            return;

    switch (activeJob()->getStage())
    {
        case SCHEDSTAGE_SLEWING:
        {
            qCDebug(KSTARS_EKOS_SCHEDULER) << "Slewing stage...";
            if (status == ISD::Mount::MOUNT_TRACKING)
            {
                appendLogText(i18n("Job '%1' slew is complete.", activeJob()->getName()));
                moduleState()->resetSlewFailureCount();
                moduleState()->updateJobStage(SCHEDSTAGE_SLEW_COMPLETE);
                /* getNextAction is deferred to checkJobStage for dome support */
            }
            else if (status == ISD::Mount::MOUNT_ERROR)
            {
                appendLogText(i18n("Warning: job '%1' slew failed, marking terminated due to errors.", activeJob()->getName()));
                activeJob()->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            else if (status == ISD::Mount::MOUNT_IDLE)
            {
                if (mountIdleIsOutdated())
                    break;
                if (switchTrackingOnAtTarget())
                    break;
                // A mount that keeps refusing the goto (e.g. stuck at a limit) would be restarted forever
                if (!moduleState()->increaseSlewFailureCount())
                {
                    appendLogText(i18n("Warning: job '%1' is still not slewing after several restarts, marking terminated due to errors.",
                                       activeJob()->getName()));
                    activeJob()->setState(SCHEDJOB_ERROR);
                    findNextJob();
                    break;
                }
                appendLogText(i18n("Warning: job '%1' found not slewing, restarting.", activeJob()->getName()));
                moduleState()->updateJobStage(SCHEDSTAGE_IDLE);
                getNextAction();
            }
        }
        break;

        case SCHEDSTAGE_RESLEWING:
        {
            qCDebug(KSTARS_EKOS_SCHEDULER) << "Re-slewing stage...";

            if (status == ISD::Mount::MOUNT_TRACKING)
            {
                appendLogText(i18n("Job '%1' repositioning is complete.", activeJob()->getName()));
                moduleState()->updateJobStage(SCHEDSTAGE_RESLEWING_COMPLETE);
                /* getNextAction is deferred to checkJobStage for dome support */
            }
            else if (status == ISD::Mount::MOUNT_ERROR)
            {
                appendLogText(i18n("Warning: job '%1' repositioning failed, marking terminated due to errors.", activeJob()->getName()));
                activeJob()->setState(SCHEDJOB_ERROR);
                findNextJob();
            }
            else if (status == ISD::Mount::MOUNT_IDLE)
            {
                if (mountIdleIsOutdated())
                    break;
                appendLogText(i18n("Warning: job '%1' found not repositioning, restarting.", activeJob()->getName()));
                moduleState()->updateJobStage(SCHEDSTAGE_IDLE);
                getNextAction();
            }
        }
        break;

        // In case we are either focusing, aligning, or guiding
        // and mount is parked, we need to abort.
        case SCHEDSTAGE_FOCUSING:
        case SCHEDSTAGE_ALIGNING:
        case SCHEDSTAGE_GUIDING:
            if (status == ISD::Mount::MOUNT_PARKED)
            {
                appendLogText(i18n("Warning: Mount is parked while scheduler for job '%1' is active. Aborting.", activeJob()->getName()));
                stop();
            }
            break;

        // For capturing, it's more complicated because a mount can be parked by a calibration job.
        // so we only abort if light frames are required AND no calibration park mount is required
        case SCHEDSTAGE_CAPTURING:
            if (status == ISD::Mount::MOUNT_PARKED && activeJob() && activeJob()->getLightFramesRequired()
                    && activeJob()->getCalibrationMountPark() == false)
            {
                appendLogText(i18n("Warning: Mount is parked while scheduler for job '%1' is active. Aborting.", activeJob()->getName()));
                stop();
            }
            break;

        default:
            break;
    }
}

void SchedulerProcess::setSafetyStatus(IPState status)
{
    // Map IPState to ISD::Weather::Status for compatibility
    ISD::Weather::Status weatherStatus;
    switch (status)
    {
        case IPS_IDLE:
            weatherStatus = ISD::Weather::WEATHER_IDLE;
            break;
        case IPS_OK:
            weatherStatus = ISD::Weather::WEATHER_OK;
            break;
        case IPS_BUSY:
            weatherStatus = ISD::Weather::WEATHER_WARNING;
            break;
        case IPS_ALERT:
            weatherStatus = ISD::Weather::WEATHER_ALERT;
            break;
        default:
            weatherStatus = ISD::Weather::WEATHER_IDLE;
            break;
    }

    setWeatherStatus(weatherStatus, true);
}

void SchedulerProcess::setWeatherStatus(ISD::Weather::Status status, bool fromStandaloneSafetyMonitor)
{
    ISD::Weather::Status newStatus = status;

    // If we have a standalone safety monitor connected and this update is from the observatory interface,
    // we should only accept it if it's worse than the current status or ignore it completely
    if (m_StandaloneSafetyMonitor != nullptr && !fromStandaloneSafetyMonitor)
    {
        // Standalone safety monitor takes precedence - ignore observatory interface weather updates
        qCDebug(KSTARS_EKOS_SCHEDULER) <<
        "Ignoring observatory interface weather status update because standalone safety monitor is active. "
                                       << "Observatory status:" << status << "Current status:" << moduleState()->weatherStatus();
        return;
    }

    if (newStatus == moduleState()->weatherStatus())
        return;

    ISD::Weather::Status oldStatus = moduleState()->weatherStatus();
    moduleState()->setWeatherStatus(newStatus);

    // Stop shutdown timer in case weather improves.
    if (m_WeatherShutdownTimer.isActive() && newStatus != ISD::Weather::WEATHER_ALERT)
        m_WeatherShutdownTimer.stop();

    // If we're in a preemptive shutdown due to weather and weather improves, wake up
    if ( (moduleState()->preemptiveShutdown() || moduleState()->weatherShutdownMonitoring()) &&
            oldStatus != ISD::Weather::WEATHER_OK &&
            newStatus == ISD::Weather::WEATHER_OK)
    {
        appendLogText(i18n("Safety has improved. Resuming operations."));
        m_shutdownWaitsForQueue = false;
        moduleState()->setWeatherGracePeriodActive(false);
        moduleState()->setWeatherShutdownMonitoring(false);
        // Wake up on the next iteration. setupNextIteration() restarts a running iteration
        // timer, so this happens in 10 ms rather than when the current (possibly hours
        // long) sleep ends. Waking up only through the timer also ensures wakeUpScheduler()
        // runs once per recovery.
        moduleState()->setupNextIteration(RUN_WAKEUP, 10);
    }
    // Check if the weather enforcement is on and weather is critical
    else if (activeJob() && Options::schedulerWeather() && (newStatus == ISD::Weather::WEATHER_ALERT &&
             moduleState()->schedulerState() != Ekos::SCHEDULER_IDLE &&
             moduleState()->schedulerState() != Ekos::SCHEDULER_SHUTDOWN))
    {
        m_WeatherShutdownTimer.start(Options::schedulerWeatherShutdownDelay() * 1000);
        appendLogText(i18n("Safety alert detected. Starting soft shutdown procedure in %1 seconds.",
                           Options::schedulerWeatherShutdownDelay()));
    }

    // forward weather state
    Q_EMIT newWeatherStatus(status);
}

void SchedulerProcess::startShutdownDueToWeather()
{
    if (activeJob() && Options::schedulerWeather() && (moduleState()->weatherStatus() == ISD::Weather::WEATHER_ALERT &&
            moduleState()->schedulerState() != Ekos::SCHEDULER_IDLE &&
            moduleState()->schedulerState() != Ekos::SCHEDULER_SHUTDOWN))
    {
        // Abort current job but keep it in the queue. Release it as the active job, so
        // that it is evaluated again against its constraints before it can restart.
        if (activeJob())
        {
            stopCurrentJobAction();
            activeJob()->setState(SCHEDJOB_IDLE);
            moduleState()->setActiveJob(nullptr);
            Q_EMIT updateJobTable();
        }

        // Park mount, dome, etc. but don't exit completely
        // Set up preemptive shutdown with the grace period window to wait for weather to improve
        QDateTime wakeupTime = SchedulerModuleState::getLocalTime().addSecs(Options::schedulerWeatherGracePeriod() * 60);
        moduleState()->setWeatherGracePeriodActive(true);
        moduleState()->enablePreemptiveShutdown(wakeupTime);

        if (Options::schedulerWeatherGracePeriod() == 0)
            appendLogText(i18n("Observatory scheduled for soft shutdown. Monitoring weather indefinitely until safety improves."));
        else
            appendLogText(i18n("Observatory scheduled for soft shutdown until safety improves or until %1.",
                               wakeupTime.toString()));

        // Schedule wakeup after grace period expires
        int const gracePeriodSeconds = Options::schedulerWeatherGracePeriod() * 60;
        moduleState()->setupNextIteration(RUN_WAKEUP,
                                          std::lround(((gracePeriodSeconds + 1) * 1000) / KStarsData::Instance()->clock()->scale()));

        // Initiate shutdown procedure
        Q_EMIT schedulerSleeping(true, true);
        moduleState()->setShutdownState(SHUTDOWN_IDLE);
        checkShutdownState();
    }
}

void SchedulerProcess::checkStartupProcedure()
{
    if (checkStartupState() == false)
        QTimer::singleShot(1000, this, &SchedulerProcess::checkStartupProcedure);
}

void SchedulerProcess::checkShutdownProcedure()
{
    if (checkShutdownState())
    {
        // shutdown completed
        if (moduleState()->shutdownState() == SHUTDOWN_COMPLETE)
        {
            appendLogText(i18n("Manual shutdown procedure completed successfully."));
            // Stop Ekos
            if (Options::stopEkosAfterShutdown())
                stopEkos();
        }
        else if (moduleState()->shutdownState() == SHUTDOWN_ERROR)
            appendLogText(i18n("Manual shutdown procedure terminated due to errors."));

        moduleState()->setShutdownState(SHUTDOWN_IDLE);
    }
    else
        // If shutdown procedure is not finished yet, let's check again in 1 second.
        QTimer::singleShot(1000, this, &SchedulerProcess::checkShutdownProcedure);

}

SkyPoint SchedulerProcess::mountCoords()
{
    QVariant var = mountInterface()->property("equatorialCoords");

    // result must be two double values
    if (var.isValid() == false || var.canConvert<QList<double >> () == false)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << "Warning: reading equatorial coordinates received an unexpected value:" << var;
        return SkyPoint();
    }
    // check if we received exactly two values
    const QList<double> coords = var.value<QList<double >> ();
    if (coords.size() != 2)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << "Warning: reading equatorial coordinates received" << coords.size() <<
                                             "instead of 2 values: " << coords;
        return SkyPoint();
    }

    return SkyPoint(coords[0], coords[1]);
}

bool SchedulerProcess::mountIdleIsOutdated()
{
    QVariant const currentStatus = mountInterface()->property("status");
    if (!currentStatus.isValid() || currentStatus.toInt() == ISD::Mount::MOUNT_IDLE)
        return false;

    qCDebug(KSTARS_EKOS_SCHEDULER) << "Ignoring an outdated idle report, the mount is now"
                                   << ISD::Mount::getMountStatusString(static_cast<ISD::Mount::Status>(currentStatus.toInt()));
    return true;
}

bool SchedulerProcess::switchTrackingOnAtTarget()
{
    // Some mounts (e.g. OnStep once tracking has been switched off) end a goto at the target without tracking.
    // The slewing stage waits for tracking and restarts the slew when the mount is idle, so such a slew was
    // restarted forever. If the mount stopped at the target, switch tracking on once and wait for it instead.
    // Tracking is not switched on before the slew: a mount tracking at its home position (pier side unknown)
    // makes the meridian flip check plan a flip there.
    constexpr int trackingWaitSecs = 10;
    constexpr double targetToleranceDeg = 1.0;

    if (activeJob() == nullptr)
        return false;

    if (m_slewTrackingRequested)
    {
        if (m_slewTrackingRequestTime.secsTo(SchedulerModuleState::getLocalTime()) < trackingWaitSecs)
            return true;
        appendLogText(i18n("Warning: job '%1': the mount didn't start tracking.", activeJob()->getName()));
        m_slewTrackingRequested = false;
        return false;
    }

    const SkyPoint position = mountCoords();
    if (position.ra().Degrees() == 0 && position.dec().Degrees() == 0)
        return false;
    if (position.angularDistanceTo(&m_slewTarget).Degrees() > targetToleranceDeg)
        return false;

    QDBusReply<bool> const trackingReply = mountInterface()->call(QDBus::AutoDetect, "setTracking", true);
    if (!trackingReply.isValid() || !trackingReply.value())
        return false;

    m_slewTrackingRequested = true;
    m_slewTrackingRequestTime = SchedulerModuleState::getLocalTime();
    appendLogText(i18n("Job '%1': the mount reached the target without tracking, switching tracking on.",
                       activeJob()->getName()));
    return true;
}

bool SchedulerProcess::isMountParked()
{
    if (mountInterface().isNull())
        return false;
    // First check if the mount is able to park - if it isn't, getParkingStatus will reply PARKING_ERROR and status won't be clear
    //QDBusReply<bool> const parkCapableReply = mountInterface->call(QDBus::AutoDetect, "canPark");
    QVariant canPark = mountInterface()->property("canPark");
    qCDebug(KSTARS_EKOS_SCHEDULER) << "Mount can park:" << (!canPark.isValid() ? "invalid" : (canPark.toBool() ? "T" : "F"));

    if (canPark.isValid() == false)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: mount canPark request received DBUS error: %1").arg(
                                              mountInterface()->lastError().type());
        manageConnectionLoss();
        return false;
    }
    else if (canPark.toBool() == true)
    {
        // If it is able to park, obtain its current status
        //QDBusReply<int> const mountReply  = mountInterface->call(QDBus::AutoDetect, "getParkingStatus");
        QVariant parkingStatus = mountInterface()->property("parkStatus");
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Mount parking status" << (!parkingStatus.isValid() ? -1 : parkingStatus.toInt());

        if (parkingStatus.isValid() == false)
        {
            qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: mount parking status property is invalid %1.").arg(
                                                  mountInterface()->lastError().type());
            manageConnectionLoss();
            return false;
        }

        // Deduce state of mount - see getParkingStatus in mount.cpp
        switch (static_cast<ISD::ParkStatus>(parkingStatus.toInt()))
        {
            //            case Mount::PARKING_OK:     // INDI switch ok, and parked
            //            case Mount::PARKING_IDLE:   // INDI switch idle, and parked
            case ISD::PARK_PARKED:
                return true;

            //            case Mount::UNPARKING_OK:   // INDI switch idle or ok, and unparked
            //            case Mount::PARKING_ERROR:  // INDI switch error
            //            case Mount::PARKING_BUSY:   // INDI switch busy
            //            case Mount::UNPARKING_BUSY: // INDI switch busy
            default:
                return false;
        }
    }
    // If the mount is not able to park, consider it not parked
    return false;
}



GuideState SchedulerProcess::getGuidingStatus()
{
    QVariant guideStatus = guideInterface()->property("status");
    Ekos::GuideState gStatus = static_cast<Ekos::GuideState>(guideStatus.toInt());

    return gStatus;
}

const QString &SchedulerProcess::profile() const
{
    return moduleState()->currentProfile();
}

void SchedulerProcess::setProfile(const QString &newProfile)
{
    moduleState()->setCurrentProfile(newProfile);
}

QString SchedulerProcess::currentJobName()
{
    auto job = moduleState()->activeJob();
    return ( job != nullptr ? job->getName() : QString() );
}

QString SchedulerProcess::currentJobJson()
{
    auto job = moduleState()->activeJob();
    if( job != nullptr )
    {
        return QString( QJsonDocument( job->toJson() ).toJson() );
    }
    else
    {
        return QString();
    }
}

QString SchedulerProcess::jsonJobs()
{
    return QString( QJsonDocument( moduleState()->getJSONJobs() ).toJson() );
}

QStringList SchedulerProcess::logText()
{
    return moduleState()->logText();
}

bool SchedulerProcess::isDomeParked()
{
    if (domeInterface().isNull())
        return false;

    QVariant parkingStatus = domeInterface()->property("parkStatus");
    qCDebug(KSTARS_EKOS_SCHEDULER) << "Dome parking status" << (!parkingStatus.isValid() ? -1 : parkingStatus.toInt());

    if (parkingStatus.isValid() == false)
    {
        qCCritical(KSTARS_EKOS_SCHEDULER) << QString("Warning: dome parkStatus request received DBUS error: %1").arg(
                                              mountInterface()->lastError().type());
        if (!manageConnectionLoss())
            parkingStatus = ISD::PARK_ERROR;
    }

    ISD::ParkStatus status = static_cast<ISD::ParkStatus>(parkingStatus.toInt());

    return status == ISD::PARK_PARKED;
}

void SchedulerProcess::simClockScaleChanged(float newScale)
{
    if (moduleState()->currentlySleeping())
    {
        QTime const remainingTimeMs = QTime::fromMSecsSinceStartOfDay(std::lround(static_cast<double>
                                      (moduleState()->iterationTimer().remainingTime())
                                      * KStarsData::Instance()->clock()->scale()
                                      / newScale));
        appendLogText(i18n("Sleeping for %1 on simulation clock update until next observation job is ready...",
                           remainingTimeMs.toString("hh:mm:ss")));
        moduleState()->iterationTimer().stop();
        moduleState()->iterationTimer().start(remainingTimeMs.msecsSinceStartOfDay());
    }
    moduleState()->tickleTimer().stop();
}

void SchedulerProcess::simClockTimeChanged()
{
    moduleState()->calculateDawnDusk();

    // If the Scheduler is not running, reset all jobs and re-evaluate from a new current start point
    if (SCHEDULER_RUNNING != moduleState()->schedulerState())
        startJobEvaluation();
}

void SchedulerProcess::setINDICommunicationStatus(CommunicationStatus status)
{
    qCDebug(KSTARS_EKOS_SCHEDULER) << "Scheduler INDI status is" << status;

    moduleState()->setIndiCommunicationStatus(status);
}

void SchedulerProcess::setEkosCommunicationStatus(CommunicationStatus status)
{
    qCDebug(KSTARS_EKOS_SCHEDULER) << "Scheduler Ekos status is" << status;

    moduleState()->setEkosCommunicationStatus(status);
}



void SchedulerProcess::checkInterfaceReady(QDBusInterface * iface)
{
    if (iface == mountInterface())
    {
        if (mountInterface()->property("canPark").isValid())
            moduleState()->setMountReady(true);
    }
    else if (iface == capInterface())
    {
        if (capInterface()->property("canPark").isValid())
            moduleState()->setCapReady(true);
    }
    else if (iface == observatoryInterface())
    {
        QVariant status = observatoryInterface()->property("status");
        if (status.isValid())
            setWeatherStatus(static_cast<ISD::Weather::Status>(status.toInt()));
    }
    else if (iface == weatherInterface())
    {
        QVariant status = weatherInterface()->property("status");
        if (status.isValid())
            setWeatherStatus(static_cast<ISD::Weather::Status>(status.toInt()));
    }
    else if (iface == domeInterface())
    {
        if (domeInterface()->property("canPark").isValid())
            moduleState()->setDomeReady(true);
    }
    else if (iface == captureInterface())
    {
        if (captureInterface()->property("coolerControl").isValid())
            moduleState()->setCaptureReady(true);
    }
    // communicate state to UI
    Q_EMIT interfaceReady(iface);
}

void SchedulerProcess::registerNewModule(const QString &name)
{
    qCDebug(KSTARS_EKOS_SCHEDULER) << "Registering new Module (" << name << ")";

    if (name == "Focus")
    {
        delete focusInterface();
        setFocusInterface(new QDBusInterface(kstarsInterfaceString, focusPathString, focusInterfaceString,
                                             QDBusConnection::sessionBus(), this));
        connect(focusInterface(), SIGNAL(newStatus(Ekos::FocusState, const QString)), this,
                SLOT(setFocusStatus(Ekos::FocusState, const QString)), Qt::UniqueConnection);
    }
    else if (name == "Capture")
    {
        delete captureInterface();
        setCaptureInterface(new QDBusInterface(kstarsInterfaceString, capturePathString, captureInterfaceString,
                                               QDBusConnection::sessionBus(), this));

        connect(captureInterface(), SIGNAL(ready()), this, SLOT(syncProperties()));
        connect(captureInterface(), SIGNAL(newStatus(Ekos::CaptureState, const QString, int)), this,
                SLOT(setCaptureStatus(Ekos::CaptureState, const QString)), Qt::UniqueConnection);
        connect(captureInterface(), SIGNAL(captureComplete(QVariantMap, const QString)), this, SLOT(checkAlignment(QVariantMap,
                const QString)),
                Qt::UniqueConnection);
        checkInterfaceReady(captureInterface());
    }
    else if (name == "Mount")
    {
        delete mountInterface();
        setMountInterface(new QDBusInterface(kstarsInterfaceString, mountPathString, mountInterfaceString,
                                             QDBusConnection::sessionBus(), this));

        connect(mountInterface(), SIGNAL(ready()), this, SLOT(syncProperties()));
        connect(mountInterface(), SIGNAL(newStatus(ISD::Mount::Status)), this, SLOT(setMountStatus(ISD::Mount::Status)),
                Qt::UniqueConnection);

        checkInterfaceReady(mountInterface());
    }
    else if (name == "Align")
    {
        delete alignInterface();
        setAlignInterface(new QDBusInterface(kstarsInterfaceString, alignPathString, alignInterfaceString,
                                             QDBusConnection::sessionBus(), this));
        connect(alignInterface(), SIGNAL(newStatus(Ekos::AlignState)), this, SLOT(setAlignStatus(Ekos::AlignState)),
                Qt::UniqueConnection);
    }
    else if (name == "Guide")
    {
        delete guideInterface();
        setGuideInterface(new QDBusInterface(kstarsInterfaceString, guidePathString, guideInterfaceString,
                                             QDBusConnection::sessionBus(), this));
        connect(guideInterface(), SIGNAL(newStatus(Ekos::GuideState)), this,
                SLOT(setGuideStatus(Ekos::GuideState)), Qt::UniqueConnection);
    }
    else if (name == "Observatory")
    {
        delete observatoryInterface();
        setObservatoryInterface(new QDBusInterface(kstarsInterfaceString, observatoryPathString, observatoryInterfaceString,
                                QDBusConnection::sessionBus(), this));
        connect(observatoryInterface(), SIGNAL(newStatus(ISD::Weather::Status)), this,
                SLOT(setWeatherStatus(ISD::Weather::Status)), Qt::UniqueConnection);
        checkInterfaceReady(observatoryInterface());
    }
}

void SchedulerProcess::registerNewDevice(const QString &name, int interface)
{
    Q_UNUSED(name)

    if (interface & INDI::BaseDevice::DOME_INTERFACE)
    {
        QList<QVariant> dbusargs;
        dbusargs.append(INDI::BaseDevice::DOME_INTERFACE);
        QDBusReply<QStringList> paths = indiInterface()->callWithArgumentList(QDBus::AutoDetect, "getDevicesPaths",
                                        dbusargs);
        if (paths.error().type() == QDBusError::NoError && !paths.value().isEmpty())
        {
            // Select last device in case a restarted caused multiple instances in the tree
            setDomePathString(paths.value().last());
            delete domeInterface();
            setDomeInterface(new QDBusInterface(kstarsInterfaceString, domePathString,
                                                domeInterfaceString,
                                                QDBusConnection::sessionBus(), this));
            connect(domeInterface(), SIGNAL(ready()), this, SLOT(syncProperties()));
            checkInterfaceReady(domeInterface());
        }
    }

    if (interface & INDI::BaseDevice::DUSTCAP_INTERFACE)
    {
        QList<QVariant> dbusargs;
        dbusargs.append(INDI::BaseDevice::DUSTCAP_INTERFACE);
        QDBusReply<QStringList> paths = indiInterface()->callWithArgumentList(QDBus::AutoDetect, "getDevicesPaths",
                                        dbusargs);
        if (paths.error().type() == QDBusError::NoError && !paths.value().isEmpty())
        {
            // Select last device in case a restarted caused multiple instances in the tree
            setDustCapPathString(paths.value().last());
            delete capInterface();
            setCapInterface(new QDBusInterface(kstarsInterfaceString, dustCapPathString,
                                               dustCapInterfaceString,
                                               QDBusConnection::sessionBus(), this));
            connect(capInterface(), SIGNAL(ready()), this, SLOT(syncProperties()));
            checkInterfaceReady(capInterface());
        }
    }
}

bool SchedulerProcess::createJobSequence(XMLEle * root, const QString &prefix, const QString &outputDir)
{
    if (SchedulerUtils::writeJobSequence(root, prefix, outputDir).isEmpty())
    {
        QString message = i18n("Unable to write to file %1", QString("%1/%2.esq").arg(outputDir, prefix));
        KSNotification::sorry(message, i18n("Could Not Open File"));
        return false;
    }

    return true;
}

XMLEle *SchedulerProcess::getSequenceJobRoot(const QString &filename) const
{
    QFile sFile;
    sFile.setFileName(filename);

    if (!sFile.open(QIODevice::ReadOnly))
    {
        KSNotification::sorry(i18n("Unable to open file %1", sFile.fileName()),
                              i18n("Could Not Open File"));
        return nullptr;
    }

    LilXML *xmlParser = newLilXML();
    char errmsg[MAXRBUF];
    XMLEle *root = nullptr;
    char c;

    while (sFile.getChar(&c))
    {
        root = readXMLEle(xmlParser, c, errmsg);

        if (root)
            break;
    }

    delLilXML(xmlParser);
    sFile.close();
    return root;
}



bool SchedulerProcess::canCountCaptures(const SchedulerJob &job)
{
    QList<QSharedPointer<SequenceJob >> seqjobs;
    bool hasAutoFocus = false;
    SchedulerJob tempJob = job;
    if (SchedulerUtils::loadSequenceQueue(tempJob.getSequenceFile().toLocalFile(), &tempJob, seqjobs, hasAutoFocus,
                                          nullptr) == false)
        return false;

    for (auto oneSeqJob : seqjobs)
    {
        if (oneSeqJob->getUploadMode() == ISD::Camera::UPLOAD_REMOTE)
            return false;
    }
    return true;
}

void SchedulerProcess::updateCompletedJobsCount(bool forced)
{
    // Reentrancy guard: QCoreApplication::processEvents() called further below can dispatch
    // timer events that re-enter evaluateJobs() → updateCompletedJobsCount() while the outer
    // call is still iterating over moduleState()->jobs(). A re-entrant call would walk a live
    // container that may be mutated, which is undefined behaviour. We make the nested call a
    // no-op instead; it will be re-run naturally on the next scheduler iteration.
    if (m_updatingJobCount)
        return;
    m_updatingJobCount = true;
    const auto countGuard = qScopeGuard([this]
    {
        m_updatingJobCount = false;
        if (!m_pendingCaptureStatus.isEmpty())
        {
            QTimer::singleShot(0, this, [this]()
            {
                const auto pending = m_pendingCaptureStatus;
                m_pendingCaptureStatus.clear();
                for (const auto &update : pending)
                    setCaptureStatus(update.first, update.second);
            });
        }
    });

    /* Use a temporary map in order to limit the number of file searches */
    CapturedFramesMap newFramesCount;

    // Per-call directory listing cache: one readdir per capture directory instead of one
    // per sequence job. Loading an ESL with many jobs sharing a capture folder used to
    // re-scan that folder N*M times, which on slow storage could freeze the UI and on a
    // constrained host trigger swap thrash severe enough to stall the whole OS.
    QHash<QString, QStringList> dirCache;

    /* FIXME: Capture storage cache is refreshed too often, feature requires rework. */

    /* Check if one job is idle or requires evaluation - if so, force refresh */
    forced |= std::any_of(moduleState()->jobs().begin(),
                          moduleState()->jobs().end(), [](SchedulerJob * oneJob) -> bool
    {
        SchedulerJobStatus const state = oneJob->getState();
        return state == SCHEDJOB_IDLE || state == SCHEDJOB_EVALUATION;});

    /* If update is forced, clear the frame map */
    if (forced)
        moduleState()->capturedFramesCount().clear();

    /* Enumerate SchedulerJobs to count captures that are already stored */
    for (SchedulerJob *oneJob : moduleState()->jobs())
    {
        // This is like newFramesCount, but reset on every job.
        // It is useful for properly calling addProgress().
        CapturedFramesMap newJobFramesCount;

        QList<QSharedPointer<SequenceJob >> seqjobs;
        bool hasAutoFocus = false;

        //oneJob->setLightFramesRequired(false);
        /* Look into the sequence requirements, bypass if invalid */
        if (SchedulerUtils::loadSequenceQueue(oneJob->getSequenceFile().toLocalFile(), oneJob, seqjobs, hasAutoFocus,
                                              this) == false)
        {
            appendLogText(i18n("Warning: job '%1' has inaccessible sequence '%2', marking invalid.", oneJob->getName(),
                               oneJob->getSequenceFile().toLocalFile()));
            oneJob->setState(SCHEDJOB_INVALID);
            continue;
        }

        oneJob->clearProgress();
        /* Enumerate the SchedulerJob's SequenceJobs to count captures stored for each */
        for (auto oneSeqJob : seqjobs)
        {
            /* Only consider captures stored on client (Ekos) side */
            /* FIXME: ask the remote for the file count */
            if (oneSeqJob->getUploadMode() == ISD::Camera::UPLOAD_REMOTE)
                continue;

            /* FIXME: this signature path is incoherent when there is no filter wheel on the setup - bugfix should be elsewhere though */
            QString const signature = oneSeqJob->getSignature();

            /* If signature was processed during this run, keep it */
            if (newFramesCount.constEnd() != newFramesCount.constFind(signature))
            {
                if (newJobFramesCount.constEnd() == newJobFramesCount.constFind(signature))
                {
                    // Even though we've seen this before, we haven't seen it for this SchedulerJob.
                    const int count = newFramesCount.constFind(signature).value();
                    newJobFramesCount[signature] = count;
                    oneJob->addProgress(count, oneSeqJob);
                }
                continue;
            }
            int count = 0;

            CapturedFramesMap::const_iterator const earlierRunIterator =
                moduleState()->capturedFramesCount().constFind(signature);

            if (moduleState()->capturedFramesCount().constEnd() != earlierRunIterator)
                // If signature was processed during an earlier run, use the earlier count.
                count = earlierRunIterator.value();
            else
                // else recount captures already stored
                count =  PlaceholderPath::getCompletedFiles(signature, dirCache);

            newFramesCount[signature] = count;
            newJobFramesCount[signature] = count;
            oneJob->addProgress(count, oneSeqJob);
        }

        // determine whether we need to continue capturing, depending on captured frames
        SchedulerUtils::updateLightFramesRequired(oneJob, seqjobs, newFramesCount);

        // Keep paint/timer events flowing so a long scan on slow storage does not look
        // like a frozen UI. ExcludeUserInputEvents guards against re-entrant user actions
        // mutating the job list mid-iteration.
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }

    moduleState()->setCapturedFramesCount(newFramesCount);

    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Frame map summary:";
        CapturedFramesMap::const_iterator it = moduleState()->capturedFramesCount().constBegin();
        for (; it != moduleState()->capturedFramesCount().constEnd(); it++)
            qCDebug(KSTARS_EKOS_SCHEDULER) << " " << it.key() << ':' << it.value();
    }
}

SchedulerJob *SchedulerProcess::activeJob()
{
    return  moduleState()->activeJob();
}

void SchedulerProcess::updateSafetyMonitorConnection()
{
    // Read the current connection string from settings
    QString connectionString = Options::schedulerSafetyMonitorConnectionString();

    // If weather monitoring is disabled, nothing to update
    if (!Options::schedulerWeather())
    {
        qCDebug(KSTARS_EKOS_SCHEDULER) << "Weather monitoring is disabled, skipping safety monitor update";
        return;
    }

    // If we don't have a standalone safety monitor yet, initialize it if connection string is provided
    if (m_StandaloneSafetyMonitor == nullptr && !connectionString.isEmpty())
    {
        m_StandaloneSafetyMonitor = new SchedulerSafetyMonitor(this);
        connect(m_StandaloneSafetyMonitor, &SchedulerSafetyMonitor::newSafetyStatus, this, &SchedulerProcess::setSafetyStatus);
        connect(m_StandaloneSafetyMonitor, &SchedulerSafetyMonitor::newLog, this, &SchedulerProcess::appendLogText);
        m_StandaloneSafetyMonitor->initStandaloneSafetyMonitor(connectionString);
        appendLogText(i18n("Safety monitor initialized with connection string: %1", connectionString));
    }
    // If we have a standalone safety monitor, update its connection
    else if (m_StandaloneSafetyMonitor != nullptr)
    {
        m_StandaloneSafetyMonitor->updateConnectionString(connectionString);
    }
}

void SchedulerProcess::printStates(const QString &label)
{
    qCDebug(KSTARS_EKOS_SCHEDULER) <<
                                   QString("%1 %2 %3%4 %5 %6 %7 %8 %9\n")
                                   .arg(label)
                                   .arg(timerStr(moduleState()->timerState()))
                                   .arg(getSchedulerStatusString(moduleState()->schedulerState()))
                                   .arg((moduleState()->timerState() == RUN_JOBCHECK && activeJob() != nullptr) ?
                                        QString("(%1 %2)").arg(SchedulerJob::jobStatusString(activeJob()->getState()))
                                        .arg(SchedulerJob::jobStageString(activeJob()->getStage())) : "")
                                   .arg(ekosStateString(moduleState()->ekosState()))
                                   .arg(indiStateString(moduleState()->indiState()))
                                   .arg(startupStateString(moduleState()->startupState()))
                                   .arg(shutdownStateString(moduleState()->shutdownState()))
                                   .arg(parkWaitStateString(moduleState()->parkWaitState())).toLatin1().data();
    for (auto j : moduleState()->jobs())
        qCDebug(KSTARS_EKOS_SCHEDULER) << QString("job %1 %2\n").arg(j->getName()).arg(SchedulerJob::jobStatusString(
                                           j->getState())).toLatin1().data();
}

void SchedulerProcess::showStartupQueueFailurePopup()
{
    // Only show once per failure cycle
    if (m_startupQueueFailurePopupShown)
        return;

    m_startupQueueFailurePopupShown = true;

    QString errorMessage = m_lastStartupQueueError.isEmpty()
                           ? i18n("Unknown error occurred during startup queue execution.")
                           : m_lastStartupQueueError;

    KSMessageBox::Instance()->sorry(i18n("Startup Queue Failed"),
                                    i18n("The scheduler startup queue has failed:\n\n%1\n\n"
         "The scheduler has been stopped. Please check the log for details "
         "and correct the issue before restarting.", errorMessage), 30);
}

void SchedulerProcess::resetLatchedStartupErrorIfQueuesDisabled()
{
    // If startup queues are disabled in options, clear the latched error
    // This allows users to retry after disabling a problematic queue
    if (!Options::schedulerStartupEnabled())
    {
        m_lastStartupQueueError.clear();
        m_startupQueueFailurePopupShown = false;
    }
}

// Get the optical train name from the capture interface
QString SchedulerProcess::getOpticalTranName()
{
    QDBusInterface *capture = captureInterface();
    if (!capture)
        return QString();

    return capture->property("opticalTrain").toString();
}


} // Ekos namespace
