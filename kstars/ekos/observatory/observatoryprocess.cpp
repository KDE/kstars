/*  Ekos Observatory Module: the logic of the observatory, without any widgets
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@t-online.de>
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "observatoryprocess.h"
#include "observatoryadaptor.h"

#include "kstarsdata.h"
#include "Options.h"

#include "ekos_observatory_debug.h"

#include <KLocalizedString>

#include <algorithm>

namespace Ekos
{
ObservatoryProcess::ObservatoryProcess(QObject *parent) : QObject(parent)
{
    qRegisterMetaType<ISD::Weather::Status>("ISD::Weather::Status");
    qDBusRegisterMetaType<ISD::Weather::Status>();

    new ObservatoryAdaptor(this);
    QDBusConnection::sessionBus().registerObject("/KStars/Ekos/Observatory", this);
}

void ObservatoryProcess::appendLogText(const QString &text)
{
    m_LogText.insert(0, i18nc("log entry; %1 is the date, %2 is the text", "%1 %2",
                              KStarsData::Instance()->lt().toString("yyyy-MM-ddThh:mm:ss"), text));

    qCInfo(KSTARS_EKOS_OBSERVATORY) << text;

    Q_EMIT newLog(text);
}

void ObservatoryProcess::clearLog()
{
    m_LogText.clear();
    Q_EMIT newLog(QString());
}

bool ObservatoryProcess::addWeatherSource(ISD::Weather *device)
{
    // No duplicates
    if (m_WeatherSources.contains(device))
        return false;

    m_WeatherSources.append(device);
    const QString deviceName = device->getDeviceName();
    Q_EMIT weatherSourceAdded(deviceName);

    // The first source is used, and so is the default one when it comes later
    if (m_WeatherSources.size() == 1 || deviceName == Options::defaultObservatoryWeatherSource())
        setWeatherSource(deviceName);

    return true;
}

QStringList ObservatoryProcess::weatherSourceNames() const
{
    QStringList names;
    for (const auto &oneWeatherSource : m_WeatherSources)
        names << oneWeatherSource->getDeviceName();
    return names;
}

void ObservatoryProcess::setWeatherSource(const QString &name)
{
    for (auto &oneWeatherSource : m_WeatherSources)
    {
        if (oneWeatherSource->getDeviceName() != name)
            continue;

        // Same source, ignore and return
        if (m_WeatherSource == oneWeatherSource)
            return;

        if (m_WeatherSource)
            m_WeatherSource->disconnect(this);

        m_WeatherSource = oneWeatherSource;

        connect(m_WeatherSource, &ISD::Weather::newStatus, this, &ObservatoryProcess::setWeatherStatus);
        connect(m_WeatherSource, &ISD::Weather::newData, this, &ObservatoryProcess::newWeatherData);
        connect(m_WeatherSource, &ISD::Weather::Disconnected, this, [this]()
        {
            setWeatherStatus(ISD::Weather::WEATHER_IDLE);
            Q_EMIT weatherSourceDisconnected();
        });
        // The properties of a device that connects again are only known once it is ready
        connect(m_WeatherSource, &ISD::Weather::ready, this, [this]()
        {
            setWeatherStatus(m_WeatherSource->status());
            Q_EMIT weatherSourceReady();
        });

        Q_EMIT weatherSourceChanged(m_WeatherSource);
        setWeatherStatus(m_WeatherSource->status());
        return;
    }
}

void ObservatoryProcess::setDefaultWeatherSource(const QString &name)
{
    Options::setDefaultObservatoryWeatherSource(name);
    setWeatherSource(name);
}

void ObservatoryProcess::removeDevice(const QSharedPointer<ISD::GenericDevice> &deviceRemoved)
{
    auto name = deviceRemoved->getDeviceName();

    const bool inUse = m_WeatherSource && m_WeatherSource->getDeviceName() == name;
    if (inUse)
    {
        m_WeatherSource->disconnect(this);
        m_WeatherSource = nullptr;
        setWeatherStatus(ISD::Weather::WEATHER_IDLE);
        Q_EMIT weatherSourceDisconnected();
    }

    // Count backwards, so that removing an entry does not move the ones still to check
    int removedAt = -1;
    for (int i = m_WeatherSources.size() - 1; i >= 0; i--)
    {
        if (m_WeatherSources.at(i)->getDeviceName() == name)
        {
            m_WeatherSources.removeAt(i);
            removedAt = i;
            Q_EMIT weatherSourceRemoved(name);
        }
    }

    // The next source listed takes over, or the one before it if it was the last. The saved default stays as it is:
    // only the user's choice changes it, and the default is used again when it comes back.
    if (inUse && removedAt >= 0 && !m_WeatherSources.isEmpty())
        setWeatherSource(m_WeatherSources.at(std::min(removedAt,
                                             static_cast<int>(m_WeatherSources.size()) - 1))->getDeviceName());
}

void ObservatoryProcess::setWeatherStatus(ISD::Weather::Status status)
{
    if (status != m_WeatherStatus)
    {
        switch (status)
        {
            case ISD::Weather::WEATHER_OK:
                appendLogText(i18n("Weather is OK"));
                break;
            case ISD::Weather::WEATHER_WARNING:
                appendLogText(i18n("Weather Warning"));
                break;
            case ISD::Weather::WEATHER_ALERT:
                appendLogText(i18n("Weather Alert"));
                break;
            default:
                break;
        }

        m_WeatherStatus = status;
        Q_EMIT newStatus(m_WeatherStatus);
    }

    // update weather sensor data
    if (m_WeatherSource)
        Q_EMIT newWeatherData(m_WeatherSource->data());
}
}
