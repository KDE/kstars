/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "auxiliary/profileinfo.h"
#include "ekos/align/align.h"
#include "ekos/auxiliary/opticaltrainsettings.h"
#include "ekos/capture/camera.h"
#include "ekos/focus/focus.h"
#include "ekos/guide/guide.h"
#include "ekos/scheduler/scheduler.h"
#include "kstars.h"
#include "Options.h"

#include "../testhelpers.h"
#include "testtranslation.h"

#include <QComboBox>
#include <QPointer>
#include <QTemporaryDir>
#include <QTest>

/**
 * @brief The combo box settings of the Ekos modules in a translated KStars.
 *
 * EkosLive clients send and expect the untranslated entries. The modules used to compare them with the translated text
 * on the screen, so nothing changed when a client set e.g. the direction of the polar alignment.
 *
 * The modules need the KStars main window, so the test creates its own KStars instance. No INDI server is used.
 */
class TestEkosComboSettings : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testAlign_data();
        void testAlign();
        void testCapture_data();
        void testCapture();
        void testFocus_data();
        void testFocus();
        void testGuide_data();
        void testGuide();
        void testScheduler();

        void testSelectedByUser();
        void testHFRCheckAlgorithmOption();

    private:
        void addRows(const QString &uiFile, const QStringList &combos);
        template <typename Module> void checkCombo(Module &module, Ekos::OpticalTrainSettings::Settings role);

        QTemporaryDir m_LocaleDir;
};

static QString uiPath(const QString &file)
{
    return QString("%1/kstars/ekos/%2.ui").arg(KSTARS_TEST_SOURCEDIR, file);
}

void TestEkosComboSettings::initTestCase()
{
    KTEST_BEGIN();

    QStringList texts { "Default" };
    for (const QString file :
            {"align/polaralignmentassistant", "capture/limits", "focus/opsfocussettings", "focus/opsfocusprocess",
             "focus/opsfocusmechanics", "guide/guide", "guide/opsguide"
            })
        for (const auto &entries : TestTranslation::comboEntries(uiPath(file)))
            texts += entries;
    QVERIFY(m_LocaleDir.isValid());
    if (!TestTranslation::install(m_LocaleDir.path(), texts))
        QSKIP("This system cannot show translations");

    // The UI tests use the resources of the application, not a user-customized file
    KStars::setResourceFile(":/kxmlgui5/kstars/kstarsui.rc");
    // The startup wizard is a modal dialog, which this test does not handle
    Options::setRunStartupWizard(false);

    QVERIFY(KStars::createInstance(true, false, QString()) != nullptr);
    QVERIFY(!KStars::Instance()->isLoading());
}

void TestEkosComboSettings::cleanupTestCase()
{
    QPointer<KStars> instance(KStars::Instance());
    if (instance)
        instance->close();
    QTRY_VERIFY_WITH_TIMEOUT(instance.isNull(), 30000);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    KTEST_END();
}

void TestEkosComboSettings::addRows(const QString &uiFile, const QStringList &combos)
{
    const auto entries = TestTranslation::comboEntries(uiPath(uiFile));
    for (const auto &combo : combos)
        QTest::newRow(qPrintable(combo)) << combo << entries[combo];
}

template <typename Module>
void TestEkosComboSettings::checkCombo(Module &module, Ekos::OpticalTrainSettings::Settings role)
{
    QFETCH(QString, key);
    QFETCH(QStringList, entries);
    QVERIFY(entries.count() > 1);

    auto combo = module.template findChild<QComboBox *>(key);
    QVERIFY(combo != nullptr);
    QCOMPARE(combo->count(), entries.count());

    // Go backwards, so that the first check changes the entry
    for (int i = entries.count() - 1; i >= 0; i--)
    {
        const auto label = TestTranslation::translated(entries[i]);
        QCOMPARE(combo->itemText(i), label);

        // The untranslated text the clients send, and the translated text previous versions saved
        for (const auto &text :
                {
                    entries[i], label
                })
        {
            combo->setCurrentIndex((i + 1) % entries.count());
            QVariantMap settings {{key, text}};
            module.setAllSettings(settings);
            QCOMPARE(combo->currentIndex(), i);
            QCOMPARE(combo->currentText(), label);
            QCOMPARE(module.getAllSettings()[key].toString(), entries[i]);

            const auto saved = Ekos::OpticalTrainSettings::Instance()->getOneSetting(role).toJsonObject().toVariantMap();
            QCOMPARE(saved[key].toString(), entries[i]);
        }
    }
}

void TestEkosComboSettings::testAlign_data()
{
    QTest::addColumn<QString>("key");
    QTest::addColumn<QStringList>("entries");
    addRows("align/polaralignmentassistant", {"pAHDirection", "pAHRefreshAlgorithm"});
}

void TestEkosComboSettings::testAlign()
{
    Ekos::Align align(QSharedPointer<ProfileInfo>(new ProfileInfo(0, "Combo settings test")));
    checkCombo(align, Ekos::OpticalTrainSettings::Align);
}

void TestEkosComboSettings::testCapture_data()
{
    QTest::addColumn<QString>("key");
    QTest::addColumn<QStringList>("entries");
    addRows("capture/limits", {"hFRCheckAlgorithm"});
}

void TestEkosComboSettings::testCapture()
{
    Ekos::Camera camera(0, false);
    checkCombo(camera, Ekos::OpticalTrainSettings::Capture);
}

void TestEkosComboSettings::testFocus_data()
{
    QTest::addColumn<QString>("key");
    QTest::addColumn<QStringList>("entries");
    addRows("focus/opsfocussettings", {"focusUnits"});
    addRows("focus/opsfocusprocess", {"focusDetection", "focusAlgorithm", "focusCurveFit"});
    addRows("focus/opsfocusmechanics", {"focusWalk"});
}

void TestEkosComboSettings::testFocus()
{
    Ekos::Focus focus(0);
    // This algorithm offers all curve fits and walks. It is also what the Focus Advisor sets.
    QVariantMap settings {{"focusAlgorithm", "Linear 1 Pass"}};
    focus.setAllSettings(settings);
    settings = {{"focusCurveFit", "Hyperbola"}};
    focus.setAllSettings(settings);
    checkCombo(focus, Ekos::OpticalTrainSettings::Focus);
}

void TestEkosComboSettings::testGuide_data()
{
    QTest::addColumn<QString>("key");
    QTest::addColumn<QStringList>("entries");
    addRows("guide/guide", {"guideStreamMode"});
    addRows("guide/opsguide", {"kcfg_RAGuidePulseAlgorithm", "kcfg_DECGuidePulseAlgorithm"});
}

void TestEkosComboSettings::testGuide()
{
    Ekos::Guide guide;
    checkCombo(guide, Ekos::OpticalTrainSettings::Guide);
}

void TestEkosComboSettings::testScheduler()
{
    Ekos::Scheduler scheduler;
    auto combo = scheduler.findChild<QComboBox *>("schedulerProfileCombo");
    QVERIFY(combo != nullptr);
    combo->clear();
    combo->addItems({TestTranslation::translated("Default"), "My Rig"});

    scheduler.setAllSettings({{"schedulerProfileCombo", "My Rig"}});
    QCOMPARE(combo->currentIndex(), 1);
    QCOMPARE(scheduler.getAllSettings()["schedulerProfileCombo"].toString(), QString("My Rig"));

    scheduler.setAllSettings({{"schedulerProfileCombo", "Default"}});
    QCOMPARE(combo->currentIndex(), 0);
    QCOMPARE(scheduler.getAllSettings()["schedulerProfileCombo"].toString(), QString("Default"));
}

// A setting changed on the screen is saved untranslated too, so that it is still valid in another language
void TestEkosComboSettings::testSelectedByUser()
{
    Ekos::Align align(QSharedPointer<ProfileInfo>(new ProfileInfo(0, "Combo settings test")));
    auto combo = align.findChild<QComboBox *>("pAHDirection");
    QVERIFY(combo != nullptr);

    for (int i :
            {
                1, 0
            })
    {
        combo->setCurrentIndex(i);
        Q_EMIT combo->activated(i);
        QCOMPARE(Options::pAHDirection(), QString(i == 1 ? "East" : "West"));
    }
}

// The refocus limits read the algorithm from the option, which has the index of the entry. Capture does not set it, in
// any language: Camera::setAllSettings() and Camera::syncSettings() write the text to the option, which is a number.
void TestEkosComboSettings::testHFRCheckAlgorithmOption()
{
    Ekos::Camera camera(0, false);
    Options::setHFRCheckAlgorithm(0);
    camera.setAllSettings({{"hFRCheckAlgorithm", "Fixed"}});
    QEXPECT_FAIL("", "Capture writes the text of the entry to a number option", Continue);
    QCOMPARE(Options::hFRCheckAlgorithm(), 1);

    auto combo = camera.findChild<QComboBox *>("hFRCheckAlgorithm");
    QVERIFY(combo != nullptr);
    combo->setCurrentIndex(2);
    Q_EMIT combo->activated(2);
    QEXPECT_FAIL("", "Capture writes the text of the entry to a number option", Continue);
    QCOMPARE(Options::hFRCheckAlgorithm(), 2);
}

QTEST_MAIN(TestEkosComboSettings)

#include "test_ekos_combo_settings.moc"
