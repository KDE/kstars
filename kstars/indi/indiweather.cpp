/*
    SPDX-FileCopyrightText: 2015 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "indiweather.h"
#include "weatheradaptor.h"

#include <basedevice.h>
#include <QJsonObject>
#include <QtDBus/qdbusmetatype.h>

namespace ISD
{

Weather::Weather(GenericDevice *parent) : ConcreteDevice(parent)
{
    qRegisterMetaType<ISD::Weather::Status>("ISD::Weather::Status");
    qDBusRegisterMetaType<ISD::Weather::Status>();

    new WeatherAdaptor(this);
    m_DBusObjectPath = QString("/KStars/INDI/Weather/%1").arg(getID());
    QDBusConnection::sessionBus().registerObject(m_DBusObjectPath, this);

    // Report the status again after the device has reconnected, even if it is still the same
    connect(this, &ConcreteDevice::Disconnected, this, [this]()
    {
        m_WeatherStatus = WEATHER_IDLE;
    });
}

void Weather::processLight(INDI::Property prop)
{
    auto lvp = prop.getLight();
    if (lvp->isNameMatch("WEATHER_STATUS"))
    {
        Status currentStatus = static_cast<Status>(lvp->s);
        if (currentStatus != m_WeatherStatus)
        {
            m_WeatherStatus = currentStatus;
            Q_EMIT newStatus(m_WeatherStatus);
        }
    }
}

void Weather::processNumber(INDI::Property prop)
{
    auto nvp = prop.getNumber();

    if (nvp->isNameMatch("WEATHER_PARAMETERS"))
    {
        m_Data = QJsonArray();

        // read all sensor values received
        for (int i = 0; i < nvp->nnp; i++)
        {
            auto number = nvp->at(i);
            QJsonObject sensor =
            {
                {"name", number->getName()},
                {"label", number->getLabel()},
                {"value", number->getValue()}
            };
            m_Data.push_back(sensor);
        }
        Q_EMIT newData(m_Data);
        Q_EMIT newJSONData(QJsonDocument(m_Data).toJson());
    }
}

Weather::Status Weather::status()
{
    auto weatherLP = getLight("WEATHER_STATUS");

    if (!weatherLP)
        return WEATHER_IDLE;

    // Do not update m_WeatherStatus here, otherwise processLight() would miss the change and not report it
    return static_cast<Status>(weatherLP.getState());
}

int Weather::refreshPeriod()
{
    auto updateNP = getNumber("WEATHER_UPDATE");

    if (!updateNP)
        return 0;

    return static_cast<int>(updateNP[0].getValue());
}

void Weather::setRefreshPeriod(int value)
{
    auto updateNP = getNumber("WEATHER_UPDATE");

    if (!updateNP)
        return;

    updateNP[0].setValue(value);
    sendNewProperty(updateNP);
}

bool Weather::refresh()
{
    auto refreshSP = getSwitch("WEATHER_REFRESH");

    if (!refreshSP.isValid())
        return false;


    refreshSP.reset();
    refreshSP[0].setState(ISS_ON);
    sendNewProperty(refreshSP);

    return true;

}
}

#ifndef KSTARS_LITE
QDBusArgument &operator<<(QDBusArgument &argument, const ISD::Weather::Status &source)
{
    argument.beginStructure();
    argument << static_cast<int>(source);
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, ISD::Weather::Status &dest)
{
    int a;
    argument.beginStructure();
    argument >> a;
    argument.endStructure();
    dest = static_cast<ISD::Weather::Status>(a);
    return argument;
}
#endif
