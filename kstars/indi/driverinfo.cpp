/*
    SPDX-FileCopyrightText: 2012 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "driverinfo.h"

#include "clientmanager.h"
#include "deviceinfo.h"
#include "servermanager.h"

#include <basedevice.h>

#include <QDebug>

#include <algorithm>

DriverInfo::DriverInfo(const QString &inName)
{
    uniqueLabel.clear();
    name = inName;

    m_Manufacturer = "Others";
    hostname = "localhost";
    port     = -1;
    userPort = -1;
}

DriverInfo::DriverInfo(DriverInfo *driver)
{
    name          = driver->getName();
    label         = driver->getLabel();
    uniqueLabel   = driver->getUniqueLabel();
    exec          = driver->getExecutable();
    version       = driver->getVersion();
    m_Manufacturer = driver->manufacturer();
    userPort      = driver->getUserPort();
    skelFile      = driver->getSkeletonFile();
    port          = driver->getPort();
    hostname      = driver->getHost();
    remotePort    = driver->getRemotePort();
    remoteHostname = driver->getRemoteHost();
    type          = driver->getType();
    serverState   = driver->getServerState();
    clientState   = driver->getClientState();
    driverSource  = driver->getDriverSource();
    serverManager = driver->getServerManager();
    clientManager = driver->getClientManager();
    auxInfo       = driver->getAuxInfo();
    devices       = driver->getDevices();
}

QSharedPointer<DriverInfo> DriverInfo::clone(bool resetClone)
{
    QSharedPointer<DriverInfo> clone(new DriverInfo(this));
    if (resetClone)
    {
        clone->reset();
        clone->resetDevices();
    }
    return clone;
}

QStringList DriverInfo::missingDrivers(const QStringList &labels,
                                       const QHash<QString, QSharedPointer<DriverInfo>> &knownDrivers,
                                       const QList<QPair<QString, QString>> &devices)
{
    QStringList missing;

    for (const auto &label : labels)
    {
        const auto known = knownDrivers.value(label);
        const bool found = std::any_of(devices.cbegin(), devices.cend(), [&label, &known](const auto & device)
        {
            if (device.first == label)
                return true;
            if (known.isNull())
                return false;
            return (!known->getName().isEmpty() && device.first == known->getName())
                   || (!known->getExecutable().isEmpty() && device.second == known->getExecutable());
        });

        if (!found)
            missing << label;
    }

    return missing;
}

DriverInfo::~DriverInfo() = default;

void DriverInfo::reset()
{
    serverState   = false;
    clientState   = false;
    serverManager = nullptr;
    clientManager = nullptr;
}

QString DriverInfo::getServerBuffer() const
{
    if (serverManager != nullptr)
        return serverManager->getLogBuffer();

    return QString();
}

void DriverInfo::setServerState(bool inState)
{
    if (inState == serverState)
        return;

    serverState = inState;

    if (serverState == false)
        serverManager = nullptr;

    Q_EMIT deviceStateChanged();
}

void DriverInfo::setClientState(bool inState)
{
    if (inState == clientState)
        return;

    clientState = inState;

    if (clientState == false)
        clientManager = nullptr;

    Q_EMIT deviceStateChanged();
}

void DriverInfo::setServerManager(ServerManager *newServerManager)
{
    serverManager = newServerManager;
}

ServerManager * DriverInfo::getServerManager() const
{
    return serverManager;
}

void DriverInfo::setClientManager(ClientManager *newClientManager)
{
    clientManager = newClientManager;
}

ClientManager * DriverInfo::getClientManager() const
{
    return clientManager;
}

void DriverInfo::addDevice(const QSharedPointer<DeviceInfo> &idv)
{
    devices.append(idv);
}

void DriverInfo::removeDevice(const QSharedPointer<DeviceInfo> &idv)
{
    devices.removeOne(idv);
}

QSharedPointer<DeviceInfo> DriverInfo::getDevice(const QString &deviceName) const
{
    for (auto &idv : devices)
    {
        if (idv->getDeviceName() == deviceName)
            return idv;
    }

    return nullptr;
}
QVariantMap DriverInfo::getAuxInfo() const
{
    return auxInfo;
}

void DriverInfo::setAuxInfo(const QVariantMap &value)
{
    auxInfo = value;
}

void DriverInfo::addAuxInfo(const QString &key, const QVariant &value)
{
    auxInfo[key] = value;
}

QString DriverInfo::manufacturer() const
{
    return m_Manufacturer;
}

void DriverInfo::setManufacturer(const QString &Manufacturer)
{
    m_Manufacturer = Manufacturer;
}

void DriverInfo::setUniqueLabel(const QString &inUniqueLabel)
{
    // N.B. We NEVER set unique label for multiple devices per driver "driver"
    if (auxInfo.value("mdpd", false).toBool() == true || driverSource >= HOST_SOURCE)
        return;

    uniqueLabel = inUniqueLabel;
}

QJsonObject DriverInfo::startupShutdownRule() const
{
    return m_StartupShutdownRule;
}

void DriverInfo::setStartupShutdownRule(const QJsonObject &value)
{
    m_StartupShutdownRule = value;
}
