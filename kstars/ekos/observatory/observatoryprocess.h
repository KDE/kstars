/*  Ekos Observatory Module: the logic of the observatory, without any widgets
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@t-online.de>
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "indi/indiweather.h"

#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QSharedPointer>
#include <QStringList>

namespace Ekos
{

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

        /**
         * @brief Forget a device that has gone. If it is the weather source in use, the next one listed takes over,
         * or the one before it if it was the last. The saved default source does not change.
         */
        void removeDevice(const QSharedPointer<ISD::GenericDevice> &deviceRemoved);

    Q_SIGNALS:
        // A new log entry, or an empty text when the log was cleared
        Q_SCRIPTABLE void newLog(const QString &text);
        Q_SCRIPTABLE void newStatus(ISD::Weather::Status status);
        // The readings of the weather source in use: when they change, and again with each status it reports
        void newWeatherData(const QJsonArray &data);

        void weatherSourceAdded(const QString &name);
        void weatherSourceRemoved(const QString &name);
        // Another weather source is in use. Its status follows.
        void weatherSourceChanged(ISD::Weather *source);
        // The weather source in use connected again and its properties are known
        void weatherSourceReady();
        // The weather source in use disconnected, or was removed
        void weatherSourceDisconnected();

    private:
        void setWeatherStatus(ISD::Weather::Status status);

        // Newest entry first
        QStringList m_LogText;

        ISD::Weather *m_WeatherSource {nullptr};
        QList<ISD::Weather *> m_WeatherSources;
        ISD::Weather::Status m_WeatherStatus { ISD::Weather::WEATHER_IDLE };
};
}
