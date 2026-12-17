/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "driverinfo.h"

#include <QTest>

using DeviceDrivers = QList<QPair<QString, QString>>;

class TestDriverInfo : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void testMissingDrivers_data();
        void testMissingDrivers();
};

namespace
{
// Driver database entry as read from an INDI driver XML file:
// <device label="..."><driver name="...">executable</driver></device>
QSharedPointer<DriverInfo> knownDriver(const QString & label, const QString & name, const QString & exec)
{
    QSharedPointer<DriverInfo> driver(new DriverInfo(name));
    driver->setLabel(label);
    driver->setExecutable(exec);
    return driver;
}

QHash<QString, QSharedPointer<DriverInfo>> driverDatabase()
{
    QHash<QString, QSharedPointer<DriverInfo>> database;
    for (const auto &driver :
{
    knownDriver("Toupcam", "Touptek", "indi_toupcam_ccd"),
        knownDriver("Ogmacam", "OGMAVision", "indi_ogmacam_ccd"),
        knownDriver("iOptron v3", "iOptronV3", "indi_ioptronv3_telescope"),
        knownDriver("ZWO EAF", "ZWO EAF", "indi_asi_focuser"),
        knownDriver("No Exec", "No Exec Driver", "")
    })
    database.insert(driver->getLabel(), driver);
    return database;
}
}

void TestDriverInfo::testMissingDrivers_data()
{
    QTest::addColumn<QStringList>("labels");
    QTest::addColumn<DeviceDrivers>("devices");
    QTest::addColumn<QStringList>("expected");

    // Drivers started by KStars are renamed to their label
    QTest::newRow("driver name is the label")
            << QStringList{"ZWO EAF"}
    << DeviceDrivers{{"ZWO EAF", "indi_asi_focuser"}}
            << QStringList{};

    // Drivers started by the INDI Web Manager keep their own name (a remote profile with these drivers
    // was reported as "Unable to remotely establish" although all devices had connected)
    QTest::newRow("remote drivers with their own names")
            << QStringList{"Toupcam", "Ogmacam", "iOptron v3", "ZWO EAF"}
    << DeviceDrivers{{"Touptek", "indi_toupcam_ccd"}, {"OGMAVision", "indi_ogmacam_ccd"},
        {"iOptronV3", "indi_ioptronv3_telescope"}, {"ZWO EAF", "indi_asi_focuser"}}
            << QStringList{};

    QTest::newRow("matched by executable only")
            << QStringList{"Toupcam"}
    << DeviceDrivers{{"Some other name", "indi_toupcam_ccd"}}
            << QStringList{};

    QTest::newRow("matched by driver name only")
            << QStringList{"Toupcam"}
    << DeviceDrivers{{"Touptek", ""}}
            << QStringList{};

    // Each label is checked on its own
    QTest::newRow("one driver not running")
            << QStringList{"Toupcam", "iOptron v3"}
    << DeviceDrivers{{"Touptek", "indi_toupcam_ccd"}}
            << QStringList{"iOptron v3"};

    QTest::newRow("no devices")
            << QStringList{"Toupcam", "ZWO EAF"}
            << DeviceDrivers{}
            << QStringList{"Toupcam", "ZWO EAF"};

    // A driver missing from the local database can only be matched by its label
    QTest::newRow("unknown label matched by name")
            << QStringList{"Custom Driver"}
    << DeviceDrivers{{"Custom Driver", "indi_custom"}}
            << QStringList{};

    QTest::newRow("unknown label not running")
            << QStringList{"Custom Driver"}
    << DeviceDrivers{{"Touptek", "indi_toupcam_ccd"}}
            << QStringList{"Custom Driver"};

    // An empty executable must not match devices that report none either
    QTest::newRow("empty executables do not match")
            << QStringList{"No Exec"}
    << DeviceDrivers{{"Touptek", ""}}
            << QStringList{"No Exec"};
}

void TestDriverInfo::testMissingDrivers()
{
    QFETCH(QStringList, labels);
    QFETCH(DeviceDrivers, devices);
    QFETCH(QStringList, expected);

    QCOMPARE(DriverInfo::missingDrivers(labels, driverDatabase(), devices), expected);
}

QTEST_GUILESS_MAIN(TestDriverInfo)

#include "test_driverinfo.moc"
