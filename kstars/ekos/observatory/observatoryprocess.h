/*  Ekos Observatory Module: the logic of the observatory, without any widgets
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@t-online.de>
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "indi/indidome.h"
#include "indi/indiweather.h"

#include <QJsonArray>
#include <QList>
#include <QMap>
#include <QObject>
#include <QSharedPointer>
#include <QStringList>
#include <QTimer>
#include <QVector>

class TestObservatory;

namespace Ekos
{

struct ObservatoryStatusControl
{
    bool useDome {false}, useShutter {false}, useWeather {false};
};

// One reading of a weather sensor
struct SensorReading
{
    // seconds since the epoch
    qint64 time;
    double value;
};

// On which side of 0 the readings of a sensor have been
enum class SensorRange
{
    BelowZero,
    BothSides,
    AboveZero
};

struct WeatherActions
{
    bool parkDome, closeShutter, stopScheduler;
    uint delay;
};

/**
 * @class ObservatoryProcess
 * @brief The observatory's logic, which the Observatory panel shows and controls.
 *
 * It holds no widgets, so that it can be used and tested without the panel. The panel is one client of its
 * interface among others. It carries the module's D-Bus interface, org.kde.kstars.Ekos.Observatory at
 * /KStars/Ekos/Observatory.
 */
class ObservatoryProcess : public QObject
{
        Q_OBJECT
        Q_CLASSINFO("D-Bus Interface", "org.kde.kstars.Ekos.Observatory")
        Q_PROPERTY(QStringList logText READ logText NOTIFY newLog)
        Q_PROPERTY(ISD::Weather::Status status READ status NOTIFY newStatus)

    public:
        explicit ObservatoryProcess(QObject *parent = nullptr);

        // Logging
        QStringList logText() const
        {
            return m_LogText;
        }
        QString getLogText() const
        {
            return m_LogText.join("\n");
        }
        void appendLogText(const QString &text);
        void clearLog();

        // Weather

        /**
         * @brief Add a weather source. The first one added is used, and so is the saved default source when it is
         * added later.
         * @return false if the source was added before
         */
        bool addWeatherSource(ISD::Weather *device);
        /**
         * @brief Use the weather source of the given name, if it has been added.
         */
        void setWeatherSource(const QString &name);
        /**
         * @brief Use the weather source of the given name, and save it as the default for the next sessions.
         */
        void setDefaultWeatherSource(const QString &name);
        ISD::Weather *weatherSource() const
        {
            return m_WeatherSource;
        }
        QStringList weatherSourceNames() const;
        ISD::Weather::Status status() const
        {
            return m_WeatherStatus;
        }

        // Weather actions

        /**
         * @brief The actions taken when a weather warning lasts for their delay, and whether they are switched on
         */
        WeatherActions warningActions() const
        {
            return m_WarningActions;
        }
        bool warningActionsActive() const
        {
            return m_WarningActionsActive;
        }
        /**
         * @brief The actions taken when a weather alert lasts for their delay, and whether they are switched on
         */
        WeatherActions alertActions() const
        {
            return m_AlertActions;
        }
        bool alertActionsActive() const
        {
            return m_AlertActionsActive;
        }
        /**
         * @brief Change and save the warning actions. Nothing changes while no weather source is in use.
         */
        void setWarningActions(WeatherActions actions);
        /**
         * @brief Change and save the alert actions. Nothing changes while no weather source is in use.
         */
        void setAlertActions(WeatherActions actions);
        void setWarningActionsActive(bool active);
        void setAlertActionsActive(bool active);
        /**
         * @brief Seconds left until the warning actions are taken, or -1 if they are not counting down
         */
        int warningCountdown() const;
        /**
         * @brief Seconds left until the alert actions are taken, or -1 if they are not counting down
         */
        int alertCountdown() const;

        // Observatory status

        /**
         * @brief Retrieve the settings that define, from which states the
         * "ready" state of the observatory is derived from.
         */
        ObservatoryStatusControl statusControl() const
        {
            return m_StatusControl;
        }
        /**
         * @brief Change and save the settings of the observatory status
         */
        void setStatusControl(ObservatoryStatusControl control);

        // Dome

        /**
         * @brief Use this dome. Passing nullptr forgets the dome, as removing it does.
         * @return false if it is the dome in use already
         */
        bool setDome(ISD::Dome *device);
        /**
         * @brief The dome in use, for reading its capabilities and state. Commands go through the methods below.
         */
        ISD::Dome *dome() const
        {
            return m_Dome;
        }

        // Dome commands. Each does nothing without a dome, or for a dome that cannot do it.
        void setDomePosition(double azimuth);
        void setDomeRelativePosition(double degrees);
        void moveDome(ISD::Dome::DomeDirection direction, ISD::Dome::DomeMotionCommand command);
        void abortDome();
        void parkDome();
        void unparkDome();
        void openShutter();
        void closeShutter();
        /**
         * @brief Switch slaving to the mount on or off, for a dome that is not a roll-off roof
         * @return whether the command was sent
         */
        bool setAutoSync(bool enabled);

        // Sensor readings of the weather source in use

        /**
         * @brief Whether the sensor of this label has sent a reading since the weather source was chosen
         */
        bool hasSensorHistory(const QString &sensor) const
        {
            return m_SensorHistory.contains(sensor);
        }
        /**
         * @brief The readings of the sensor of this label, oldest first
         */
        QVector<SensorReading> sensorHistory(const QString &sensor) const
        {
            return m_SensorHistory.value(sensor);
        }
        /**
         * @brief On which side of 0 the readings of the sensor have been. BothSides for a sensor without readings.
         */
        SensorRange sensorRange(const QString &sensor) const
        {
            return m_SensorRanges.value(sensor, SensorRange::BothSides);
        }
        /**
         * @brief Forget all readings but the last of each sensor
         */
        void clearSensorHistory();

        /**
         * @brief Forget a device that has gone. If it is the weather source in use, the next one listed takes over,
         * or the one before it if it was the last. The saved default source does not change.
         */
        void removeDevice(const QSharedPointer<ISD::GenericDevice> &deviceRemoved);

    Q_SIGNALS:
        // A new log entry, or an empty text when the log was cleared
        Q_SCRIPTABLE void newLog(const QString &text);
        Q_SCRIPTABLE void newStatus(ISD::Weather::Status status);
        // The readings of the weather source in use: when they change, and again with each status it reports. They
        // are in the sensor history by then.
        void newWeatherData(const QJsonArray &data);
        // All readings but the last of each sensor are forgotten
        void sensorHistoryCleared();

        // The dome was set, or connected again and its properties are known: its capabilities and state can be shown.
        // It is in use when this is emitted.
        void domeReady();
        // The dome in use disconnected, or was removed
        void domeDisconnected();
        // What the dome in use reports
        void newDomeStatus(ISD::Dome::Status status);
        void newDomeParkStatus(ISD::ParkStatus status);
        void newShutterStatus(ISD::Dome::ShutterStatus status);
        void domePositionChanged(double azimuth);
        void domeAutoSyncChanged(bool enabled);

        void weatherSourceAdded(const QString &name);
        void weatherSourceRemoved(const QString &name);
        // Another weather source is in use. Its status follows.
        void weatherSourceChanged(ISD::Weather *source);
        // The weather source in use connected again and its properties are known
        void weatherSourceReady();
        // The weather source in use disconnected, or was removed
        void weatherSourceDisconnected();

    private:
        // The panel's unit test times its reading of a countdown with the timers (Tests/ekos/observatory)
        friend class ::TestObservatory;

        void setWeatherStatus(ISD::Weather::Status status);
        // Adds the readings to the sensor history and passes them on
        void processWeatherData(const QJsonArray &data);
        void startWarningTimer();
        void startAlertTimer();
        void execute(WeatherActions actions);

        // Logs the dome's shutter and park state, as it is when the dome is ready
        void logDomeState();
        void logDomeStatus(ISD::Dome::Status status);
        void logDomeParkStatus(ISD::ParkStatus status);
        void logShutterStatus(ISD::Dome::ShutterStatus status);
        // "Dome" or "Rolloff roof"
        QString domeName() const;

        // Newest entry first
        QStringList m_LogText;

        ISD::Weather *m_WeatherSource {nullptr};
        QList<ISD::Weather *> m_WeatherSources;
        ISD::Weather::Status m_WeatherStatus { ISD::Weather::WEATHER_IDLE };

        // sensor label -> readings, oldest first; the labels are assumed to be unique
        QMap<QString, QVector<SensorReading>> m_SensorHistory;
        QMap<QString, SensorRange> m_SensorRanges;

        ISD::Dome *m_Dome {nullptr};
        // The dome disconnected, and waits to be ready again
        bool m_DomeDisconnected {false};

        ObservatoryStatusControl m_StatusControl;

        QTimer m_WarningTimer, m_AlertTimer;
        WeatherActions m_WarningActions, m_AlertActions;
        bool m_WarningActionsActive {false}, m_AlertActionsActive {false};
};
}
