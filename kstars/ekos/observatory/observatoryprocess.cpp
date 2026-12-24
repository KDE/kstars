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

    // read the default values
    m_WarningActionsActive = Options::warningActionsActive();
    m_WarningActions.parkDome = Options::weatherWarningCloseDome();
    m_WarningActions.closeShutter = Options::weatherWarningCloseShutter();
    m_WarningActions.delay = Options::weatherWarningDelay();
    m_AlertActionsActive = Options::alertActionsActive();
    m_AlertActions.parkDome = Options::weatherAlertCloseDome();
    m_AlertActions.closeShutter = Options::weatherAlertCloseShutter();
    m_AlertActions.delay = Options::weatherAlertDelay();

    // not implemented yet
    m_WarningActions.stopScheduler = false;
    m_AlertActions.stopScheduler = false;

    m_WarningTimer.setSingleShot(true);
    m_AlertTimer.setSingleShot(true);

    connect(&m_WarningTimer, &QTimer::timeout, this, [this]()
    {
        execute(m_WarningActions);
    });
    connect(&m_AlertTimer, &QTimer::timeout, this, [this]()
    {
        execute(m_AlertActions);
    });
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

        // The readings of the previous source do not belong to the new one, even for sensors of the same name
        m_SensorHistory.clear();
        m_SensorRanges.clear();

        connect(m_WeatherSource, &ISD::Weather::newStatus, this, &ObservatoryProcess::setWeatherStatus);
        connect(m_WeatherSource, &ISD::Weather::newData, this, &ObservatoryProcess::processWeatherData);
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

    if (m_Dome && m_Dome->getDeviceName() == name)
        setDome(nullptr);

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
                m_WarningTimer.stop();
                m_AlertTimer.stop();
                break;
            case ISD::Weather::WEATHER_WARNING:
                appendLogText(i18n("Weather Warning"));
                m_AlertTimer.stop();
                startWarningTimer();
                break;
            case ISD::Weather::WEATHER_ALERT:
                appendLogText(i18n("Weather Alert"));
                m_WarningTimer.stop();
                startAlertTimer();
                break;
            default:
                break;
        }

        m_WeatherStatus = status;
        Q_EMIT newStatus(m_WeatherStatus);
    }

    // update weather sensor data
    if (m_WeatherSource)
        processWeatherData(m_WeatherSource->data());
}

void ObservatoryProcess::setWarningActions(WeatherActions actions)
{
    if (m_WeatherSource)
    {
        m_WarningActions = actions;
        Options::setWeatherWarningCloseDome(actions.parkDome);
        Options::setWeatherWarningCloseShutter(actions.closeShutter);
        Options::setWeatherWarningDelay(actions.delay);

        if (m_WeatherSource->status() == ISD::Weather::WEATHER_WARNING)
            startWarningTimer();
    }
}

void ObservatoryProcess::setAlertActions(WeatherActions actions)
{
    if (m_WeatherSource)
    {
        m_AlertActions = actions;
        Options::setWeatherAlertCloseDome(actions.parkDome);
        Options::setWeatherAlertCloseShutter(actions.closeShutter);
        Options::setWeatherAlertDelay(actions.delay);

        if (m_WeatherSource->status() == ISD::Weather::WEATHER_ALERT)
            startAlertTimer();
    }
}

void ObservatoryProcess::setWarningActionsActive(bool active)
{
    m_WarningActionsActive = active;
    Options::setWarningActionsActive(active);

    // stop warning actions if deactivated
    if (!active && m_WarningTimer.isActive())
        m_WarningTimer.stop();
    // start warning timer if activated
    else if (m_WeatherSource && m_WeatherSource->status() == ISD::Weather::WEATHER_WARNING)
        startWarningTimer();
}

void ObservatoryProcess::setAlertActionsActive(bool active)
{
    m_AlertActionsActive = active;
    Options::setAlertActionsActive(active);

    // stop alert actions if deactivated
    if (!active && m_AlertTimer.isActive())
        m_AlertTimer.stop();
    // start alert timer if activated
    else if (m_WeatherSource && m_WeatherSource->status() == ISD::Weather::WEATHER_ALERT)
        startAlertTimer();
}

void ObservatoryProcess::startWarningTimer()
{
    if (m_WarningActionsActive && (m_WarningActions.parkDome || m_WarningActions.closeShutter
                                   || m_WarningActions.stopScheduler))
    {
        if (!m_WarningTimer.isActive())
            m_WarningTimer.start(static_cast<int>(m_WarningActions.delay * 1000));
    }
    else if (m_WarningTimer.isActive())
        m_WarningTimer.stop();
}

void ObservatoryProcess::startAlertTimer()
{
    if (m_AlertActionsActive && (m_AlertActions.parkDome || m_AlertActions.closeShutter || m_AlertActions.stopScheduler))
    {
        if (!m_AlertTimer.isActive())
            m_AlertTimer.start(static_cast<int>(m_AlertActions.delay * 1000));
    }
    else if (m_AlertTimer.isActive())
        m_AlertTimer.stop();
}

int ObservatoryProcess::warningCountdown() const
{
    return m_WarningTimer.isActive() ? m_WarningTimer.remainingTime() / 1000 : -1;
}

int ObservatoryProcess::alertCountdown() const
{
    return m_AlertTimer.isActive() ? m_AlertTimer.remainingTime() / 1000 : -1;
}

void ObservatoryProcess::execute(WeatherActions actions)
{
    if (!m_Dome)
        return;

    if (m_Dome->hasShutter() && actions.closeShutter)
        m_Dome->closeShutter();
    if (actions.parkDome)
        m_Dome->park();
}


void ObservatoryProcess::setStatusControl(ObservatoryStatusControl control)
{
    m_StatusControl = control;
    Options::setObservatoryStatusUseDome(control.useDome);
    Options::setObservatoryStatusUseShutter(control.useShutter);
    Options::setObservatoryStatusUseWeather(control.useWeather);
}


void ObservatoryProcess::processWeatherData(const QJsonArray &data)
{
    if (!data.empty())
    {
        const qint64 now = KStarsData::Instance()->lt().toSecsSinceEpoch();

        for (const auto &oneEntry : std::as_const(data))
        {
            const QString label = oneEntry[QString("label")].toString();
            const double value = oneEntry[QString("value")].toDouble();
            const SensorRange side = value > 0 ? SensorRange::AboveZero :
                                     (value < 0 ? SensorRange::BelowZero : SensorRange::BothSides);

            if (!m_SensorHistory.contains(label))
                m_SensorRanges[label] = side;
            // a sensor whose readings cross 0 keeps both sides in view
            else if (m_SensorRanges[label] != side && side != SensorRange::BothSides)
                m_SensorRanges[label] = SensorRange::BothSides;

            m_SensorHistory[label].append({now, value});
        }
    }

    Q_EMIT newWeatherData(data);
}

void ObservatoryProcess::clearSensorHistory()
{
    for (auto &oneHistory : m_SensorHistory)
    {
        // we keep only the last one
        if (oneHistory.size() > 1)
            oneHistory.remove(0, oneHistory.size() - 1);
    }

    Q_EMIT sensorHistoryCleared();
}


bool ObservatoryProcess::setDome(ISD::Dome *device)
{
    if (m_Dome == device)
        return false;

    if (m_Dome)
        m_Dome->disconnect(this);

    m_Dome = device;

    if (m_Dome == nullptr)
    {
        m_DomeDisconnected = true;
        Q_EMIT domeDisconnected();
        return true;
    }

    m_DomeDisconnected = false;

    // A driver defines its properties again only after it reports the connection, and ISD::Dome forgets that the
    // dome can park when it disconnects. Once the dome is ready, its controls can be shown as when it was set.
    connect(m_Dome, &ISD::Dome::ready, this, [this]()
    {
        if (!m_DomeDisconnected)
            return;

        m_DomeDisconnected = false;
        Q_EMIT domeReady();
        logDomeState();
    });
    connect(m_Dome, &ISD::Dome::Disconnected, this, [this]()
    {
        m_DomeDisconnected = true;
        Q_EMIT domeDisconnected();
    });

    connect(m_Dome, &ISD::Dome::newStatus, this, [this](ISD::Dome::Status status)
    {
        qCDebug(KSTARS_EKOS_OBSERVATORY) << "Setting dome status to " << status;
        Q_EMIT newDomeStatus(status);
        logDomeStatus(status);
    });
    connect(m_Dome, &ISD::Dome::newParkStatus, this, [this](ISD::ParkStatus status)
    {
        qCDebug(KSTARS_EKOS_OBSERVATORY) << "Setting dome park status to " << status;
        Q_EMIT newDomeParkStatus(status);
        logDomeParkStatus(status);
    });
    connect(m_Dome, &ISD::Dome::newShutterStatus, this, [this](ISD::Dome::ShutterStatus status)
    {
        qCDebug(KSTARS_EKOS_OBSERVATORY) << "Setting shutter status to " << status;
        Q_EMIT newShutterStatus(status);
        logShutterStatus(status);
    });
    connect(m_Dome, &ISD::Dome::positionChanged, this, &ObservatoryProcess::domePositionChanged);
    connect(m_Dome, &ISD::Dome::newAutoSyncStatus, this, &ObservatoryProcess::domeAutoSyncChanged);

    Q_EMIT domeReady();
    logDomeState();

    return true;
}

void ObservatoryProcess::setDomePosition(double azimuth)
{
    if (m_Dome)
        m_Dome->setPosition(azimuth);
}

void ObservatoryProcess::setDomeRelativePosition(double degrees)
{
    if (m_Dome)
        m_Dome->setRelativePosition(degrees);
}

void ObservatoryProcess::moveDome(ISD::Dome::DomeDirection direction, ISD::Dome::DomeMotionCommand command)
{
    if (m_Dome)
        m_Dome->moveDome(direction, command);
}

void ObservatoryProcess::abortDome()
{
    if (m_Dome)
        m_Dome->abort();
}

void ObservatoryProcess::parkDome()
{
    if (m_Dome && m_Dome->canPark())
        m_Dome->park();
}

void ObservatoryProcess::unparkDome()
{
    if (m_Dome && m_Dome->canPark())
        m_Dome->unpark();
}

void ObservatoryProcess::openShutter()
{
    if (m_Dome && m_Dome->hasShutter())
        m_Dome->openShutter();
}

void ObservatoryProcess::closeShutter()
{
    if (m_Dome && m_Dome->hasShutter())
        m_Dome->closeShutter();
}

bool ObservatoryProcess::setAutoSync(bool enabled)
{
    if (m_Dome == nullptr || m_Dome->isRolloffRoof())
        return false;

    m_Dome->setAutoSync(enabled);
    return true;
}

QString ObservatoryProcess::domeName() const
{
    return m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome");
}

void ObservatoryProcess::logDomeState()
{
    if (m_Dome->hasShutter())
        logShutterStatus(m_Dome->shutterStatus());
    logDomeParkStatus(m_Dome->parkStatus());
}

void ObservatoryProcess::logDomeStatus(ISD::Dome::Status status)
{
    switch (status)
    {
        case ISD::Dome::DOME_ERROR:
            appendLogText(i18n("%1 error. See INDI log for details.", domeName()));
            break;
        case ISD::Dome::DOME_IDLE:
            appendLogText(i18n("%1 is idle.", domeName()));
            break;
        case ISD::Dome::DOME_MOVING_CW:
            appendLogText(m_Dome->isRolloffRoof() ? i18n("Rolloff roof opening...") : i18n("Dome is moving clockwise..."));
            break;
        case ISD::Dome::DOME_MOVING_CCW:
            appendLogText(m_Dome->isRolloffRoof() ? i18n("Rolloff roof is closing...") :
                          i18n("Dome is moving counter clockwise..."));
            break;
        case ISD::Dome::DOME_PARKED:
            appendLogText(i18n("%1 is parked.", domeName()));
            break;
        case ISD::Dome::DOME_PARKING:
            appendLogText(i18n("%1 is parking...", domeName()));
            break;
        case ISD::Dome::DOME_UNPARKING:
            appendLogText(i18n("%1 is unparking...", domeName()));
            break;
        case ISD::Dome::DOME_TRACKING:
            appendLogText(i18n("%1 is tracking.", domeName()));
            break;
    }
}

void ObservatoryProcess::logDomeParkStatus(ISD::ParkStatus status)
{
    if (status == ISD::PARK_ERROR)
        appendLogText(i18n("%1 parking or unparking failed. See INDI log for details.", domeName()));
}

void ObservatoryProcess::logShutterStatus(ISD::Dome::ShutterStatus status)
{
    switch (status)
    {
        case ISD::Dome::SHUTTER_OPEN:
            appendLogText(i18n("Shutter is open."));
            break;
        case ISD::Dome::SHUTTER_OPENING:
            appendLogText(i18n("Shutter is opening..."));
            break;
        case ISD::Dome::SHUTTER_CLOSED:
            appendLogText(i18n("Shutter is closed."));
            break;
        case ISD::Dome::SHUTTER_CLOSING:
            appendLogText(i18n("Shutter is closing..."));
            break;
        default:
            break;
    }
}

}
