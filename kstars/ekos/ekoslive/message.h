/*
    SPDX-FileCopyrightText: 2018 Jasem Mutlaq <mutlaqja@ikarustech.com>

    Message Channel

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QtWebSockets/QWebSocket>
#include <functional>
#include <memory>

#include "ekos/ekos.h"
#include "ekos/align/polaralignmentassistant.h"
#include "ekos/manager.h"
#include "ekos/capture/sequencejob.h"
#include "catalogsdb.h"
#include "nodemanager.h"
#include "fitsviewer/pipeline/stackcontroller.h"
#include "fitsviewer/pipeline/channelblendoperation.h"
#include "fitsviewer/pipeline/stackmemoryestimator.h"
#include <QQueue>
#include <QPointF>
#include <QVector>
#include <QSet>
#include <QHash>
#include <QAtomicInt>

namespace EkosLive
{
class Message : public QObject
{
        Q_OBJECT

    public:
        explicit Message(Ekos::Manager *manager, QVector<QSharedPointer<NodeManager >> &nodeManagers);
        virtual ~Message() = default;

        bool isConnected() const;

        struct PendingProperty
        {
            QString device;
            QString name;
            bool operator == (const PendingProperty &other) const
            {
                return device == other.device && name == other.name;
            }
        };

        // Module Status Updates
        void updateMountStatus(const QJsonObject &status, bool throttle = false);
        void updateCaptureStatus(const QJsonObject &status);
        void updateFocusStatus(const QJsonObject &status);
        void updateGuideStatus(const QJsonObject &status);
        void updateDomeStatus(const QJsonObject &status);
        void updateCapStatus(const QJsonObject &status);
        void updateAlignStatus(const QJsonObject &status);

        /**
         * @brief sendDiagnosis Send a failure diagnosis report (ekos_diagnosis). Delivered even when no client is
         * attached, like notifications; clients that connect later get it from get_states or diagnosis_get.
         */
        void sendDiagnosis(const QJsonObject &report);
        /** @brief sendDiagnosisUpdate Send the progress of a diagnosis item (ekos_diagnosis_update). */
        void sendDiagnosisUpdate(const QJsonObject &update);

        // Send devices as they come
        /**
         * @brief sendEvent Send a notification to EkosLive. An alert is kept until the server has it, so that it also
         * arrives when the connection is down at that moment.
         * @param name Name of the event as in kstars.notifyrc, or another fixed name. Unlike the message it is not
         * translated, so the server can tell the events apart.
         */
        void sendEvent(const QString &name, const QString &message, KSNotification::EventSource source,
                       KSNotification::EventType event);
        /** @brief notificationPayload The payload of a notification (new_notification), dated now. */
        static QJsonObject notificationPayload(const QString &name, const QString &message,
                                               KSNotification::EventSource source, KSNotification::EventType event);
        void sendScopes();
        void sendDSLRLenses();
        void sendDrivers();
        void sendDevices();
        void sendTrains();
        void sendTrainProfiles();

        // Scheduler
        void sendSchedulerJobs();
        void sendSchedulerJobList(QJsonArray jobsList);
        void sendSchedulerStatus(const QJsonObject &status);

    Q_SIGNALS:
        void connected();
        void disconnected();
        void globalLogoutTriggered(const QUrl &url);
        void optionsUpdated();
        void resetPolarView();
        // Emitted when the native KStars livestacker starts (true) or stops (false)
        void liveStackingActiveChanged(bool active);
        // Emitted whenever a postprocess_* command has a fresh preview to send
        void postProcessPreviewReady(const QByteArray &jpeg, const QString &uuid, const QJsonObject &metadata);
        // Emitted when the native livestacker saved a stacked frame. Media sends it on to the online server
        // only when a client is watching there; see Media::sendLiveStackImage().
        void liveStackImageReady(const QImage &image, const QJsonObject &metadata);

    public Q_SLOTS:
        // Connection
        void sendConnection();
        void sendModuleState(const QString &name);
        void setPendingPropertiesEnabled(bool enabled);

        // Ekos
        void setEkosStatingStatus(Ekos::CommunicationStatus status);

        // INDI
        void setINDIStatus(Ekos::CommunicationStatus status);

        // Alignment
        void setAlignStatus(Ekos::AlignState newState);
        void setAlignSolution(const QVariantMap &solution);
        void sendAlignSettings(const QVariantMap &settings);

        // Guide
        void sendGuideSettings(const QVariantMap &settings);

        // Focus
        void sendFocusSettings(const QVariantMap &settings);

        // Mount
        void sendMountSettings(const QVariantMap &settings);

        // Mount Model
        void sendMountModelSettings(const QVariantMap &settings);

        // Dark Library
        void sendDarkLibrarySettings(const QVariantMap &settings);
        void sendDarkLibraryMasters();
        void sendDarkLibraryDefectSettings();

        //Scheduler
        void sendSchedulerSettings(const QVariantMap &settings);

        // Polar
        void setPAHStage(Ekos::PolarAlignmentAssistant::Stage stage);
        void setPAHMessage(const QString &message);
        void setPolarResults(QLineF correctionVector, double polarError, double azError, double altError);
        void setUpdatedErrors(double total, double az, double alt);
        void setPAHEnabled(bool enabled);
        void setBoundingRect(QRect rect, QSize view, double currentZoom);

        // Capture
        void sendCaptureSequence(const QJsonArray &sequenceArray);
        void sendPreviewLabel(const QString &preview);
        void sendCaptureSettings(const QVariantMap &settings);

        // Focus
        void autofocusAborted();

        // DSLR
        void requestDSLRInfo(const QString &cameraName);

        // Port Selection
        void requestPortSelection(bool show);

        // Trains
        void requestOpticalTrains(bool show);

        // Dialogs
        void sendDialog(const QJsonObject &message);
        void processDialogResponse(const QJsonObject &payload);

        void sendMosaicTiles(const QJsonObject &tiles);

        // Process properties
        void processNewProperty(INDI::Property prop);
        void processDeleteProperty(INDI::Property prop);
        void processUpdateProperty(INDI::Property prop);

        // Process message
        void processMessage(const QSharedPointer<ISD::GenericDevice> &device, const QString &message);

        // StellarSolver
        void sendStellarSolverProfiles();

        void sendManualRotatorStatus(double currentPA, double targetPA, double threshold);

        // Filter Offset
        void sendFilterOffsetProgress(int current, int total, const QString &status);
        void sendFilterOffsetCalculated(const QString &filter, int newOffset, int average);

        // AI Guider
        void sendAIGuideProgress(int current, int total, const QString &status);
        void sendAIGuideLog(const QString &message);
        void sendAIGuideComplete();

        // AI Guider Training
        void sendAIGuideTrainingProgress(const QString &message);
        void sendAIGuideTrainingComplete();
        void sendAIGuideTrainingError(const QString &error);

    private Q_SLOTS:

        // Connection
        void onConnected();
        void onDisconnected();

        // Communication
        void onTextReceived(const QString &);

    private:
        // Profiles
        void sendProfiles();
        void setProfileMapping(const QJsonObject &payload);
        void sendStates();

        // Capture
        void processCaptureCommands(const QString &command, const QJsonObject &payload);
        void sendTemperature(double value);

        // Mount
        void processMountCommands(const QString &command, const QJsonObject &payload);

        // Focus
        void processFocusCommands(const QString &command, const QJsonObject &payload);

        // Guide
        void processGuideCommands(const QString &command, const QJsonObject &payload);

        // Align
        void processAlignCommands(const QString &command, const QJsonObject &payload);

        // Mount Model
        void processMountModelCommands(const QString &command, const QJsonObject &payload);

        // Scheduler
        void processSchedulerCommands(const QString &command, const QJsonObject &payload);

        // Polar
        void processPolarCommands(const QString &command, const QJsonObject &payload);

        // Profile
        void processProfileCommands(const QString &command, const QJsonObject &payload);

        // Options
        void processOptionsCommands(const QString &command, const QJsonObject &payload);

        // Scopes
        void processScopeCommands(const QString &command, const QJsonObject &payload);

        // DSLRs
        void processDSLRCommands(const QString &command, const QJsonObject &payload);

        // Trains
        void processTrainCommands(const QString &command, const QJsonObject &payload);

        // Filter Manager commands
        void processFilterManagerCommands(const QString &command, const QJsonObject &payload);

        // Dark Library commands
        void processDarkLibraryCommands(const QString &command, const QJsonObject &payload);

        // Low-level Device commands
        void processDeviceCommands(const QString &command, const QJsonObject &payload);

        // Process Astronomy Library command
        void processAstronomyCommands(const QString &command, const QJsonObject &payload);

        // Apply a requested simulation date/time (Julian Date) to the SimClock.
        // Forces the clock out of realtime mode first, otherwise
        // SimClock::setUTC() silently ignores the request.
        void applySimulationTime(const KStarsDateTime &jd);

        // Process file commands
        void processFileCommands(const QString &command, const QJsonObject &payload);

        // Process Artificial Horizon commands
        void processArtificialHorizonCommands(const QString &command, const QJsonObject &payload);

        // LiveStacker commands
        void processLiveStackerCommands(const QString &command, const QJsonObject &payload);

        // Batch post-processing pipeline commands — drives one or more
        // StackController sessions directly, no FITSViewer/FITSTab involved. Multiple
        // sessions exist concurrently to support independent per-filter stacking (e.g.
        // Ha + OIII for a narrowband blend) — see postprocess_stack's "channels" and
        // postprocess_blend_channels.
        void processPostProcessCommands(const QString &command, const QJsonObject &payload);
        // Failure diagnosis: diagnosis_get, diagnosis_apply and diagnosis_mark. Handled before Ekos is started.
        void processDiagnosisCommands(const QString &command, const QJsonObject &payload);
        // Parses control points from a payload array of {"x":.., "y":..} objects.
        QVector<QPointF> parseCurvePoints(const QJsonArray &points) const;
        // Resolves payload["sessionId"] (defaulting to the single-session key used when
        // it's omitted) to an existing session, or null if none exists under that id.
        QSharedPointer<StackController> resolvePostProcessSession(const QJsonObject &payload) const;
        // Reads a weighted-input list for one output channel of postprocess_blend_channels
        // — an array of {"filter"/"sessionId": <id>, "weight": <number>} objects — and
        // resolves each named session's currently-stacked image. Returns an empty vector
        // (with `error` set) if any named session doesn't exist or has no stacked image.
        QVector<ChannelBlendOperation::WeightedInput> parseBlendInputs(const QJsonArray &inputs, QString &error) const;
        // Finds the calibration "session root" for an input directory — the common
        // ancestor of a target's Lights/Darks/Flats/Bias folders, however deep the
        // caller's own `directory` sits under one of them (Mono/Flats/HA,
        // NGC_3572/Light-Flats/H-Alpha, .../Light/OIII, ...). Walks up from
        // sourceDirectory looking for the first ancestor segment that's a recognized
        // calibration-type folder name (case-insensitive, singular or plural, and
        // hyphen/space/underscore-joined compounds like "Dark-Flats"/"Light-Flats") and
        // returns *that segment's own parent*. Falls back to sourceDirectory's immediate
        // parent (the old "sibling of the input directory" rule) if nothing recognized
        // turns up within a few levels — an unrecognized/custom layout still gets a
        // sane, if less consolidated, default. See isCalibrationTypeFolderName().
        QString pipelineSessionRootFor(const QString &sourceDirectory) const;
        // Resolves (and creates, if missing) the single shared "Output" directory for a
        // whole target — pipelineSessionRootFor(sourceDirectory) + "/Output" — used by
        // every auto-path generator below, so build_master/stack/save/blend_channels
        // calls against the same target (however differently nested their own input
        // directories are) all converge on one folder instead of scattering an "output"
        // subfolder under each individual input directory.
        QString pipelineOutputDirFor(const QString &sourceDirectory) const;
        // Same as pipelineOutputDirFor(), but starting from an already-resolved root
        // (e.g. one looked up in m_PostProcessSessionRoots for an existing session)
        // instead of re-deriving it from a directory — used by postprocess_save and
        // postprocess_blend_channels, which don't have a source `directory` of their own.
        QString pipelineOutputDirForRoot(const QString &root) const;
        // Auto-generates an output FITS path for postprocess_build_master when its
        // caller didn't supply an explicit outputPath: "<baseName>_<msec-timestamp>.fits"
        // in pipelineOutputDirFor(sourceDirectory). Timestamped (rather than a fixed
        // name) because multiple distinct masters legitimately come from the same
        // directory (e.g. matchExptime-filtered dark groups) — a fixed name would have
        // each overwrite the last.
        QString generatePipelineOutputPath(const QString &sourceDirectory, const QString &baseName) const;
        // Auto-generates the output FITS path for a completed postprocess_stack session,
        // an explicitly-saved postprocess_save, or a postprocess_blend_channels result —
        // deterministic (not timestamped): "light_master.fits", or
        // "light_master_<identity>.fits" when identity is non-empty — the per-channel
        // `filter` for a Mode A stack session, an explicit non-default `sessionId` for a
        // Mode B stack or a later postprocess_save (e.g. the "ha_600"/"ha_900"/"ha_final"
        // intermediate sessions a split-exposure merge uses, see "Split-exposure light
        // sequences" below — without this, every such intermediate would collide on the
        // same plain "light_master.fits" and clobber the last one's auto-save), or a
        // blend's `outputSessionId` (always used as identity there, since blend_channels'
        // own default, "blended", is already meaningful, unlike postprocess_stack Mode
        // B's meaningless internal default session key). Re-stacking/re-saving the same
        // directory/identity is expected to replace its master, the same "current best
        // result" semantics a session replacement in m_PostProcessSessions already has.
        QString generateStackOutputPath(const QString &sourceDirectory, const QString &identity) const;
        // Same as generateStackOutputPath(), but from an already-resolved root — see
        // pipelineOutputDirForRoot().
        QString generateStackOutputPathForRoot(const QString &root, const QString &identity) const;
        // Derives the auto-saved master path (see generateStackOutputPath()) for a session
        // whose in-memory stacked image has since been released — e.g. a
        // postprocess_blend_channels input after a previous successful blend called
        // FITSData::releaseStackedImage() on it. postprocess_blend_channels uses this to
        // transparently reload such an input from disk before blending again, instead of
        // failing with "has no stacked image yet". Empty if the session has no tracked
        // root in m_PostProcessSessionRoots. Filename follows the documented naming rule
        // exactly: light_master_<sessionId>.fits, or plain light_master.fits for the
        // internal default session key (the one case a Mode B stack auto-saves without an
        // identity — see "Auto-generated output paths" in the pipeline README).
        QString blendInputMasterPath(const QString &sessionId) const;
        // Records payload's "state" against its "sessionId" in m_LastPostProcessState
        // (for postprocess_get_state) before forwarding it as a normal
        // new_postprocess_state push — use for every postprocess_* response that
        // reports a session's state, not for the query response itself.
        void sendPostProcessState(const QJsonObject &state);
        // Human-readable label for a StackController::postProcessProgress signal, e.g.
        // "Red: Gradient correction" — just the bare stage name for a SINGLE/NONE
        // channel (the common mono-session case), where naming the channel would be
        // redundant noise.
        QString describePostProcessStage(StackChannel channel, const QString &stage) const;

        // Session memory (see "Memory" in the pipeline README). A session whose image
        // matches a file on disk — its auto-saved stack, a loaded master, or its last
        // postprocess_save — can be evicted when memory is short and is reloaded
        // from that file the next time a command needs it.
        void recordPostProcessBacking(const QString &sessionId, const QString &path);
        bool hasValidPostProcessBacking(const QString &sessionId) const;
        void touchPostProcessSession(const QString &sessionId);
        // Evict least recently used candidates until availability reaches needBytes (or
        // nothing evictable is left); sessions in keep are never evicted.
        void ensurePostProcessHeadroom(double needBytes, const QSet<QString> &keep);
        // Finished, unmodified sessions outside keep whose image can be reloaded from disk
        QVector<StackMemoryEstimator::EvictionCandidate> postProcessEvictionCandidates(const QSet<QString> &keep) const;
        // Memory the sessions outside keep would give back if evicted
        double evictablePostProcessBytes(const QSet<QString> &keep) const;
        void evictPostProcessSession(const QString &sessionId);
        // Reload evicted sessions from their backing files on a worker thread, then run
        // onReady on the GUI thread. Reports errors against busyKey.
        void reloadPostProcessSessions(const QVector<QPair<QString, QString>> &sessions, const QString &busyKey,
                                       const QString &command, const std::function<void()> &onReady);
        // Drop a session. One that is still stacking is cancelled first and kept alive
        // until its worker threads are done.
        void retirePostProcessSession(const QString &sessionId);
        // Stack pre-flight: evicts what's needed and returns the memory estimate for the
        // response, or an empty object (and has sent the error) when the stack can't fit.
        // channelStacks: channel stacks one session holds at once (positional RGB/RGBL);
        // concurrentSessions: sessions this request starts at once (filter-tagged mode),
        // which share the memory.
        QJsonObject preflightPostProcessStack(const QString &sessionId, const QStringList &directories,
                                              const StackData &params, int channelStacks, int concurrentSessions, bool &ok);

        // Filter Offset Builder commands
        void processFilterOffsetCommands(const QString &command, const QJsonObject &payload);
        void sendFilterOffsetSettings(const QVariantMap &settings);

        void sendLiveStackerProgress(bool ok, int sub, int total, double meanSNR, double minSNR, double maxSNR);
        void sendLiveStackerComplete();
        // Connected to FITSView::stackFrameSaved: emits liveStackImageReady for the saved stacked frame.
        void sendLiveStackerImage(int frameNumber, const QString &path);
        // Slot called for each captured frame when livestacking in looping mode.
        // Saves the full-resolution FITSData to stackingDirectory so the native LiveStacker can pick it up.
        void saveLiveStackerFrame(const QSharedPointer<Ekos::SequenceJob> &job, const QSharedPointer<FITSData> &data);
        // Slot called for each captured frame when livestacking in active-sequence mode.
        // Detects target or filter changes and restarts the stacker for the new job.
        void onLiveStackerJobChanged(const QSharedPointer<Ekos::SequenceJob> &job, const QSharedPointer<FITSData> &data);

        void dispatchDebounceQueue();

        KStarsDateTime getNextDawn();
        QJsonObject getRiseSetAltitudeDataForDay(SkyObject *oneObject, const KStarsDateTime &ut, GeoLocation *geo,
                const QDate &date);

        void sendResponse(const QString &command, const QJsonObject &payload);
        void sendResponse(const QString &command, const QJsonArray &payload);
        void sendResponse(const QString &command, const QString &payload);
        void sendResponse(const QString &command, bool payload);
        void sendEvent(const QString &command, const QJsonObject &payload);
        // Tell every client that a module is about to be stopped on request. stateCommand is its NEW_*_STATE command.
        void sendStopRequested(int stateCommand);

        void sendPendingProperties();

        typedef struct
        {
            int number_integer;
            uint number_unsigned_integer;
            double number_double;
            bool boolean;
            QString text;
            QUrl url;
            QSize size;
        } SimpleTypes;

        QObject *findObject(const QString &name);
        void invokeMethod(QObject *context, const QJsonObject &payload);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        bool parseArgument(QMetaType::Type type, const QVariant &arg, QMetaMethodArgument &genericArg, SimpleTypes &types);
#else
        bool parseArgument(QVariant::Type type, const QVariant &arg, QGenericArgument &genericArg, SimpleTypes &types);
#endif
        Ekos::Manager *m_Manager { nullptr };
        QVector < QSharedPointer < NodeManager >> m_NodeManagers;

        QMap < QString, QSet < QString >> m_PropertySubscriptions;
        QLineF correctionVector;
        QRect m_BoundingRect;
        QSize m_ViewSize;
        double m_CurrentZoom {100};

        QSet < PendingProperty > m_PendingProperties;
        QTimer m_PendingPropertiesTimer;
        QTimer m_DebouncedSend;
        QMap < QString, QVariantMap > m_DebouncedMap;

        // When each kind of throttled mount update was last sent, by its keys ("ra,de,..."
        // for coordinates, "meridianFlipText" for the flip countdown): one shared timestamp
        // let the countdown, sent every second, starve the coordinates.
        QHash < QString, QDateTime > m_MountThrottle;
        // The latest mount coordinates, sent or not, for clients that connect later.
        QJsonObject m_MountCoords;
        CatalogsDB::DBManager m_DSOManager;

        // LiveStacker
        QSharedPointer < FITSViewer > m_LiveStackerViewer;
        QVariantMap m_LiveStackerSettings;
        // True while livestacking in looping mode — each preview frame is saved to stackingDirectory
        bool m_LiveStackerLooping {false};
        // Track the target and filter currently being stacked so we can detect job changes
        // in active-sequence mode and restart the stacker for the new job.
        QString m_LiveStackerCurrentTarget;
        QString m_LiveStackerCurrentFilter;

        // Batch post-processing pipeline — separate from the
        // LiveStacker session above; no FITSViewer/FITSTab involved. Keyed by
        // "sessionId" (defaults to m_DefaultPostProcessSession when the caller omits
        // it, preserving single-session behavior for simple LRGB-in-one-call use) so
        // multiple filters (e.g. Ha + OIII) can be stacked independently and kept alive
        // concurrently for postprocess_blend_channels.
        QMap < QString, QSharedPointer < StackController>> m_PostProcessSessions;
        const QString m_DefaultPostProcessSession { QStringLiteral("default") };
        // The calibration "session root" (see pipelineSessionRootFor()) each stack
        // session was started from, keyed the same way m_PostProcessSessions is. Lets a
        // later postprocess_save (with no explicit outputPath) or postprocess_blend_channels
        // (which has no source directory of its own — only named sessions) find the same
        // shared "Output" folder a build_master/postprocess_stack call against this
        // target would have used, without needing the original directory again. A blend's
        // outputSessionId inherits its root from whichever input session has one.
        QHash < QString, QString > m_PostProcessSessionRoots;
        // The file each session's image is identical to, if any (see
        // recordPostProcessBacking()). Cleared by anything that changes the image.
        struct PostProcessBacking
        {
            QString path;
            QDateTime modified;
            qint64 size { 0 };
        };
        QHash < QString, PostProcessBacking > m_PostProcessBacking;
        // Sessions whose image was evicted and must be reloaded before use
        QSet < QString > m_EvictedPostProcessSessions;
        // Last use of each session, for evicting the least recently used first
        QHash < QString, qint64 > m_PostProcessLastUsed;
        qint64 m_PostProcessUseCounter { 0 };
        // Sessions dropped while still stacking, kept alive until their cancel completes
        QList < QSharedPointer < StackController >> m_RetiredPostProcessSessions;
        // crop/apply_*/save/build_master run on a worker thread (QtConcurrent) so they
        // don't block the GUI thread or the caller. A session id present here has an
        // operation in flight; a new command against it is rejected with "state":"busy"
        // instead of queued. build_master has no session of its own, so it's tracked
        // under the fixed key "build_master".
        QSet < QString > m_BusyPostProcessSessions;
        // Last new_postprocess_state payload sent for each session id (or
        // "build_master"), so postprocess_get_state can answer without waiting on a
        // push the caller might have missed (e.g. after a reconnect).
        QHash < QString, QJsonObject > m_LastPostProcessState;
        // Cancel flags for postprocess_* operations with no StackController session of
        // their own to call cancel() on — build_master (fixed key "build_master") and
        // blend_channels (keyed by outputSessionId, so independent concurrent blends
        // can each be stopped without affecting the others). postprocess_stop sets the
        // entry for its sessionId; the matching worker thread polls it between steps.
        // Entry removed once that job's QFutureWatcher::finished fires.
        QHash < QString, QSharedPointer < QAtomicInt>> m_PostProcessCancelFlags;

        typedef enum
        {
            North,
            East,
            South,
            West,
            All
        } Direction;

        // Throttle interval
        static const uint16_t THROTTLE_INTERVAL = 1000;
};

inline uint qHash(const Message::PendingProperty &key, uint seed = 0) noexcept
{
    return static_cast < uint > (qHash(key.device, seed) ^ qHash(key.name, seed));
}

}
