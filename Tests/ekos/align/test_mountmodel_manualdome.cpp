/*
    SPDX-FileCopyrightText: 2026 KStars Team

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "test_mountmodel_manualdome.h"
#include "../../testhelpers.h"

#include "ekos/align/mountmodel.h"

#include "kstarsdata.h"

#include <QtTest>

void TestMountModelManualDome::initTestCase()
{
    // The Mount Model Tool builds its star list from the catalog, so a fully
    // initialised KStarsData is needed before the dialog is created.
    KTEST_BEGIN();

    KStarsData *data = KStarsData::Create();
    QVERIFY2(data != nullptr, "KStarsData::Create() returned null");
    QVERIFY2(data->initialize(), "KStarsData::initialize() failed");
}

void TestMountModelManualDome::cleanupTestCase()
{
    KTEST_END();
}

void TestMountModelManualDome::testDefaults()
{
    Ekos::MountModel model(nullptr);

    QVERIFY(!model.manualDomePauseRequested());
    QVERIFY(!model.isWaitingForManualDome());
    QVERIFY(!model.domeReadyB->isEnabled());
}

void TestMountModelManualDome::testHoldAndRelease()
{
    Ekos::MountModel model(nullptr);
    model.slotAddAlignPoint();
    model.manualDomeBox->setChecked(true);
    QVERIFY(model.manualDomePauseRequested());

    // A finished slew puts the current point on hold instead of capturing it.
    model.waitForManualDome();
    QVERIFY(model.isWaitingForManualDome());
    QVERIFY(model.domeReadyB->isEnabled());

    // A second slew completion for the same point must not queue a second capture.
    model.waitForManualDome();
    QVERIFY(model.isWaitingForManualDome());

    // The operator confirms the dome is lined up: the hold is gone and the button is hidden again.
    model.slotDomeAligned();
    QVERIFY(!model.isWaitingForManualDome());
    QVERIFY(!model.domeReadyB->isEnabled());

    // Pressing it a second time does nothing.
    model.slotDomeAligned();
    QVERIFY(!model.isWaitingForManualDome());
}

void TestMountModelManualDome::testUncheckingReleasesHold()
{
    Ekos::MountModel model(nullptr);
    model.slotAddAlignPoint();
    model.manualDomeBox->setChecked(true);
    model.waitForManualDome();
    QVERIFY(model.isWaitingForManualDome());

    // Clearing the option while a point is on hold must not leave the run waiting for a button press.
    model.manualDomeBox->setChecked(false);
    QVERIFY(!model.isWaitingForManualDome());
    QVERIFY(!model.domeReadyB->isEnabled());
}

void TestMountModelManualDome::testPauseAndStopDropHold()
{
    Ekos::MountModel model(nullptr);
    model.slotAddAlignPoint();
    model.manualDomeBox->setChecked(true);
    model.waitForManualDome();
    QVERIFY(model.isWaitingForManualDome());

    model.resetAlignmentProcedure();
    QVERIFY(!model.isWaitingForManualDome());
    QVERIFY(!model.domeReadyB->isEnabled());
    QVERIFY(!model.isRunning());
}

void TestMountModelManualDome::testSettingsRoundTrip()
{
    Ekos::MountModel model(nullptr);

    model.manualDomeBox->setChecked(true);
    QVariantMap settings = model.getAllSettings();
    QVERIFY(settings.value("manualDomePause").toBool());
    QVERIFY(!settings.value("waitingForDome").toBool());

    model.waitForManualDome();
    settings = model.getAllSettings();
    QVERIFY(settings.value("waitingForDome").toBool());

    // EkosLive can turn the option back on or off.
    model.setAllSettings({{"manualDomePause", false}});
    QVERIFY(!model.manualDomePauseRequested());

    model.setAllSettings({{"manualDomePause", true}});
    QVERIFY(model.manualDomePauseRequested());
}

QTEST_MAIN(TestMountModelManualDome)
