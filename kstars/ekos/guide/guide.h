/*
    SPDX-FileCopyrightText: 2012 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "ui_guide.h"
#include "guideinterface.h"
#include "guidediagnosis.h"
#include "ekos/ekos.h"
#include "indi/indicamera.h"
#include "indi/indimount.h"

#include <QTime>
#include <QTimer>
#include <QJsonObject>

#include <random>

class QProgressIndicator;
class QTabWidget;

class FITSView;
class FITSViewer;
class ScrollGraph;
class GuideView;

namespace Ekos
{
class OpsCalibration;
class OpsGuide;
class AIGuideProtocol;
class AIGuideWizard;
class OpsAIConfig;
class OpsDither;
class OpsGPG;
class InternalGuider;
class PHD2;
class LinGuider;
class DiagnosisManager;
class GuideStateWidget;
class ManualPulse;
class DarkProcessor;

/**
 * @class Guide
 * @short Performs calibration and autoguiding using an ST4 port or directly via the INDI driver. Can be used with the following external guiding applications:
 * PHD2
 * LinGuider
 *
 * @author Jasem Mutlaq
 * @version 1.4
 */
class Guide : public QWidget, public Ui::Guide
{
        Q_OBJECT
        Q_CLASSINFO("D-Bus Interface", "org.kde.kstars.Ekos.Guide")
        Q_PROPERTY(Ekos::GuideState status READ status NOTIFY newStatus)
        Q_PROPERTY(QStringList logText READ logText NOTIFY newLog)
        Q_PROPERTY(QString opticalTrain READ opticalTrain WRITE setOpticalTrain)
        Q_PROPERTY(QString camera READ camera)
        Q_PROPERTY(QString guider READ guider)
        Q_PROPERTY(double exposure READ exposure WRITE setExposure)
        Q_PROPERTY(QList<double> axisDelta READ axisDelta NOTIFY newAxisDelta)
        Q_PROPERTY(QList<double> axisSigma READ axisSigma NOTIFY newAxisSigma)

    public:
        Guide();
        ~Guide();

        enum GuiderStage
        {
            CALIBRATION_STAGE,
            GUIDE_STAGE
        };
        enum GuiderType
        {
            GUIDE_INTERNAL,
            GUIDE_PHD2,
            GUIDE_LINGUIDER
        };

        /** @defgroup GuideDBusInterface Ekos DBus Interface - Capture Module
             * Ekos::Guide interface provides advanced scripting capabilities to calibrate and guide a mount via a CCD camera.
            */

        /*@{*/

        /** DBUS interface function.
             * select the CCD device from the available CCD drivers.
             * @param device The CCD device name
             * @return Returns true if CCD device is found and set, false otherwise.
             */
        Q_SCRIPTABLE QString camera();

        /** DBUS interface function.
             * select the ST4 device from the available ST4 drivers.
             * @param device The ST4 device name
             * @return Returns true if ST4 device is found and set, false otherwise.
             */
        Q_SCRIPTABLE QString guider();

        Q_SCRIPTABLE double focalLength() const
        {
            return m_FocalLength;
        }
        Q_SCRIPTABLE double pixelSizeX() const
        {
            return ccdPixelSizeX;
        }

        /** DBUS interface function.
         * @brief connectGuider Establish connection to guider application. For internal guider, this always returns true.
         * @return True if successfully connected, false otherwise.
         */
        Q_SCRIPTABLE bool connectGuider();

        /** DBUS interface function.
         * @brief disconnectGuider Disconnect from guider application. For internal guider, this always returns true.
         * @return True if successfully disconnected, false otherwise.
         */
        Q_SCRIPTABLE bool disconnectGuider();

        /**
             * @brief getStatus Return guide module status
             * @return state of guide module from Ekos::GuideState
             */
        Q_SCRIPTABLE Ekos::GuideState status()
        {
            return m_State;
        }

        /** DBUS interface function.
             * Set CCD exposure value
             * @param value exposure value in seconds.
             */
        Q_SCRIPTABLE Q_NOREPLY void setExposure(double value);
        double exposure()
        {
            return guideExposure->value();
        }

        /** DBUS interface function.
             * Set calibration dark frame option. The options must be set before starting the calibration operation. If no options are set, the options loaded from the user configuration are used.
             * @param enable if true, a dark frame will be captured to subtract from the light frame.
             */
        Q_SCRIPTABLE Q_NOREPLY void setDarkFrameEnabled(bool enable);

        /** @}*/

        /**
         * @brief Add new Camera
         * @param device pointer to camera device.
         * @return True if added successfully, false if duplicate or failed to add.
        */
        bool setCamera(ISD::Camera *device);


        /**
         * @brief Add new Mount
         * @param device pointer to Mount device.
         * @return True if added successfully, false if duplicate or failed to add.
        */
        bool setMount(ISD::Mount *device);
        ISD::Mount *mount() const
        {
            return m_Mount;
        }

        /**
         * @brief Add new Guider
         * @param device pointer to Guider device.
         * @return True if added successfully, false if duplicate or failed to add.
        */
        bool setGuider(ISD::Guider *device);

        /**
         * @brief Add new Adaptive Optics
         * @param device pointer to AO device.
         * @return True if added successfully, false if duplicate or failed to add.
        */
        bool setAdaptiveOptics(ISD::AdaptiveOptics *device);

        void removeDevice(const QSharedPointer<ISD::GenericDevice> &device);
        void configurePHD2Camera();

        bool isDithering();
        void syncTelescopeInfo();
        void syncCameraInfo();

        /**
             * @brief clearLog As the name suggests
             */
        Q_SCRIPTABLE void clearLog();
        QStringList logText()
        {
            return m_LogText;
        }

        /**
             * @return Return current log text of guide module
             */
        QString getLogText()
        {
            return m_LogText.join("\n");
        }

        /**
             * @brief getStarPosition Return star center as selected by the user or auto-detected by KStars
             * @return QVector3D of starCenter. The 3rd parameter is used to store current bin settings and in unrelated to the star position.
             */
        QVector3D getStarPosition()
        {
            return starCenter;
        }

        // Tracking Box
        int getTrackingBoxSize()
        {
            return guideSquareSize->currentText().toInt();
        }

        GuideInterface *getGuiderInstance()
        {
            return m_GuiderInstance;
        }

        /**
         * @brief getAIGuide Access the AIGuideWizard wizard. Creates it if it doesn't exist.
         * @return pointer to AIGuideWizard
         */
        AIGuideWizard *getAIGuide();

        // Settings
        QVariantMap getAllSettings() const;
        void setAllSettings(const QVariantMap &settings);

        /**
         * @brief collectDiagnosisFacts What Guide knows now, for the calibration, guiding and dither diagnosis.
         */
        GuideFacts collectDiagnosisFacts() const;

        /**
         * @brief registerDiagnosis Register Guide and the actions behind its auto items with the diagnosis manager.
         */
        void registerDiagnosis(DiagnosisManager *manager);

    public Q_SLOTS:

        // Result of an EkosLive cloud training request: on success, save the returned weights and set
        // them as the active AI weights file so they auto-load on the next guide session.
        void updateTrainingWeight(bool success, const QJsonObject &result);

        /** DBUS interface function.
             * Start the autoguiding operation.
             * @return Returns true if guiding started successfully, false otherwise.
             */
        Q_SCRIPTABLE bool guide();

        // Used by AIGuideProtocol to disable pulses but keep the tracking loop (Free Drift)
        void setAIFreeDrift(bool enable)
        {
            m_AIFreeDrift = enable;
        }
        bool isAIFreeDrift() const
        {
            return m_AIFreeDrift;
        }

        // Used by AIGuideProtocol to pick the correct CaptureAfterPulses mode when firing
        // pulse-response test pulses: DontCaptureAfterPulses in streaming mode (frames
        // arrive automatically), StartCaptureAfterPulses otherwise (an explicit new
        // exposure must be requested) — matching the convention InternalGuider already
        // uses for regular guiding pulses.
        bool isStreamingGuide() const
        {
            return m_StreamingGuide;
        }

        /** DBUS interface function.
             * Stop any active calibration, guiding, or dithering operation
             * @return Returns true if operation is stopped successfully, false otherwise.
             */
        Q_SCRIPTABLE bool abort();

        /** DBUS interface function.
             * Start the calibration operation. Note that this will not start guiding automatically.
             * @return Returns true if calibration started successfully, false otherwise.
             */
        Q_SCRIPTABLE bool calibrate();

        /** DBUS interface function.
             * Clear calibration data. Next time any guide operation is performed, a calibration is first started.
             */
        Q_SCRIPTABLE Q_NOREPLY void clearCalibration();

        /** DBUS interface function.
             * @brief Hot-reload the AI Guider weights file from disk into the currently running
             *        guide session, without stopping guiding or recalibrating. Only effective
             *        when the Internal Guider is active and the AI algorithm (or Shadow Mode) is
             *        selected; otherwise a log message explains why nothing happened. Progress
             *        and failures are reported via the Guide log.
             */
        Q_SCRIPTABLE Q_NOREPLY void reloadAIWeights();

        /** DBUS interface function.
             * @brief dither Starts dithering process in a random direction restricted by the number of pixels specified in dither options
             * @return True if dither started successfully, false otherwise.
             */
        Q_SCRIPTABLE bool dither();

        /**
         * @brief Reset non guided dithering properties and initialize the random generator seed if not already done.
         *         Should be called in Guide::Guide() for initial seed initialization, and then every time to reset accumulated drift
         *        every time a capture task is completed or aborted.
         */
        void resetNonGuidedDither();

        /** DBUS interface function.
             * @brief suspend Suspend autoguiding
             * @return True if successful, false otherwise.
             */
        Q_SCRIPTABLE bool suspend();

        /** DBUS interface function.
             * @brief resume Resume autoguiding
             * @return True if successful, false otherwise.
             */
        Q_SCRIPTABLE bool resume();

        /** DBUS interface function.
             * Capture a guide frame
             * @return Returns true if capture command is sent successfully to INDI server.
             */
        Q_SCRIPTABLE bool capture();

        /** DBUS interface function.
             * Loop frames specified by the exposure control continuously until stopped.
             */
        Q_SCRIPTABLE Q_NOREPLY void loop();

        /** DBUS interface function.
             * Set guiding options. The options must be set before starting the guiding operation. If no options are set, the options loaded from the user configuration are used.
             * @param enable if true, it will select a subframe around the guide star depending on the boxSize size.
             */
        Q_SCRIPTABLE Q_NOREPLY void setSubFrameEnabled(bool enable);

        /** DBUS interface function.
             * Set guiding options. The options must be set before starting the guiding operation. If no options are set, the options loaded from the user configuration are used.
             * @param enable if true, it will select a subframe around the guide star depending on the boxSize size.
             */
        Q_SCRIPTABLE Q_NOREPLY void setAutoStarEnabled(bool enable);

        /** DBUS interface function.
             * Selects which guiding process to utilize for calibration & guiding.
             * @param type Type of guider process to use. 0 for internal guider, 1 for external PHD2, 2 for external lin_guider. Pass -1 to select default guider in options.
             * @return True if guiding is switched to the new requested type. False otherwise.
             */
        Q_SCRIPTABLE bool setGuiderType(int type);

        /** DBUS interface function.
         * @brief axisDelta returns the last immediate axis delta deviation in arcseconds. This is the deviation of locked star position when guiding started.
         * @return List of doubles. First member is RA deviation. Second member is DE deviation.
         */
        Q_SCRIPTABLE QList<double> axisDelta();

        /** DBUS interface function.
         * @brief axisSigma return axis sigma deviation in arcseconds RMS. This is the RMS deviation of locked star position when guiding started.
         * @return List of doubles. First member is RA deviation. Second member is DE deviation.
         */
        Q_SCRIPTABLE QList<double> axisSigma();

        /**
              * @brief checkCamera Check all CCD parameters and ensure all variables are updated to reflect the selected CCD
              * @param ccdNum CCD index number in the CCD selection combo box
              */
        void checkCamera();

        /**
             * @brief checkExposureValue This function is called by the INDI framework whenever there is a new exposure value. We use it to know if there is a problem with the exposure
             * @param targetChip Chip for which the exposure is undergoing
             * @param exposure numbers of seconds left in the exposure
             * @param expState State of the exposure property
             */
        void checkExposureValue(ISD::CameraChip *targetChip, double exposure, IPState expState);

        /**
             * @brief newFITS is called by the INDI framework whenever there is a new BLOB arriving
             */
        void processData(const QSharedPointer<FITSData> &data);

        // Aborts the current exposure, if one is ongoing.
        void abortExposure();

        // This Function will allow PHD2 to update the exposure values to the recommended ones.
        QString setRecommendedExposureValues(QList<double> values);

        // Append Log entry
        void appendLogText(const QString &);

        // Update Guide module status
        void setStatus(Ekos::GuideState newState);

        // Update Capture Module status
        void setCaptureStatus(Ekos::CaptureState newState);
        // Update Mount module status
        void setMountStatus(ISD::Mount::Status newState);
        void setMountCoords(const SkyPoint &position, ISD::Mount::PierSide pierSide, const dms &ha);

        // Update Pier Side
        void setPierSide(ISD::Mount::PierSide newSide);

        /**
         * @brief Receive plate-solved results from the Align module and, if the field has rotated
         * beyond the noise floor since the current guide calibration, clear that calibration so a
         * fresh one is measured on the next guide start. Works for both electronic rotator moves and
         * manual camera rotation, since both change the solved position angle.
         *
         * Scope: WITHIN-SESSION only. The baseline PA is established from plate solves during the
         * current session and is not persisted. Reusing a calibration stored in a previous session and
         * rotating between sessions is therefore NOT detected here (it re-baselines to the current
         * orientation on restore) - this matches the existing blind reuse behaviour and is a documented
         * follow-up (persist the calibration PA to cover it). The check always fails safe: with no
         * baseline/solve it does nothing.
         * @param orientation solved position angle (degrees). Other parameters are unused here.
         */
        void checkCalibrationRotation(double orientation, double ra, double dec, double pixscale);

        // Star Position
        void setStarPosition(const QVector3D &newCenter, bool updateNow);

        // Capture
        void setCaptureComplete();

        // Pulse both RA and DEC axes
        bool sendMultiPulse(GuideDirection ra_dir, int ra_msecs, GuideDirection dec_dir, int dec_msecs,
                            CaptureAfterPulses followWithCapture);
        // Pulse for one of the mount axes
        bool sendSinglePulse(GuideDirection dir, int msecs, CaptureAfterPulses followWithCapture);

        /**
             * @brief setDECSwap Change ST4 declination pulse direction. +DEC pulses increase DEC if swap is OFF. When on +DEC pulses result in decreasing DEC.
             * @param enable True to enable DEC swap. Off to disable it.
             */
        void setDECSwap(bool enable);


        /**
         * @brief updateSetting Update per-train and global setting
         * @param key Name of setting
         * @param value Value
         * @note per-train and global settings are updated. Changes are saved to database
         * and to disk immediately.
         */
        void updateSetting(const QString &key, const QVariant &value);

        /**
         * @brief saveGPGPeriod Persist the Predictive Guiding (GPG) periodic-error period length
         * learned during the current session into the active optical train, so it is retained
         * per mount/gear across sessions. No-op unless the internal guider is used with the GPG
         * algorithm and automatic period estimation enabled.
         */
        void saveGPGPeriod();

        //plot slots
        void handleVerticalPlotSizeChange();
        void handleHorizontalPlotSizeChange();
        void clearGuideGraphs();
        void clearCalibrationGraphs();
        void slotAutoScaleGraphs();
        void buildTarget();
        void guideHistory();
        void setLatestGuidePoint(bool isChecked);

        void updateDirectionsFromPHD2(const QString &mode);

        void guideAfterMeridianFlip();

        // Trains
        QString opticalTrain() const
        {
            return opticalTrainCombo->currentText();
        }
        void setOpticalTrain(const QString &value)
        {
            opticalTrainCombo->setCurrentText(value);
        }

    protected Q_SLOTS:
        void updateCCDBin(int index);

        /**
                * @brief processCCDNumber Process number properties arriving from CCD. Currently, binning changes are processed.
                * @param nvp pointer to number property.
                */
        void updateProperty(INDI::Property prop);

        /**
             * @brief setTrackingStar Gets called when the user select a star in the guide frame
             * @param x X coordinate of star
             * @param y Y coordinate of star
             */
        void setTrackingStar(int x, int y);

        void saveDefaultGuideExposure();

        void updateTrackingBoxSize(int currentIndex);

        //void onXscaleChanged( int i );
        //void onYscaleChanged( int i );
        void onSettingsUpdated(int starDetectionIndex);
        void onEnableDirRA();
        void onEnableDirDEC();

        void setAxisDelta(double ra, double de);
        void setAxisSigma(double ra, double de);
        void setAxisPulse(double ra, double de);
        void setSNR(double snr);
        void calibrationUpdate(GuideInterface::CalibrationUpdateType type, const QString &message = QString(""), double dx = 0,
                               double dy = 0);

        void guideInfo(const QString &info);

        void processGuideOptions();
        void configSEPMultistarOptions();

        void onControlDirectionChanged();

        // Opens a file dialog to pick a trained AI weights JSON; applied at next guide start.
        void loadAIWeights();

        void showFITSViewer();

        void displayGuideView(bool enabled);

        void processCaptureTimeout();

        void nonGuidedDither();

    Q_SIGNALS:
        void newLog(const QString &text);
        void newStatus(Ekos::GuideState status);

        void newImage(const QSharedPointer<FITSView> &view);
        void newStarPixmap(QPixmap &);

        void trainChanged();

        // Sysid data ready to upload to EkosLive Cloud for training (forwarded from the AI wizard).
        void newTrainingData(const QJsonObject &sysidData);

        // Immediate deviations in arcsecs
        void newAxisDelta(double ra, double de);
        // Sigma deviations in arcsecs RMS
        void newAxisSigma(double ra, double de);

        void guideStats(double raError, double decError, int raPulse, int decPulse,
                        double snr, double skyBg, int numStars);

        void guideChipUpdated(ISD::CameraChip *);
        void settingsUpdated(const QVariantMap &settings);
        void driverTimedout(const QString &deviceName);

        // AI Guider signals mirrored from AIGuideWizard
        void newAIGuideProgress(int current, int total, const QString &status);
        void newAIGuideLog(const QString &message);
        void newAIGuideComplete();

        // AI Guider training signals
        void newAIGuideTrainingProgress(const QString &message);
        void newAIGuideTrainingComplete();
        void newAIGuideTrainingError(const QString &error);

    private:

        void resizeEvent(QResizeEvent *event) override;

        /**
             * @brief updateGuideParams Update the guider and frame parameters due to any changes in the mount and/or ccd frame
             */
        void updateGuideParams();

        /**
         * @brief check if the guiding chip of the camera should be used (if present)
         */
        void checkUseGuideHead();

        /**
             * @brief syncTrackingBoxPosition Sync the tracking box to the current selected star center
             */
        void syncTrackingBoxPosition();

        /**
             * @brief setBusy Indicate whether guiding id running or not to disable buttons which should not be
             *        accessible while guiding is running.
             * @param enable True if guiding is running, false otherwise
             */
        void setBusy(bool enable);

        // Returns the guide camera chip to its full frame and updates the frame settings.
        void resetGuideChipFrame();

        /**
         * @brief checkGuideChipFrameLimits Follows a change of the guide chip size reported by the driver.
         * Some drivers change the chip size at runtime, e.g. the resolution switch of ToupTek cameras. The frame
         * settings are built from the chip size when the camera is set, so after such a change every capture would
         * still request the old frame: only a part of the chip when the new size is larger, a frame the driver
         * refuses when it is smaller. When the frame limits differ from the ones the frame settings were built for,
         * the frame settings go back to the new full frame (the binning is kept).
         */
        void checkGuideChipFrameLimits();

        /**
         * @brief checkCalibrationOptics Clears the internal guider's calibration when the guide camera, its size, its
         * pixel size or the focal length changed since the calibration (a calibration converts guide star offsets
         * with them). While calibrating or guiding it only logs that and the calibration is cleared when guiding
         * starts again (see guide()). Binning changes are handled by the calibration and don't count.
         * Without a calibration in use it warns as soon as the saved calibration ("Reuse calibration") no longer
         * fits, e.g. after the guide train or the camera resolution changed; that calibration is then not reused
         * (InternalGuider::restoreCalibration()) and guiding calibrates first.
         */
        void checkCalibrationOptics();

        /**
         * @brief checkSavedCalibrationOptics Logs a warning when no calibration is in use and the saved one
         * ("Reuse calibration") doesn't fit the current camera and optics, and logs once more when it fits again.
         * Runs from m_SavedCalibrationCheckTimer, after the camera and optics settled.
         */
        void checkSavedCalibrationOptics();

        /**
         * @brief isGuiderActive Indicate if the guider is active (i.e. calibrating, guiding, dithering, ...)
         */
        static bool isGuiderActive(const GuideState state)
        {
            return  state == GUIDE_CAPTURE ||
                    state == GUIDE_LOOPING ||
                    state == GUIDE_DARK ||
                    state == GUIDE_SUBFRAME ||
                    state == GUIDE_STAR_SELECT ||
                    state == GUIDE_CALIBRATING ||
                    state == GUIDE_GUIDING ||
                    state == GUIDE_SUSPENDED ||
                    state == GUIDE_REACQUIRE ||
                    state == GUIDE_DITHERING ||
                    state == GUIDE_MANUAL_DITHERING ||
                    state == GUIDE_DITHERING_SETTLE;
        }

        /**
         * @brief setBLOBEnabled Enable or disable BLOB reception from current CCD if using external guider
         * @param enable True to enable BLOB reception, false to disable BLOB reception
         * @param name CCD to enable to disable. If empty (default), then action is applied to all CCDs.
         */
        void setExternalGuiderBLOBEnabled(bool enable);

        /**
         * @brief prepareCapture Set common settings for capture for guide module
         * @param targetChip target Chip
         */
        void prepareCapture(ISD::CameraChip *targetChip);


        void handleManualDither();

        ////////////////////////////////////////////////////////////////////
        /// Settings
        ////////////////////////////////////////////////////////////////////

        /**
         * @brief Connect GUI elements to sync settings once updated.
         */
        void connectSettings();
        /**
         * @brief Stop updating settings when GUI elements are updated.
         */
        void disconnectSettings();
        /**
         * @brief loadSettings Load setting from Options and set them accordingly.
         */
        void loadGlobalSettings();

        /**
         * @brief syncSettings When checkboxes, comboboxes, or spin boxes are updated, save their values in the
         * global and per-train settings.
         */
        void syncSettings();

        /**
         * @brief syncControl Sync setting to widget. The value depends on the widget type.
         * @param settings Map of all settings
         * @param key name of widget to sync
         * @param widget pointer of widget to set
         * @return True if sync successful, false otherwise
         */
        bool syncControl(const QVariantMap &settings, const QString &key, QWidget * widget);

        /**
         * @brief settleSettings Run this function after timeout from debounce timer to update database
         * and emit settingsChanged signal. This is required so we don't overload output.
         */
        void settleSettings();

        // Operation stack
        void buildOperationStack(GuideState operation);
        bool executeOperationStack();
        bool executeOneOperation(GuideState operation);

        // Init Functions
        void initPlots();
        void initDriftGraph();
        void initCalibrationPlot();
        void initView();
        void initConnections();

        bool captureOneFrame();

        /**
         * @brief startGuideStreaming Start the camera video stream for guide mode.
         *        Sets the camera chip to FITS_GUIDE mode so incoming stream BLOBs are
         *        routed through the guide pipeline (latest-frame-wins dispatch).
         * @return True if stream was started successfully, false otherwise.
         */
        bool startGuideStreaming();

        /**
         * @brief stopGuideStreaming Stop the camera video stream and restore the chip
         *        capture mode to FITS_GUIDE (single-capture mode).
         */
        void stopGuideStreaming();

        void setupOpticalTrainManager();
        void refreshOpticalTrain();

        // Driver
        void reconnectDriver(const QString &camera, QVariantMap settings);

        // Calibration plot of RA- and DEC-axis
        void drawRADECAxis(QCPItemText *Label, QCPItemLine *Arrow, const double dx, const double dy);


        // Operation Stack
        QStack<GuideState> operationStack;

        // Devices
        ISD::Camera *m_Camera { nullptr };
        ISD::Mount *m_Mount { nullptr };
        ISD::Guider *m_Guider { nullptr };
        ISD::AdaptiveOptics *m_AO { nullptr };

        // Guider process
        GuideInterface *m_GuiderInstance { nullptr };

        //This is for the configure PHD2 camera method.
        QString m_LastPHD2CameraName, m_LastPHD2MountName;
        GuiderType guiderType { GUIDE_INTERNAL };

        // Star
        QVector3D starCenter;

        // Guide Params
        int guideBinIndex { 0 };    // Selected or saved binning for guiding
        double ccdPixelSizeX { -1 };
        double ccdPixelSizeY { -1 };

        // Scope info
        double m_Aperture { -1 };
        double m_FocalLength { -1 };
        double m_FocalRatio { -1 };
        double m_Reducer {-1};

        double guideDeviationRA { 0 };
        double guideDeviationDEC { 0 };
        double pixScaleX { -1 };
        double pixScaleY { -1 };

        // State
        GuideState m_State { GUIDE_IDLE };
        GuideStateWidget *guideStateWidget { nullptr };

        // Guide timer
        QElapsedTimer guideTimer;

        // Debounce Timer
        QTimer m_DebounceTimer;

        // Capture timeout timer
        QTimer captureTimeout;
        uint8_t m_CaptureTimeoutCounter { 0 };
        uint8_t m_DeviceRestartCounter { 0 };

        // Pulse Timer
        QTimer m_PulseTimer;

        // Log
        QStringList m_LogText;

        // Misc
        bool useGuideHead { false };

        // When true, guide frames arrive via continuous camera streaming rather than
        // single captures. The camera chip stays in FITS_GUIDE mode and the latest-frame-wins
        // dispatch in ISD::Camera::processStream() feeds processData() directly.
        bool m_StreamingGuide { false };

        // Re-entrancy guard for processData() in streaming mode.
        // StellarSolver::extract() runs its own QEventLoop while detecting stars;
        // queued newImage signals can fire during that nested loop and call
        // processData() a second time before the first cycle has finished.
        // Setting this flag causes those re-entrant calls to be silently dropped.
        bool m_isProcessingFrame { false };

        // Streaming-mode dark/defect-map handling. The GUIDE_DARK operation step is
        // skipped in streaming (no single-capture lifecycle), so dark subtraction is
        // applied inline per stream frame in processData(). If no matching dark/defect
        // map is found, this latches true so we stop retrying (and logging) every frame.
        // Reset when streaming (re)starts or the dark checkbox is re-enabled.
        bool m_streamDarkUnavailable { false };

        // Single-shot timer used as a "pulse in-flight" gate in streaming mode.
        // After a guide pulse is sent the timer is started for the pulse duration
        // plus the configured guide delay.  While it is active, processData() discards
        // incoming stream frames so we never compute a new correction from a star
        // position that is still mid-correction from the previous pulse.
        // This is the streaming-mode equivalent of the m_PulseTimer gate used in
        // single-capture mode (where the camera is simply not exposing during the pulse).
        QTimer m_streamingPulseGuard;

        // Progress Activity Indicator
        QProgressIndicator *m_ProgressIndicator { nullptr };

        // Options
        OpsCalibration *opsCalibration { nullptr };
        OpsGuide *opsGuide { nullptr };
        OpsDither *opsDither { nullptr };
        OpsGPG *opsGPG { nullptr };
        OpsAIConfig *opsAIConfig { nullptr };
        AIGuideProtocol *m_AIGuideProtocol { nullptr };
        AIGuideWizard *aIGuideWizard { nullptr };

        // Guide Frame
        QSharedPointer<GuideView> m_GuideView;

        // Calibration done already?
        bool calibrationComplete { false };

        // Field position angle (degrees) reported by the last plate solve, and the value captured
        // at the time the current calibration completed. Sentinel < -900 means "not yet known".
        // Used by checkCalibrationRotation() to reset a stale calibration after the field rotates.
        double m_LastSolvedPA { -1000.0 };
        double m_CalibrationPA { -1000.0 };
        // Pier side reported by the mount (most recent, and at calibration time). Used to tell a
        // genuine rotation from a meridian flip in checkCalibrationRotation().
        ISD::Mount::PierSide m_LastPierSide { ISD::Mount::PIER_UNKNOWN };
        ISD::Mount::PierSide m_CalibrationPierSide { ISD::Mount::PIER_UNKNOWN };
        // What differs between the calibration and the current optics, while it can't be cleared (guiding).
        // Logged once per difference, see checkCalibrationOptics().
        QString m_CalibrationOpticsMismatch;
        // What differs between the saved calibration and the current optics while no calibration is in use.
        // Logged once per difference, see checkCalibrationOptics().
        QString m_SavedCalibrationOpticsMismatch;
        // Runs checkSavedCalibrationOptics() once the camera and optics stopped changing
        QTimer m_SavedCalibrationCheckTimer;

        // Was the modified frame subFramed?
        bool subFramed { false };

        // Controls
        double guideGainSpecialValue {INVALID_VALUE};
        double TargetCustomGainValue {-1};

        // CCD Chip frame settings
        QMap<ISD::CameraChip *, QVariantMap> frameSettings;

        // Profile Pixmap
        QPixmap profilePixmap;
        // drift plot
        QPixmap driftPlotPixmap;

        // Flag to start auto calibration followed immediately by guiding
        //bool autoCalibrateGuide { false };

        // Pointers of guider processes
        QPointer<InternalGuider> internalGuider;
        QPointer<PHD2> phd2Guider;
        QPointer<LinGuider> linGuider;
        QSharedPointer<FITSViewer> fv;
        QSharedPointer<FITSData> m_ImageData;

        // Dark Processor
        QPointer<DarkProcessor> m_DarkProcessor;

        // Manual Pulse Dialog
        QPointer<ManualPulse> m_ManaulPulse;

        double primaryFL = -1, primaryAperture = -1, guideFL = -1, guideAperture = -1;
        ISD::Mount::Status m_MountStatus { ISD::Mount::MOUNT_IDLE };

        bool graphOnLatestPt = true;

        //This is for enforcing the PHD2 Star lock when Guide is pressed,
        //autostar is not selected, and the user has chosen a star.
        //This connection storage is so that the connection can be disconnected after enforcement
        QMetaObject::Connection guideConnect;

        // AI Guider Free Drift override
        bool m_AIFreeDrift { false };

        // Some layer items
        QCPItemText *calLabel { nullptr }; // Title
        QCPItemText *calRALabel { nullptr }; // RA axis ...
        QCPItemLine *calRAArrow { nullptr }; // ... with direction
        QCPItemText *calDECLabel { nullptr }; // DEC axis ...
        QCPItemLine *calDECArrow { nullptr }; // ... with direction
        double calDecArrowStartX { 0 };
        double calDecArrowStartY { 0 };


        // The scales of these zoom levels are defined in Guide::zoomX().
        static constexpr int defaultXZoomLevel = 3;
        int driftGraphZoomLevel {defaultXZoomLevel};


        // The accumulated non-guided dither offsets (in milliseconds) in the RA and DEC directions.
        int nonGuidedDitherRaOffsetMsec = 0, nonGuidedDitherDecOffsetMsec = 0;

        // Random generator for non guided dithering
        std::mt19937 nonGuidedPulseGenerator;

        // Flag to check if random generator for non guided dithering is initialized.
        bool isNonGuidedDitherInitialized = false;

        QVariantMap m_Settings;
        QVariantMap m_GlobalSettings;

        /// Diagnosis

        /**
         * @brief takeFailInfo Why the error state that just arrived happened: a failure Guide noted itself, else the
         * one the guider noted. Both are cleared, so the next error state, e.g. after Stop, has no reason.
         */
        GuideInterface::FailInfo takeFailInfo();

        /** Forget the reasons of an earlier failure when a new calibration or guiding run starts. */
        void clearFailInfo();

        /**
         * @brief recordFailure Submit a diagnosis for a failure with a reason. An error state without one, e.g. after
         * the user stopped guiding, gets none. Measures the guide frame first when it can explain the failure.
         */
        void recordFailure(const GuideInterface::FailInfo &info, GuideState state);

        void submitDiagnosis(const GuideFacts &facts);

        QPointer<DiagnosisManager> m_DiagnosisManager;
        /// A failure Guide decided itself, e.g. a capture timeout, reported with the error state that follows
        GuideInterface::FailInfo m_PendingFailInfo;
        /// The failure being diagnosed
        GuideInterface::FailInfo m_DiagnosisFailInfo;
        GuideState m_DiagnosisFailState { GUIDE_IDLE };
        std::optional<ImageStats> m_FailedImageStats;
        GuideFacts m_LastDiagnosisFacts;
};
}
