/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "testekoslivedevicename.h"

#include "ekos/ekoslive/ekosliveclient.h"
#include "Options.h"

#include <QStandardPaths>
#include <QSysInfo>
#include <QTest>

QTEST_GUILESS_MAIN(TestEkosLiveDeviceName)

void TestEkosLiveDeviceName::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

void TestEkosLiveDeviceName::init()
{
    Options::self()->setDefaults();
}

void TestEkosLiveDeviceName::testDefaultIsHostName()
{
    // Several devices of one account must not all have the same name
    QCOMPARE(Options::ekosLiveObservatory(), QSysInfo::machineHostName());
    QVERIFY(!Options::ekosLiveObservatoryLinked());
}

void TestEkosLiveDeviceName::testSetByServer()
{
    // The server uses the option_set command, which finds the options by these names
    QVERIFY(Options::self()->setProperty("ekosLiveObservatory", QStringLiteral("Ridge")));
    QVERIFY(Options::self()->setProperty("ekosLiveObservatoryLinked", true));
    QCOMPARE(Options::ekosLiveObservatory(), QStringLiteral("Ridge"));
    QVERIFY(Options::ekosLiveObservatoryLinked());

    // Unlinked: the name stays
    QVERIFY(Options::self()->setProperty("ekosLiveObservatoryLinked", false));
    QCOMPARE(Options::ekosLiveObservatory(), QStringLiteral("Ridge"));
    QVERIFY(!Options::ekosLiveObservatoryLinked());
}

void TestEkosLiveDeviceName::testAccountChange_data()
{
    QTest::addColumn<QString>("user");
    QTest::addColumn<bool>("linked");
    QTest::newRow("same account") << "jane" << true;
    QTest::newRow("another account") << "john" << false;
}

void TestEkosLiveDeviceName::testAccountChange()
{
    QFETCH(QString, user);
    QFETCH(bool, linked);

    Options::setEkosLiveUsername("jane");
    Options::setEkosLiveObservatoryLinked(true);

    EkosLive::Client::saveUsername(user);
    QCOMPARE(Options::ekosLiveUsername(), user);
    QCOMPARE(Options::ekosLiveObservatoryLinked(), linked);
}
