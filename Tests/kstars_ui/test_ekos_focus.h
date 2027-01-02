/*  KStars UI tests
    SPDX-FileCopyrightText: 2020 Eric Dejouhanet <eric.dejouhanet@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#ifndef TESTEKOSFOCUS_H
#define TESTEKOSFOCUS_H

#include "config-kstars.h"

#if defined(HAVE_INDI)

#include <QObject>
#include <QPushButton>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QRadioButton>
#include <QLabel>

#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtTest/QTest>
#else
#include <QTest>
#endif

#include <QSystemTrayIcon>

/** @brief Helper to show the Focus tab
 */
#define KTRY_FOCUS_SHOW() do { \
    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->focusModule() != nullptr, 5000); \
    KTRY_EKOS_GADGET(QTabWidget, toolsWidget); \
    QTRY_VERIFY_WITH_TIMEOUT(-1 != toolsWidget->indexOf(Ekos::Manager::Instance()->focusModule()), 5000); \
    toolsWidget->setCurrentWidget(Ekos::Manager::Instance()->focusModule()); \
    QTRY_COMPARE_WITH_TIMEOUT(toolsWidget->currentWidget(), Ekos::Manager::Instance()->focusModule(), 5000); \
    QTRY_VERIFY_WITH_TIMEOUT(!Ekos::Manager::Instance()->focusModule()->mainFocuser()->focuser().isEmpty(), 5000); } while (false)

/** @brief Helper to retrieve a gadget in the Focus tab specifically.
 * @param klass is the class of the gadget to look for.
 * @param name is the gadget name to look for in the UI configuration.
 * @warning Fails the test if the gadget "name" of class "klass" does not exist in the Focus module
 */
#define KTRY_FOCUS_GADGET(klass, name) klass * const name = Ekos::Manager::Instance()->focusModule()->mainFocuser().get()->findChild<klass*>(#name); \
    QVERIFY2(name != nullptr, QString(#klass " '%1' does not exist and cannot be used").arg(#name).toStdString().c_str())

/** @brief Helper to click a button in the Focus tab specifically.
 * @param button is the gadget name of the button to look for in the UI configuration.
 * @warning Fails the test if the button is not currently enabled.
 */
#define KTRY_FOCUS_CLICK(button) do { \
    static volatile bool clicked = false; \
    QTimer::singleShot(100, Ekos::Manager::Instance(), [&]() { \
        KTRY_FOCUS_GADGET(QPushButton, button); \
        QVERIFY2(button->isEnabled(), qPrintable(QString("QPushButton '%1' is disabled and cannot be clicked").arg(#button))); \
        QTest::mouseClick(button, Qt::LeftButton); \
        clicked = true; }); \
    QTRY_VERIFY_WITH_TIMEOUT(clicked, 5000); } while(false)

/** @brief Helper to set a string text into a QComboBox in the Focus module.
 * @param combobox is the gadget name of the QComboBox to look for in the UI configuration.
 * @param text is the string text to set in the gadget.
 * @note This is a contrived method to set a text into a QComboBox programmatically *and* emit the "activated" message.
 * @warning Fails the test if the name does not exist in the Focus UI or if the text cannot be set in the gadget.
 */
#define KTRY_FOCUS_COMBO_SET(combobox, text) do { \
    KTRY_FOCUS_GADGET(QComboBox, combobox); \
    int const cbIndex = combobox->findText(text); \
    QVERIFY(0 <= cbIndex); \
    combobox->setCurrentIndex(cbIndex); \
    combobox->activated(cbIndex); \
    QCOMPARE(combobox->currentText(), QString(text)); } while(false);

#define KTRY_FOCUS_CHECK_POSITION_WITH_TIMEOUT(pos, timeout) do { \
    KTRY_FOCUS_GADGET(QLineEdit, absTicksLabel); \
    QTRY_VERIFY2_WITH_TIMEOUT(pos == absTicksLabel->text().toInt(), \
                              QString("Focuser is at position %1 instead of last focus position %2") \
                              .arg(absTicksLabel->text()).arg(pos).toLocal8Bit(), timeout);} while(false);

/** @brief Helper for exposure.
 * @param exposure is the amount of seconds to expose for.
 * @param averaged is the number of frames the procedure should average before computation.
 * @note The Focus capture button is disabled during exposure.
 * @warning Fails the test if the exposure cannot be entered or if the capture button is
 * disabled or does not toggle during exposure or if the stop button is not the opposite of the capture button.
 */
/** @{ */
#define KTRY_FOCUS_EXPOSURE(exposure, gain) do { \
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusGain); \
    focusGain->setValue(gain); \
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusExposure); \
    focusExposure->setValue(exposure); } while (false)

#define KTRY_FOCUS_DETECT(exposure, averaged, gain) do { \
    KTRY_FOCUS_EXPOSURE((exposure), (gain)); \
    KTRY_FOCUS_GADGET(QSpinBox, focusFramesCount); \
    focusFramesCount->setValue(averaged); \
    KTRY_FOCUS_GADGET(QPushButton, captureB); \
    KTRY_FOCUS_GADGET(QPushButton, stopFocusB); \
    QTRY_VERIFY_WITH_TIMEOUT(captureB->isEnabled(), 5000); \
    QTRY_VERIFY(!stopFocusB->isEnabled()); \
    KTRY_FOCUS_CLICK(captureB); \
    QTRY_VERIFY_WITH_TIMEOUT(!captureB->isEnabled(), 5000); \
    QVERIFY(stopFocusB->isEnabled()); \
    QTest::qWait(ceil(exposure)*(averaged)*1000); \
    QTRY_VERIFY_WITH_TIMEOUT(captureB->isEnabled(), 20000 + (int)((exposure*averaged*1000)/5)); \
    QVERIFY(!stopFocusB->isEnabled()); } while (false)
/** @} */

/** brief Helper to configure main star detection parameters.
 * @param detection is the name of the star detection method to use.
 * @param algorithm is the name of the autofocus algorithm to use.
 * @param fieldin is the lower radius of the annulus filtering stars.
 * @param fieldout is the upper radius of the annulus filtering stars.
 * @warning Fails the test if detection, algorithm, full-field checkbox or annulus fields cannot be used.
 */
#define KTRY_FOCUS_CONFIGURE(detection, algorithm, fieldin, fieldout, tolerance) do { \
    if (fieldin < fieldout) \
    { \
        KTRY_FOCUS_GADGET(QRadioButton, focusUseFullField); \
        focusUseFullField->setChecked(true); \
        KTELL("Using full field for focusing"); \
    } \
    else \
    { \
        KTRY_FOCUS_GADGET(QRadioButton, focusSubFrame); \
        focusSubFrame->setChecked(true); \
        KTRY_FOCUS_GADGET(QCheckBox, focusAutoStarEnabled); \
        focusAutoStarEnabled->setCheckState(Qt::CheckState::Checked); \
        KTELL("Using sub frame for focusing with autostar"); \
    } \
    KTRY_FOCUS_GADGET(QRadioButton, focusRingMaskRB); \
    focusRingMaskRB->setChecked(true); \
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusFullFieldInnerRadius); \
    focusFullFieldInnerRadius->setValue(fieldin); \
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusFullFieldOuterRadius); \
    focusFullFieldOuterRadius->setValue(fieldout); \
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusTolerance); \
    focusTolerance->setValue(tolerance); \
    KTRY_FOCUS_COMBO_SET(focusDetection, detection); \
    KTRY_FOCUS_COMBO_SET(focusAlgorithm, algorithm); \
    KTRY_FOCUS_GADGET(QDoubleSpinBox, focusMaxTravel); \
    focusMaxTravel->setValue(10000); } while (false)

/** @brief Helper to move the focuser.
 * @param steps is the absolute step value to set.
 */
#define KTRY_FOCUS_MOVETO(steps) do { \
    KTRY_FOCUS_GADGET(QSpinBox, absTicksSpin); \
    QTRY_VERIFY_WITH_TIMEOUT(absTicksSpin->isEnabled(), 5000); \
    absTicksSpin->setValue(steps); \
    KTRY_FOCUS_GADGET(QPushButton, startGotoB); \
    KTRY_FOCUS_CLICK(startGotoB); \
    KTRY_FOCUS_GADGET(QLineEdit, absTicksLabel); \
    QTRY_COMPARE_WITH_TIMEOUT(absTicksLabel->text().toInt(), steps, 10000); } while (false)

class TestEkosFocus : public QObject
{
        Q_OBJECT

    public:
        explicit TestEkosFocus(QObject *parent = nullptr);

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void init();
        void cleanup();

        void testCaptureStates();
        void testDuplicateFocusRequest();
        void testAutofocusSignalEmission();
        void testFocusAbort();
        /** @brief Regression test: aborting autofocus while the focuser moves returns it to its initial position. */
        void testFocusAbortWhileFocuserMoves();
        void testGuidingSuspendWhileFocusing();
        void testFocusWhenHFRChecking();
        void testFocusFailure();
        /**
         * @brief A failed autofocus gets one diagnosis with the reason it failed, and an item applied from it changes
         * the setting and starts autofocus again. Stopping that run is an abort, which gets no diagnosis.
         */
        void testFocusDiagnosis();
        /**
         * @brief Autofocus far from focus with a step size that is too small. A run around focus first stores the
         * in-focus HFR of the train. A run that starts far away and moves too little to reach focus then fails as
         * "no_minimum", retried like any failure, instead of succeeding far from focus. Its report suggests the position
         * of the good run, and applying that moves the focuser there.
         */
        void testAutofocusNeverReachesFocus();
        /**
         * @brief Regression test: an autofocus that fails for lack of stars, as under clouds, leaves the focuser where
         * it started. Every retry starts there, and no frame is captured once the last attempt has failed, also when
         * that frame would show stars again.
         */
        void testFailedAutofocusKeepsPosition_data();
        void testFailedAutofocusKeepsPosition();
        /** @brief The tilt plate settings are kept with the Focus settings of the optical train, and are not an option. */
        void testTiltSettingsPerTrain();
        void testFocusWhenMountFlips();
        void testCanAutoFocusWithoutFocuser();

        void testStarDetection_data();
        void testStarDetection();

    private:
        /// Whether the GSC star catalog was found, without which the CCD Simulator draws no stars
        bool m_GscAvailable { false };
        /// Why the GSC star catalog is not usable, when it is not
        QString m_GscMissingReason;
};

#endif // HAVE_INDI
#endif // TESTEKOSFOCUS_H
