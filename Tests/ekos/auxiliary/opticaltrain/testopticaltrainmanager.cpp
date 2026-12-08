/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/auxiliary/opticaltrainmanager.h"

#include <QJsonObject>
#include <QStandardPaths>
#include <QTest>

using Ekos::OpticalTrainManager;

/**
 * The optical train manager before Ekos gave it a profile: EkosLive accepts train commands as soon as Ekos started,
 * while the profile is only set once every device is ready.
 */
class TestOpticalTrainManager : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void testCommandsWithoutProfile();
};

void TestOpticalTrainManager::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

void TestOpticalTrainManager::cleanupTestCase()
{
    OpticalTrainManager::release();
}

void TestOpticalTrainManager::testCommandsWithoutProfile()
{
    auto manager = OpticalTrainManager::Instance();
    QVERIFY(manager != nullptr);

    // train_add (Sentry KSTARS-SJ)
    manager->addOpticalTrain(QJsonObject{{"name", "Primary"}, {"camera", "CCD Simulator"}});
    QVERIFY(manager->getOpticalTrains().isEmpty());

    // train_update, train_delete and train_reset
    QVERIFY(!manager->setOpticalTrain(QJsonObject{{"id", 1}, {"name", "Primary"}}));
    QVERIFY(!manager->removeOpticalTrain("Primary"));
    manager->reset();
    QVERIFY(manager->getOpticalTrains().isEmpty());
}

QTEST_MAIN(TestOpticalTrainManager)

#include "testopticaltrainmanager.moc"
