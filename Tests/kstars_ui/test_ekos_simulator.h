/*  KStars UI tests
    SPDX-FileCopyrightText: 2020 Eric Dejouhanet <eric.dejouhanet@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#ifndef TESTEKOSSIMULATOR_H
#define TESTEKOSSIMULATOR_H

#include "config-kstars.h"

#ifdef HAVE_INDI

#include <QObject>
#include <QString>
#include <QComboBox>
#include <QTimer>
#include <QPushButton>

#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtTest/QTest>
#else
#include <QTest>
#endif

#include "ekos/manager.h"
#include "ekos/auxiliary/opticaltrainmanager.h"
#include "ekos/mount/mount.h"

#define KTRY_EKOS_SELECT_PROFILE(profile) do { \
    QString const p(profile); \
    QComboBox* profileCBox = Ekos::Manager::Instance()->findChild<QComboBox*>("profileCombo"); \
    QVERIFY(profileCBox != nullptr); \
    profileCBox->setCurrentText(p); \
    QTRY_COMPARE(profileCBox->currentText(), p); } while(false)

#define KTRY_EKOS_GADGET(klass, name) klass * const name = Ekos::Manager::Instance()->findChild<klass*>(#name); \
    QVERIFY2(name != nullptr, QString(#klass "'%1' does not exist and cannot be used").arg(#name).toStdString().c_str())

#define KTRY_EKOS_CLICK(button) do { \
    QTimer::singleShot(100, Ekos::Manager::Instance(), []() { \
        KTRY_EKOS_GADGET(QPushButton, button); \
        QVERIFY2(button->isEnabled(), QString("QPushButton '%1' is disabled and cannot be clicked").arg(#button).toStdString().c_str()); \
        QTest::mouseClick(button, Qt::LeftButton); }); \
    QTest::qWait(200); } while(false)

#define KTRY_EKOS_START_PROFILE(profile) do { \
    KTRY_EKOS_SELECT_PROFILE(profile); \
    KTRY_EKOS_CLICK(processINDIB); \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->indiStatus() == Ekos::Success, 10000); \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->mountModule() != nullptr, 1000); \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->mountModule()->slewStatus() != IPState::IPS_ALERT, 1000); \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->guideModule() != nullptr, 1000); \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->captureModule() != nullptr, 1000); } while(false)

#define KTRY_EKOS_START_SIMULATORS() do { \
    KTRY_EKOS_START_PROFILE("Simulators"); \
    Ekos::OpticalTrainManager::Instance()->close(); \
    } while (false)

#define KTRY_EKOS_STOP_SIMULATORS() do { \
    KTRY_EKOS_CLICK(disconnectB); \
    KTRY_EKOS_GADGET(QPushButton, processINDIB); \
    QTRY_VERIFY_WITH_TIMEOUT(processINDIB->isEnabled(), 5000); \
    KTRY_EKOS_CLICK(processINDIB); \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->indiStatus() == Ekos::Idle, 10000); } while(false)

class TestEkosSimulator : public QObject
{
        Q_OBJECT
    public:
        explicit TestEkosSimulator(QObject *parent = nullptr);

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void init();
        void cleanup();

        void testMountSlew_data();
        void testMountSlew();

        void testColorSchemes_data();
        void testColorSchemes();

        /** Regression test for crash in INDIListener::removeClient -> QObject::disconnect
         *  when DriverInfo::clientManager held a stale pointer after cleanup.
         *  Calling Manager::stop() directly (as EkosLive does) a second time must not crash. */
        void testProfileStopClearsDriverManager();

        /** Regression test for crash in ServerManager::~ServerManager() (SIGSEGV in
         *  std::__atomic_base<T>::fetch_sub) when a QtConcurrent-dispatched
         *  startDriver()/stopDriver() call was still in flight while the
         *  ServerManager was destroyed. Reproduced by calling Manager::start()
         *  then immediately Manager::stop(), before the drivers finish connecting. */
        void testRapidProfileStartStop();

        /** Regression test for a crash (use after free) when the INDI server drops during a capture: Ekos deleted the
         *  Capture module while its capture countdown kept running and dereferenced the deleted module every second. */
        void testServerDropDuringCapture();

        /** Regression test for a crash (use after free, bug 530947) when Ekos stops while the Push-To Assistant repeats
         *  plate solves: the repeat timer kept running and reached the deleted Align module. */
        void testPushToStopWhileRepeating();

        /** Regression test for bug 530947: after an Ekos restart, a single plate solve requested by the Push-To Assistant
         *  must reach the current Align module only, and not the deleted one of the previous run. */
        void testPushToSolveAfterRestart();

        /** Regression test for a crash (use after free) when Ekos restarts a driver, e.g. after a capture timeout
         *  (Sentry KSTARS-14V): the driver was passed down by a reference into the device that the restart removes.
         *  Keep this test last: Ekos does not start all devices again after a driver was restarted. */
        void testRestartDriver();
};

#endif // HAVE_INDI
#endif // TESTEKOSSIMULATOR_H
