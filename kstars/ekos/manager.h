/*
    SPDX-FileCopyrightText: 2012 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#ifdef USE_QT5_INDI
#include <baseclientqt.h>
#else
#include <baseclient.h>
#endif

#include "ui_manager.h"

#include "ekos.h"
#include "fitsviewer/summaryfitsview.h"
#include "indi/indistd.h"
#include "auxiliary/portselector.h"
#include "ksnotification.h"
#include "auxiliary/opslogs.h"
#include "ekos/capture/rotatorsettings.h"
#include "extensions.h"

#include <QDialog>
#include <QHash>
#include <QTimer>

#include <memory>

//! Generic record interfaces and implementations.
namespace EkosLive
{
class Client;
class Message;
class Media;
}

namespace MCP
{
class Server;
}

class DriverInfo;
class ProfileInfo;
class KPageWidgetItem;
class OpsEkos;

/**
 * @class Manager
 * @short Primary class to handle all Ekos modules.
 * The Ekos Manager class manages startup and shutdown of INDI devices and registration of devices within Ekos Modules. Ekos module consist of \ref Ekos::Mount, \ref Ekos::Capture, \ref Ekos::Focus, \ref Ekos::Guide, and \ref Ekos::Align modules.
 * \defgroup EkosDBusInterface "Ekos DBus Interface" provides high level functions to control devices and Ekos modules for a total robotic operation:
 * <ul>
 * <li>\ref CaptureDBusInterface "Capture Module DBus Interface"</li>
 * <li>\ref FocusDBusInterface "Focus Module DBus Interface"</li>
 * <li>\ref MountDBusInterface "Mount Module DBus Interface"</li>
 * <li>\ref GuideDBusInterface "Guide Module DBus Interface"</li>
 * <li>\ref AlignDBusInterface "Align Module DBus Interface"</li>
 * <li>\ref WeatherDBusInterface "Weather DBus Interface"</li>
 * <li>\ref DustCapDBusInterface "Dust Cap DBus Interface"</li>
 * </ul>
 *  For low level access to INDI devices, the \ref INDIDBusInterface "INDI Dbus Interface" provides complete access to INDI devices and properties.
 *  Ekos Manager provides a summary of operations progress in the <i>Summary</i> section of the <i>Setup</i> tab.
 *
 * @author Jasem Mutlaq
 * @version 1.8
 */
namespace Ekos
{

class Analyze;
class Capture;
class DiagnosisManager;
class Scheduler;
class Focus;
class FocusModule;
class Align;
class Guide;
class Mount;
class Observatory;
// class RotatorSettings;

class Manager : public QDialog, public Ui::Manager
{
        Q_OBJECT
        Q_CLASSINFO("D-Bus Interface", "org.kde.kstars.Ekos")

        Q_SCRIPTABLE Q_PROPERTY(Ekos::CommunicationStatus indiStatus READ indiStatus NOTIFY indiStatusChanged)
        Q_SCRIPTABLE Q_PROPERTY(Ekos::CommunicationStatus ekosStatus READ ekosStatus NOTIFY ekosStatusChanged)
        Q_SCRIPTABLE Q_PROPERTY(Ekos::CommunicationStatus settleStatus READ settleStatus NOTIFY settleStatusChanged)
        Q_SCRIPTABLE Q_PROPERTY(bool ekosLiveStatus READ ekosLiveStatus NOTIFY ekosLiveStatusChanged)
        Q_SCRIPTABLE Q_PROPERTY(bool ekosLiveOnlineStatus READ ekosLiveOnlineStatus NOTIFY ekosLiveOnlineStatusChanged)
        Q_SCRIPTABLE Q_PROPERTY(bool ekosLiveOfflineStatus READ ekosLiveOfflineStatus NOTIFY ekosLiveOfflineStatusChanged)
        Q_SCRIPTABLE Q_PROPERTY(Ekos::ExtensionState extensionStatus READ extensionStatus NOTIFY extensionStatusChanged)
        Q_SCRIPTABLE Q_PROPERTY(QStringList logText READ logText NOTIFY newLog)

        enum class EkosModule
        {
            Setup,
            Scheduler,
            Analyze,
            Capture,
            Focus,
            Mount,
            Align,
            Guide,
            Observatory,
        };
    public:
        static Manager *Instance();
        /** @return true if the Ekos Manager exists, without creating it as Instance() would. */
        static bool hasInstance()
        {
            return _Manager != nullptr;
        }
        static void release();

        // No OP
        void initialize() {}

        void appendLogText(const QString &);
        void setOptionsWidget(KPageWidgetItem *ops, OpsEkos *opsEkosPtr)
        {
            ekosOptionsWidget = ops;
            opsEkos = opsEkosPtr;
            updateMCPStatusLabel();
        }
        void addObjectToScheduler(SkyObject *object);

        MCP::Server *mcpServer() const;
        void ensureMCPServer();
        void updateMCPStatusLabel();

        Scheduler *schedulerModule()
        {
            return schedulerProcess.get();
        }
        Guide *guideModule()
        {
            return guideProcess.get();
        }
        Align *alignModule()
        {
            return alignProcess.get();
        }
        Mount *mountModule()
        {
            return mountProcess.get();
        }

        /** The failure diagnoses of the Ekos modules. Never null. */
        DiagnosisManager *diagnosisManager() const
        {
            return m_DiagnosisManager.get();
        }
        FocusModule *focusModule()
        {
            return focusProcess.get();
        }
        Capture *captureModule()
        {
            return captureProcess.get();
        }
        FITSView *getSummaryPreview()
        {
            return m_SummaryView.get();
        }

        // Filter Manager
        void createFilterManager(ISD::FilterWheel *device);
        bool getFilterManager(const QString &name, QSharedPointer<FilterManager> &fm);
        bool getFilterManager(QSharedPointer<FilterManager> &fm);
        const QMap<QString, QSharedPointer<FilterManager>> &filterManagers() const
        {
            return m_FilterManagers;
        }

        // Rotator Control
        void createRotatorController(ISD::Rotator *device);
        bool getRotatorController(const QString &Name, QSharedPointer<RotatorSettings> &rs);
        bool existRotatorController();

        QString getCurrentJobName();
        void announceEvent(const QString &name, const QString &message, KSNotification::EventSource source,
                           KSNotification::EventType event);

        extensions m_extensions;

        /**
         * @brief activateModule Switch tab to specific module name (i.e. CCD) and raise Ekos screen to focus.
         * @param name module name CCD, Guide, Focus, Mount, Scheduler, or Observatory.
         * @param popup if True, show Ekos Manager window in the foreground.
         */
        void activateModule(const QString &name, bool popup = false);

        /**
         * @brief addNamedProfile Add a new profile to the database.
         * @param profileInfo Collection of profile parameters:
         * - name: Profile name (required)
         * - auto_connect: true or false for Auto-connect (default true)
         * - port_selector: true or false for Port Selector (default false)
         * - mode: "local" or "remote" (default "local")
         * - remote_host: Remote host, only for remote mode (default "localhost")
         * - remote_port: Remote port, only for remote mode (default "7624")
         * - guiding: 0 for Internal, 1 for PHD2, 2 for LinGuider (default 0)
         * - remote_guiding_host: External guider host (default "localhost")
         * - remote_guiding_port: External guider port (default "4400")
         * - use_web_manager: true or false for INDI Web Manager (default false)
         * - web_manager_port: INDI Web Manager port (default 8624)
         * - primary_scope: ID of primary scope from OAL::Scope database list
         * - guide_scope: ID of guide scope from OAL::Scope database list
         * - remote: Comma-separated list of remote drivers in "driver\@host:port" format
         * - driver_source: Driver source, "system" or custom path (default "system")
         * - drivers: Preferred format. Either:
         *     * An array of driver labels: ["Telescope Simulator", "CCD Simulator", ...]
         *     * An object keyed by device family: {"Telescopes": ["Telescope Simulator"], "CCDs": ["CCD Simulator"]}
         *
         * @note The legacy per-role keys (mount, ccd, guider, focuser, filter, ao, dome, weather, aux1..aux4)
         *       are still accepted as a fallback but are deprecated. Use the "drivers" array instead.
         */
        void addNamedProfile(const QJsonObject &profileInfo);

        /** Same as above, except it edits an existing named profile */
        void editNamedProfile(const QJsonObject &profileInfo);

        /**
         * @brief deleteProfile Delete existing equipment profile
         * @param name Name of profile
         * @warning Ekos must be stopped for this to work. It will fail if Ekos is online.
         */
        void deleteNamedProfile(const QString &name);

        /**
         * @brief getProfile Get a single profile information.
         * @param name Profile name
         * @return A JSon object with the detail profile info as described in addProfile function.
         */
        QJsonObject getNamedProfile(const QString &name);

        /**
         * DBus commands to manage equipment profiles.
         */

        /*@{*/

        /**
         * DBUS interface function.
         * set Current device profile.
         * @param profileName Profile name
         * @return True if profile is set, false if not found.
         */
        Q_SCRIPTABLE bool setProfile(const QString &profileName);

        /**
         * DBUS interface function
         * @brief getProfiles Return a list of all device profiles
         * @return List of device profiles
         */
        Q_SCRIPTABLE QStringList getProfiles();

        /**
         * DBUS interface function.
         * @brief addProfile Add a new equipment profile from a JSON string.
         * @param profileJSON JSON-encoded string with profile details. See addNamedProfile for the list of supported fields.
         */
        Q_SCRIPTABLE Q_NOREPLY void addProfile(const QString &profileJSON);

        /**
         * DBUS interface function.
         * @brief editProfile Edit an existing equipment profile from a JSON string.
         * @param profileJSON JSON-encoded string with profile details. Must include the "name" field to identify the profile.
         */
        Q_SCRIPTABLE Q_NOREPLY void editProfile(const QString &profileJSON);

        /**
         * DBUS interface function.
         * @brief deleteProfile Delete an existing equipment profile by name.
         * @param name Profile name. The "Simulators" profile and any currently running profile cannot be deleted.
         */
        Q_SCRIPTABLE Q_NOREPLY void deleteProfile(const QString &name);

        /**
         * DBUS interface function.
         * @brief getProfile Get the details of a named equipment profile as a JSON string.
         * @param name Profile name.
         * @return JSON-encoded string of profile details, or an empty string if not found.
         */
        Q_SCRIPTABLE QString getProfile(const QString &name);

        /** @}*/

        /** Get the current device profile */
        const QString getCurrentProfile() const
        {
            return profileCombo->currentText();
        }

        const QList<QSharedPointer<ProfileInfo >> &getAllProfiles() const
        {
            return profiles;
        }


        /**
         * Manager interface provides advanced scripting capabilities to establish and shutdown Ekos services.
         */

        /*@{*/

        /**
         * DBUS interface function.
         * @return INDI connection status (0 Idle, 1 Pending, 2 Connected, 3 Error)
         * @deprecated
         */
        Q_SCRIPTABLE unsigned int getINDIConnectionStatus()
        {
            return m_indiStatus;
        }

        Q_SCRIPTABLE Ekos::CommunicationStatus indiStatus()
        {
            return m_indiStatus;
        }

        /**
         * DBUS interface function.
         * @return Ekos starting status (0 Idle, 1 Pending, 2 Started, 3 Error)
         * @deprecated
         */
        Q_SCRIPTABLE unsigned int getEkosStartingStatus()
        {
            return m_ekosStatus;
        }

        Q_SCRIPTABLE Ekos::CommunicationStatus ekosStatus()
        {
            return m_ekosStatus;
        }

        /**
         * DBUS interface function.
         * @return Settle status (0 Idle, 1 Pending, 2 Started, 3 Error)
         */
        Q_SCRIPTABLE Ekos::CommunicationStatus settleStatus()
        {
            return m_settleStatus;
        }

        /**
         * DBUS interface function. Toggle Ekos logging.
         * @param name Name of logging to toggle. Available options are:
         * ** VERBOSE
         * ** INDI
         * ** FITS
         * ** CAPTURE
         * ** FOCUS
         * ** GUIDE
         * ** ALIGNMENT
         * ** MOUNT
         * ** SCHEDULER
         * ** OBSERVATORY
         * @param enabled True to enable, false otherwise.
         */
        Q_SCRIPTABLE Q_NOREPLY void setEkosLoggingEnabled(const QString &name, bool enabled);

        /**
         * DBUS interface function.
         * If connection mode is local, the function first establishes an INDI server with all the specified drivers in Ekos options or as set by the user. For remote connection,
         * it establishes connection to the remote INDI server.
         * @return Returns true if server started successful (local mode) or connection to remote server is successful (remote mode).
         */
        Q_SCRIPTABLE void start();

        /**
         * DBUS interface function.
         * If connection mode is local, the function terminates the local INDI server and drivers. For remote, it disconnects from the remote INDI server.
         */
        Q_SCRIPTABLE void stop();

        Q_SCRIPTABLE QStringList logText()
        {
            return m_LogText;
        }

        Q_SCRIPTABLE bool ekosLiveStatus();

        /**
         * DBUS interface function.
         * @return True if the ONLINE (ekoslive.com) server is connected, false otherwise.
         * Unlike ekosLiveStatus(), this is not affected by the offline server state, so callers
         * can distinguish which EkosLive server is actually down.
         */
        Q_SCRIPTABLE bool ekosLiveOnlineStatus();

        /**
         * DBUS interface function.
         * @return True if the OFFLINE (local) EkosLive server is connected, false otherwise.
         */
        Q_SCRIPTABLE bool ekosLiveOfflineStatus();

        /**
         * DBUS interface function.
         * @return Settle status (0 EXTENSION_START_REQUESTED, 1 EXTENSION_STARTED, 2 EXTENSION_STOP_REQUESTED, 3 EXTENSION_STOPPED)
         */
        Q_SCRIPTABLE Ekos::ExtensionState extensionStatus()
        {
            return m_extensionStatus;
        };

        /**
         * DBUS interface function.
         * @param enabled Connect to EkosLive if true, otherwise disconnect.
        */
        Q_SCRIPTABLE void setEkosLiveConnected(bool enabled);

        /**
         * @brief setEkosLiveConfig Set EkosLive settings
         * @param rememberCredentials Remember username and password for next session.
         * @param autoConnect If true, it will automatically connect to EkosLive service.
         */
        Q_SCRIPTABLE void setEkosLiveConfig(bool rememberCredentials, bool autoConnect);

        /**
         * @brief setEkosLiveUser Save EkosLive username and password
         * @param username User name
         * @param password Password
         */
        Q_SCRIPTABLE void setEkosLiveUser(const QString &username, const QString &password);

        /**
         * @brief reloadEkosLiveCredentials Re-read device_secret / enrollment_token from disk and
         * re-authenticate only the EkosLive servers that are currently disconnected.
         * Call this after the StellarMate App writes a freshly-issued enrollment token so a running
         * KStars picks it up immediately, without a restart and without dropping healthy connections.
         */
        Q_SCRIPTABLE void reloadEkosLiveCredentials();

        /**
         * @brief acceptPortSelection Accept current port selection settings in the Selector Dialog
         */
        Q_SCRIPTABLE void acceptPortSelection();

        /**
         * DBUS interface function.
         * The cached failure diagnoses of a module.
         * @param module module key, e.g. "align". Empty for all modules.
         * @return JSON array of diagnosis reports, as sent to EkosLive clients in ekos_diagnosis.
         */
        Q_SCRIPTABLE QString diagnosis(const QString &module);

        /**
         * DBUS interface function.
         * Check the setup of a module when nothing failed. A failure report of the module is returned instead.
         * @param module module key, e.g. "align"
         * @return JSON array of diagnosis reports, as sent to EkosLive clients in ekos_diagnosis.
         */
        Q_SCRIPTABLE QString diagnosisCheckup(const QString &module);

        /**
         * DBUS interface function.
         * Apply an auto item of a cached diagnosis. Progress is reported by the diagnosisUpdated signal.
         * @return true if the item was applied or started, false if it was refused or failed.
         */
        Q_SCRIPTABLE bool applyDiagnosisItem(const QString &diagnosisId, const QString &itemId);

        /**
         * DBUS interface function.
         * Mark an item of a cached diagnosis.
         * @param action "done", "dismiss", "dismiss_forever" or "revert"
         * @return true unless the request was refused.
         */
        Q_SCRIPTABLE bool markDiagnosisItem(const QString &diagnosisId, const QString &itemId, const QString &action);

    Q_SIGNALS:
        // Have to use full Ekos::CommunicationStatus for DBus signal to work
        void ekosStatusChanged(Ekos::CommunicationStatus status);
        void indiStatusChanged(Ekos::CommunicationStatus status);
        void settleStatusChanged(Ekos::CommunicationStatus status);
        void ekosLiveStatusChanged(bool status);
        void ekosLiveOnlineStatusChanged(bool status);
        void ekosLiveOfflineStatusChanged(bool status);
        void extensionStatusChanged(bool = true);

        void newLog(const QString &text);
        void newModule(const QString &name);
        void newDevice(const QString &name, int interface);

        /** A module failed and its diagnosis is ready. json is the report, as in ekos_diagnosis. */
        void newDiagnosis(const QString &module, const QString &json);
        /** Progress of a diagnosis item, as in ekos_diagnosis_update. */
        void diagnosisUpdated(const QString &json);

    protected:
        void closeEvent(QCloseEvent *event) override;
        void hideEvent(QHideEvent *) override;
        void showEvent(QShowEvent *) override;
        void resizeEvent(QResizeEvent *) override;
        void keyPressEvent(QKeyEvent *event) override;

    public Q_SLOTS:

        /**
         * DBUS interface function.
         * Connects all the INDI devices started by Ekos.
         */
        Q_SCRIPTABLE Q_NOREPLY void connectDevices();

        /**
         * DBUS interface function.
         * Disconnects all the INDI devices started by Ekos.
         */
        Q_SCRIPTABLE Q_NOREPLY void disconnectDevices();

        /**
         * DBUS interface function.
         * Enables loading of preview fits from file rather than Capture data.
         */
        Q_SCRIPTABLE Q_NOREPLY void setFITSfromFile(bool previewFromFile);

        /**
         * DBUS interface function.
         * Load preview fits from file.
         */
        Q_SCRIPTABLE Q_NOREPLY void previewFile(QString filePath);

        /** @}*/

        void processINDI();
        void cleanDevices(bool stopDrivers = true);

        void processNewDevice(const QSharedPointer<ISD::GenericDevice> &device);

        void processNewProperty(INDI::Property);
        void processUpdateProperty(INDI::Property);
        void processDeleteProperty(INDI::Property);
        void processMessage(const QString &message);


        void setDeviceReady();

        void restartDriver(const QString &deviceName);

    private Q_SLOTS:

        void changeAlwaysOnTop(Qt::ApplicationState state);

        void showEkosOptions();

        void updateLog();
        void clearLog();

        void processTabChange();

        void setServerStarted(const QString &host, int port);
        void setServerFailed(const QString &host, int port, const QString &message);
        //void setServerTerminated(const QString &host, int port, const QString &message);

        void setClientStarted(const QString &host, int port);
        void setClientFailed(const QString &host, int port, const QString &message);
        void setClientTerminated(const QString &host, int port, const QString &message);

        void removeDevice(const QSharedPointer<ISD::GenericDevice> &device);

        void deviceConnected();
        void deviceDisconnected();

        //void processINDIModeChange();
        void checkINDITimeout();

        // Logs
        void updateDebugInterfaces();
        void watchDebugProperty(INDI::Property prop);

        void addMount(ISD::Mount *device);
        void addCamera(ISD::Camera *device);
        void addFilterWheel(ISD::FilterWheel *device);
        void addFocuser(ISD::Focuser *device);
        void addRotator(ISD::Rotator *device);
        void addDome(ISD::Dome *device);
        void addWeather(ISD::Weather *device);
        void addDustCap(ISD::DustCap *device);
        void addLightBox(ISD::LightBox *device);
        void addGuider(ISD::Guider *device);
        void addGPS(ISD::GPS *device);
        void addPAC(ISD::PAC *device);

        /**
         * @brief createModulesForDevice Inspect the device's interface flags and create any Ekos
         *        modules that are needed.  Called exactly once per device (guarded by m_syncedDevices).
         *        Does zero device-to-module binding — that is done by bindDeviceToModules().
         * @param device pointer to generic device.
         */
        void createModulesForDevice(const QSharedPointer<ISD::GenericDevice> &device);

        /**
         * @brief bindDeviceToModules Bind an already-connected device to every Ekos module that
         *        currently exists and is interested in it (PAC → Align, Dome → Capture/Align/Observatory,
         *        GPS → Mount, Weather → Observatory/Focus, camera cooler / focuser → Focus, etc.).
         *        Safe to call any number of times — all setters are idempotent and all adders guard
         *        against duplicates in the downstream module code.
         *        Does zero module creation — that is done by createModulesForDevice().
         * @param device pointer to generic device.
         */
        void bindDeviceToModules(const QSharedPointer<ISD::GenericDevice> &device);

        // Profiles
        void addProfile();
        void editProfile();
        void deleteProfile();
        void wizardProfile();

        // Mount Summary
        void updateMountCoords(const SkyPoint position, ISD::Mount::PierSide pierSide, const dms &ha);
        void updateMountStatus(ISD::Mount::Status status);
        void setTarget(const QString &name);

        // Capture Summary
        void updateCaptureStatus(CaptureState status, const QString &trainname);
        void updateCaptureProgress(const QSharedPointer<SequenceJob> &job, const QSharedPointer<FITSData> &data,
                                   const QString &devicename = "");
        void updateExposureProgress(const QSharedPointer<SequenceJob> &job, const QString &trainname);
        void updateCaptureCountDown();

        // Focus summary
        void updateFocusStatus(FocusState status);
        void updateCurrentHFR(double newHFR, int position, bool inAutofocus);

        // Guide Summary
        void updateGuideStatus(GuideState status);
        void updateSigmas(double ra, double de);

        void help();

    private:
        explicit Manager(QWidget *parent);
        ~Manager() override;

        void removeTabs();
        void reset();
        void initCapture();
        void initFocus();
        void initGuide();
        void initAlign();
        void initMount();
        void initObservatory();

        void loadDrivers();
        void loadProfiles();
        /**
         * @brief updateProfileButtons Enable editing and deleting the selected profile, except for the built-in
         *        Simulators profile.
         */
        void updateProfileButtons();
        /**
         * @brief syncProfilesFromWebManager Fetch all profiles from the INDI Web Manager and import
         *        any that do not already exist in the local KStars database. Profiles that exist in
         *        KStars (matched by name) are never overwritten — KStars takes precedence.
         * @param pi The profile used to reach the Web Manager (provides host and port info).
         */
        void syncProfilesFromWebManager(const QSharedPointer<ProfileInfo> &pi);
        int addModuleTab(EkosModule module, QWidget *tab, const QIcon &icon);

        /**
         * @brief isINDIReady Check whether all INDI devices are connected and ready and emit signals accordingly.
         * @return True if all INDI devices are connected and ready.
         */
        bool isINDIReady();

        /**
         * @brief updateConnectionControls Derive the enabled state of the Connect/Disconnect buttons
         *        and the extension controls from the actual connection state of the profile's devices.
         *
         * This is the single writer for those controls. It is idempotent, so it may be called from
         * any point where either the Ekos status or a device's connection state may have changed,
         * without the callers needing to know how many devices are still to arrive. In particular a
         * remote INDI server may publish more devices than the profile lists drivers (a single driver
         * binary can serve several devices), so the number of devices still expected is not a usable
         * basis for the button states.
         */
        void updateConnectionControls();

        // Connect Signals/Slots of Ekos modules
        void connectModules();

        // Check if INDI server is already running
        bool isRunning(const QString &process);

        bool getCurrentProfile(QSharedPointer<ProfileInfo> &profile) const;
        void updateProfileLocation(const QSharedPointer<ProfileInfo> &profile);
        void setProfileMapping(const QJsonObject &payload)
        {
            m_ProfileMapping = payload;
        }
        // Port Selector Save profile when connect all is pressed
        void setPortSelectionComplete();
        // True while the port selector holds back module creation: it is enabled in the profile,
        // it exists for this session, and it was neither accepted nor closed yet.
        bool isPortSelectionPending() const;
        // Create modules for, and bind, every connected and ready device that has none yet,
        // unless the port selector is pending or devices are still expected. trigger is the
        // device that just became ready, if any, and is bound even when no module is created.
        void syncReadyDevices(ISD::GenericDevice *trigger);
        // Run syncReadyDevices() if a connected and ready device has no modules yet, which happens
        // when it became ready while the port selector was pending.
        void syncPendingReadyDevices();
        // Check if the driver binary must be one only to avoid duplicate instances
        // Some driver binaries support multiple devices per binary
        // so we only need to start a single instance to handle them all.
        bool checkUniqueBinaryDriver(const QSharedPointer<DriverInfo> &primaryDriver,
                                     const QSharedPointer<DriverInfo> &secondaryDriver);

        // Containers

        // All Drivers
        QHash<QString, QSharedPointer<DriverInfo >> driversList;

        // All managed drivers
        QList<QSharedPointer<DriverInfo >> managedDrivers;

        // Declared before the modules so it is destroyed after them
        std::unique_ptr<DiagnosisManager> m_DiagnosisManager;

        // Smart pointers for the various Ekos Modules
        std::unique_ptr<Capture> captureProcess;
        std::unique_ptr<FocusModule> focusProcess;
        std::unique_ptr<Guide> guideProcess;
        std::unique_ptr<Align> alignProcess;
        std::unique_ptr<Mount> mountProcess;
        std::unique_ptr<Analyze> analyzeProcess;
        std::unique_ptr<Scheduler> schedulerProcess;
        std::unique_ptr<Observatory> observatoryProcess;
        std::unique_ptr<EkosLive::Client> ekosLiveClient;
        std::unique_ptr<MCP::Server> m_MCPServer;

        bool m_LocalMode { true };
        bool m_isStarted { false };
        bool m_RemoteManagerStart { false };

        int m_DriverDevicesCount { 0 };

        QStringList m_LogText;
        KPageWidgetItem *ekosOptionsWidget { nullptr };
        OpsEkos *opsEkos { nullptr };

        CommunicationStatus m_ekosStatus { Ekos::Idle };
        CommunicationStatus m_indiStatus { Ekos::Idle };
        // Settle is used to know once all properties from all devices have been defined
        // There is no way to know this for sure so we use a debounace mechanism.
        CommunicationStatus m_settleStatus { Ekos::Idle };
        ExtensionState m_extensionStatus { Ekos::EXTENSION_STOPPED };

        std::unique_ptr<QStandardItemModel> profileModel;
        QList<QSharedPointer<ProfileInfo >> profiles;
        QJsonObject m_ProfileMapping;

        // Mount Summary
        KLed *mountMotionState { nullptr };

        // Capture Summary
        QTimer m_CountdownTimer;
        QTimer settleTimer;
        // Preview Frame
        QSharedPointer<SummaryFITSView> m_SummaryView;
        bool FITSfromFile = false;
        QTimer extensionTimer;
        bool extensionAbort = false;

        QSharedPointer<ProfileInfo> m_CurrentProfile;
        bool profileWizardLaunched { false };

        // Port Selector
        std::unique_ptr<Selector::Dialog> m_PortSelector;
        QTimer m_PortSelectorTimer;
        // The port selector was closed without Connect All during this session.
        bool m_PortSelectionDismissed { false };

        QMap<QString, QSharedPointer<FilterManager >> m_FilterManagers;
        QMap<QString, QSharedPointer<RotatorSettings >> m_RotatorControllers;

        // Logs
        QPointer<OpsLogs> opsLogs;

        // E.g. Setup, Scheduler, and Analyze.
        int numPermanentTabs { 0 };

        // Used by the help button.
        bool checkIfPageExists(const QString &urlString);
        QNetworkAccessManager m_networkManager;
        QSet<QString> m_syncedDevices;
        QSet<QString> m_ProfileManagedDevices;

        friend class EkosLive::Client;
        friend class EkosLive::Message;
        friend class EkosLive::Media;

        static Manager *_Manager;
};

}
