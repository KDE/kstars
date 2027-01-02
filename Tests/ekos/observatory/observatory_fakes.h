/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

// Fake INDI devices for the observatory tests, and what the tests share

#pragma once

#include "indi/clientmanager.h"
#include "indi/deviceinfo.h"
#include "indi/driverinfo.h"
#include "indi/indidome.h"
#include "indi/indistd.h"
#include "indi/indiweather.h"

#include <parentdevice.h>

#include <QMap>
#include <QRegularExpression>
#include <QSharedPointer>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>

#include <memory>

namespace ObservatoryTest
{
// An INDI device that is not connected to any server. Commands sent to it only change its own properties,
// where the tests read them back.
struct FakeDevice
{
    FakeDevice(const QString &name, ClientManager *manager) : base(INDI::ParentDevice::Valid)
    {
        base.setDeviceName(name.toLatin1().constData());
        QSharedPointer<DriverInfo> driver(new DriverInfo(name));
        QSharedPointer<DeviceInfo> info(new DeviceInfo(driver, base));
        generic.reset(new ISD::GenericDevice(info, manager));
    }

    void addSwitch(const char *property, const char *first, const char *second)
    {
        INDI::PropertySwitch sp(2);
        sp[0].fill(first, first, ISS_OFF);
        sp[1].fill(second, second, ISS_OFF);
        sp.fill(base.getDeviceName(), property, property, "Main", IP_RW, ISR_ATMOST1, 0, IPS_IDLE);
        base.registerProperty(sp);
    }

    bool isOn(const char *property, const char *element) const
    {
        auto sp = base.getSwitch(property);
        auto widget = sp.isValid() ? sp.findWidgetByName(element) : nullptr;
        return widget != nullptr && widget->getState() == ISS_ON;
    }

    // Puts a switch into the state its driver reports, without telling KStars
    void setSwitch(const char *property, const char *element, IPState state)
    {
        auto sp = base.getSwitch(property);
        sp.reset();
        sp.findWidgetByName(element)->setState(ISS_ON);
        sp.setState(state);
    }

    INDI::ParentDevice base;
    QSharedPointer<ISD::GenericDevice> generic;
};

struct FakeDome : FakeDevice
{
    FakeDome(ClientManager *manager, bool withShutter, bool rolloffRoof = false, bool withMotion = false,
             bool withPark = true)
        : FakeDevice("Fake Dome", manager)
    {
        if (withPark)
            addSwitch("DOME_PARK", "PARK", "UNPARK");
        // A roll-off roof opens and closes with DOME_MOTION too, but has no position
        if (withMotion || rolloffRoof)
            addSwitch("DOME_MOTION", "DOME_CW", "DOME_CCW");
        if (withMotion)
        {
            INDI::PropertySwitch abort(1);
            abort[0].fill("ABORT", "Abort", ISS_OFF);
            abort.fill(base.getDeviceName(), "DOME_ABORT_MOTION", "Abort", "Main", IP_RW, ISR_ATMOST1, 0, IPS_IDLE);
            base.registerProperty(abort);
            INDI::PropertyNumber relative(1);
            relative[0].fill("DOME_RELATIVE_POSITION", "Degrees", "%6.2f", -180, 180, 1, 0);
            relative.fill(base.getDeviceName(), "REL_DOME_POSITION", "Relative Position", "Main", IP_RW, 0, IPS_IDLE);
            base.registerProperty(relative);
        }
        if (withShutter)
            addSwitch("DOME_SHUTTER", "SHUTTER_OPEN", "SHUTTER_CLOSE");
        if (!rolloffRoof)
        {
            addSwitch("DOME_AUTOSYNC", "DOME_AUTOSYNC_ENABLE", "DOME_AUTOSYNC_DISABLE");
            INDI::PropertyNumber position(1);
            position[0].fill("DOME_ABSOLUTE_POSITION", "Degrees", "%6.2f", 0, 360, 1, 0);
            position.fill(base.getDeviceName(), "ABS_DOME_POSITION", "Absolute Position", "Main", IP_RW, 0, IPS_IDLE);
            base.registerProperty(position);
        }
        dome.reset(new ISD::Dome(generic.get()));
        dome->registeProperties();
    }

    bool parkSent() const
    {
        return isOn("DOME_PARK", "PARK");
    }
    bool closeShutterSent() const
    {
        return isOn("DOME_SHUTTER", "SHUTTER_CLOSE");
    }

    std::unique_ptr<ISD::Dome> dome;
};

struct FakeWeather : FakeDevice
{
    FakeWeather(const QString &name, ClientManager *manager, ISD::Weather::Status status = ISD::Weather::WEATHER_OK)
        : FakeDevice(name, manager)
    {
        INDI::PropertyLight lp(1);
        lp[0].fill("WEATHER_FORECAST", "Weather", IPS_IDLE);
        lp.fill(base.getDeviceName(), "WEATHER_STATUS", "Status", "Main", static_cast<IPState>(status));
        base.registerProperty(lp);
        weather.reset(new ISD::Weather(generic.get()));
    }

    // The INDI client changes the property first, and KStars hears about it afterwards
    void changeProperty(ISD::Weather::Status status)
    {
        base.getLight("WEATHER_STATUS").setState(static_cast<IPState>(status));
    }
    void notify()
    {
        generic->updateProperty(base.getLight("WEATHER_STATUS"));
    }
    void report(ISD::Weather::Status status)
    {
        changeProperty(status);
        notify();
    }

    // The readings of a weather station are the numbers of WEATHER_PARAMETERS, with the sensor as label
    void addSensors(const QStringList &labels)
    {
        INDI::PropertyNumber np(labels.size());
        for (int i = 0; i < labels.size(); i++)
        {
            const QByteArray name = QString("SENSOR_%1").arg(i).toLatin1(), label = labels.at(i).toLatin1();
            np[i].fill(name.constData(), label.constData(), "%.2f", -1000, 1000, 0, 0);
        }
        np.fill(base.getDeviceName(), "WEATHER_PARAMETERS", "Parameters", "Main", IP_RO, 0, IPS_OK);
        base.registerProperty(np);
    }
    void reportValues(const QList<double> &values)
    {
        auto np = base.getNumber("WEATHER_PARAMETERS");
        for (int i = 0; i < values.size(); i++)
            np[i].setValue(values.at(i));
        generic->updateProperty(np);
    }

    std::unique_ptr<ISD::Weather> weather;
};

// Stands in for an INDI server and records the commands KStars sends to it
struct RecordingServer
{
    bool start(ClientManager *manager)
    {
        if (!server.listen(QHostAddress::LocalHost))
            return false;
        manager->setServer("127.0.0.1", server.serverPort());
        return manager->connectServer() && server.waitForNewConnection(5000)
               && (socket = server.nextPendingConnection()) != nullptr;
    }

    // How many commands for each property arrived since the last call
    QMap<QString, int> commands()
    {
        // What arrived while the test ran the event loop is not announced again
        received += socket->readAll();
        while (socket->waitForReadyRead(200))
            received += socket->readAll();
        QMap<QString, int> counts;
        static const QRegularExpression command("<new\\w+Vector[^>]*\\sname=[\"']([A-Z_]+)[\"']");
        auto matches = command.globalMatch(QString::fromLatin1(received));
        while (matches.hasNext())
            counts[matches.next().captured(1)]++;
        received.clear();
        return counts;
    }

    QTcpServer server;
    QTcpSocket *socket {nullptr};
    QByteArray received;
};

// Long enough for a zero delay to expire
constexpr int SETTLE_MS = 100;

const QString TEMPERATURE = "Temperature (C)";
const QString WIND = "Wind (kph)";
}
