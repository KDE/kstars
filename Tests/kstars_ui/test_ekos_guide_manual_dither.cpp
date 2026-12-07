/*
    KStars UI tests for the manual dither of the Guide module

    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "test_ekos_guide_manual_dither.h"

#if defined(HAVE_INDI)

#include "kstars_ui_tests.h"
#include "test_ekos.h"
#include "Options.h"
#include "indi/guimanager.h"
#include "ekos/guide/guide.h"
#include "ekos/auxiliary/opticaltrainmanager.h"

#include <QApplication>
#include <QDialog>
#include <QPushButton>

TestEkosGuideManualDither::TestEkosGuideManualDither(QObject *parent) : QObject(parent)
{
    // Telescope Simulator, CCD Simulator and Guide Simulator, internal guider
    m_Helper = new TestEkosHelper("Internal");
}

void TestEkosGuideManualDither::initTestCase()
{
    KVERIFY_EKOS_IS_HIDDEN();
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    QStandardPaths::setTestModeEnabled(true);

    QVERIFY(m_Helper->startEkosProfile());
    // Primary train with the CCD Simulator, Secondary train with the Guide Simulator
    m_Helper->prepareOpticalTrains();

    QTRY_VERIFY_WITH_TIMEOUT(Ekos::OpticalTrainManager::Instance()->getTrainNames().contains(m_Helper->m_primaryTrain),
                             10000);
    GUIManager::Instance()->close();

    KTRY_SWITCH_TO_MODULE_WITH_TIMEOUT(Ekos::Manager::Instance()->guideModule(), 1000);
    QVERIFY(Ekos::Manager::Instance()->guideModule()->findChild<QPushButton *>("manualDitherB") != nullptr);
}

void TestEkosGuideManualDither::cleanupTestCase()
{
    QVERIFY(m_Helper->shutdownEkosProfile());
    KTRY_CLOSE_EKOS();
    KVERIFY_EKOS_IS_HIDDEN();
}

bool TestEkosGuideManualDither::selectGuideTrain(const QString &train, const QString &camera)
{
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();
    KVERIFY_SUB(guide != nullptr);
    KTRY_SET_COMBO_SUB(guide, opticalTrainCombo, train);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(guide->camera() == camera, 10000);
    return true;
}

bool TestEkosGuideManualDither::runManualDither()
{
    bool dialogShown = false;

    // The dither dialog is modal: close it from the event loop it runs.
    QTimer closer;
    closer.setInterval(200);
    connect(&closer, &QTimer::timeout, this, [&dialogShown]()
    {
        if (auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
        {
            dialogShown = true;
            dialog->reject();
        }
    });
    closer.start();

    // The button is enabled while guiding: press it as the user does, without running a guiding session.
    auto button = Ekos::Manager::Instance()->guideModule()->findChild<QPushButton *>("manualDitherB");
    if (button != nullptr)
    {
        button->setEnabled(true);
        button->click();
    }

    closer.stop();
    return dialogShown;
}

void TestEkosGuideManualDither::testManualDitherWithCamera()
{
    QVERIFY(selectGuideTrain(m_Helper->m_primaryTrain, m_Helper->m_CCDDevice));

    // With a camera, the dither dialog opens.
    QVERIFY(runManualDither());
}

void TestEkosGuideManualDither::testManualDitherAfterCameraRemoved()
{
    QVERIFY(selectGuideTrain(m_Helper->m_primaryTrain, m_Helper->m_CCDDevice));

    // Ekos removes a device whose driver stops, e.g. after a crash or a restart. The Guide module then has no
    // camera, while its controls stay enabled.
    QSharedPointer<ISD::GenericDevice> device;
    QVERIFY(Ekos::OpticalTrainManager::Instance()->getGenericDevice(m_Helper->m_primaryTrain,
            Ekos::OpticalTrainManager::Camera, device));
    Ekos::Guide *guide = Ekos::Manager::Instance()->guideModule();
    guide->removeDevice(device);
    QVERIFY(guide->camera().isEmpty());

    // The internal guider dithers by pixel coordinates on its camera: without one, there is nothing to dither.
    QVERIFY(!runManualDither());
}

QTEST_KSTARS_MAIN(TestEkosGuideManualDither)

#endif // HAVE_INDI
