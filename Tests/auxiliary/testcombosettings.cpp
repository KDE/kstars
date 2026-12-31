/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "auxiliary/ksutils.h"
#include "Options.h"

#include "../testhelpers.h"
#include "testtranslation.h"

#include <QComboBox>
#include <QObject>
#include <QTemporaryDir>
#include <QTest>

/**
 * @brief The names Ekos saves and sends for the entries of its settings combo boxes, in a translated KStars.
 */
class TestComboSettings : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();

        void testEntriesMatchUi_data();
        void testEntriesMatchUi();
        void testCombo();
        void testUnknownEntries();
        void testOtherCombos();
        void testSettingValue();
        void testGlobalSettings();

    private:
        QTemporaryDir m_LocaleDir;
        // entries of the combo boxes by .ui file
        QMap<QString, QMap<QString, QStringList>> m_Combos;
        bool m_Translated { false };
};

void TestComboSettings::initTestCase()
{
    KTEST_BEGIN();

    QStringList texts { "Default" };
    for (const QString file :
            {"align/polaralignmentassistant", "align/opsalign", "capture/limits", "focus/opsfocussettings",
             "focus/opsfocusprocess", "focus/opsfocusmechanics", "focus/cfz", "guide/guide", "guide/opsguide"
            })
    {
        const auto combos = TestTranslation::comboEntries(QString("%1/kstars/ekos/%2.ui").arg(KSTARS_TEST_SOURCEDIR, file));
        QVERIFY2(!combos.isEmpty(), qPrintable(file));
        m_Combos[file] = combos;
        for (const auto &entries : combos)
            texts += entries;
    }
    QVERIFY(m_LocaleDir.isValid());
    m_Translated = TestTranslation::install(m_LocaleDir.path(), texts);
    if (!m_Translated)
        QSKIP("This system cannot show translations");
}

void TestComboSettings::testEntriesMatchUi_data()
{
    QTest::addColumn<QString>("combo");
    QTest::addColumn<QStringList>("entries");

    for (const auto &combos : std::as_const(m_Combos))
    {
        for (auto it = combos.constBegin(); it != combos.constEnd(); ++it)
        {
            // Numbers have no translations
            bool isNumber = false;
            it.value().first().toInt(&isNumber);
            if (!isNumber)
                QTest::newRow(qPrintable(it.key())) << it.key() << it.value();
        }
    }
    QTest::newRow("schedulerProfileCombo") << "schedulerProfileCombo" << QStringList("Default");
}

// Fails if an entry was added or changed in the .ui file, but not in KSUtils
void TestComboSettings::testEntriesMatchUi()
{
    QFETCH(QString, combo);
    QFETCH(QStringList, entries);

    for (const auto &entry : std::as_const(entries))
    {
        const auto label = TestTranslation::translated(entry);
        QCOMPARE(KSUtils::comboSettingLabel(combo, entry), label);
        QCOMPARE(KSUtils::comboSettingName(combo, label), entry);
        QCOMPARE(KSUtils::comboSettingName(combo, entry), entry);
    }
}

void TestComboSettings::testCombo()
{
    QComboBox combo;
    combo.setObjectName("pAHDirection");
    combo.addItems({TestTranslation::translated("West"), TestTranslation::translated("East")});

    // As the clients send it
    KSUtils::setComboSetting(&combo, "East");
    QCOMPARE(combo.currentIndex(), 1);
    QCOMPARE(KSUtils::comboSettingName(&combo), QString("East"));
    // As previous versions saved it
    KSUtils::setComboSetting(&combo, TestTranslation::translated("West"));
    QCOMPARE(combo.currentIndex(), 0);
    QCOMPARE(KSUtils::comboSettingName(&combo), QString("West"));
}

void TestComboSettings::testUnknownEntries()
{
    QComboBox combo;
    combo.setObjectName("pAHDirection");
    QCOMPARE(KSUtils::comboSettingName(&combo), QString());

    combo.addItems({TestTranslation::translated("West"), TestTranslation::translated("East")});
    combo.setCurrentIndex(1);
    KSUtils::setComboSetting(&combo, "North");
    QCOMPARE(combo.currentIndex(), 1);
    KSUtils::setComboSetting(&combo, QString());
    QCOMPARE(combo.currentIndex(), 1);
}

// The entries of other combo boxes, e.g. filter names, are not ours to change, even if they have a translation
void TestComboSettings::testOtherCombos()
{
    QComboBox combo;
    combo.setObjectName("focusFilter");
    combo.addItems({"West", TestTranslation::translated("West")});

    KSUtils::setComboSetting(&combo, TestTranslation::translated("West"));
    QCOMPARE(combo.currentIndex(), 1);
    QCOMPARE(KSUtils::comboSettingName(&combo), TestTranslation::translated("West"));
    KSUtils::setComboSetting(&combo, "West");
    QCOMPARE(combo.currentIndex(), 0);

    // All profiles but the first have the name the user gave them
    combo.setObjectName("schedulerProfileCombo");
    combo.clear();
    combo.addItems({TestTranslation::translated("Default"), "My Rig"});
    KSUtils::setComboSetting(&combo, "My Rig");
    QCOMPARE(KSUtils::comboSettingName(&combo), QString("My Rig"));
    KSUtils::setComboSetting(&combo, "Default");
    QCOMPARE(combo.currentIndex(), 0);
}

void TestComboSettings::testSettingValue()
{
    QCOMPARE(KSUtils::comboSettingValue("focusWalk", TestTranslation::translated("Fixed Steps")), QVariant("Fixed Steps"));
    QCOMPARE(KSUtils::comboSettingValue("focusWalk", "Fixed Steps"), QVariant("Fixed Steps"));
    // Other settings keep their value and type
    QCOMPARE(KSUtils::comboSettingValue("focusTicks", 5.5), QVariant(5.5));
    QCOMPARE(KSUtils::comboSettingValue("focusAdaptive", true), QVariant(true));
}

void TestComboSettings::testGlobalSettings()
{
    // An option with the text
    QComboBox walk;
    walk.setObjectName("focusWalk");
    walk.addItems({TestTranslation::translated("Classic"), TestTranslation::translated("Fixed Steps")});
    walk.setCurrentIndex(1);
    QCOMPARE(KSUtils::comboValueForGlobalSettings(&walk), QVariant("Fixed Steps"));

    // An option with the index
    QComboBox algorithm;
    algorithm.setObjectName("kcfg_RAGuidePulseAlgorithm");
    algorithm.addItems({TestTranslation::translated("Standard"), TestTranslation::translated("Hysteresis")});
    algorithm.setCurrentIndex(1);
    QCOMPARE(KSUtils::comboValueForGlobalSettings(&algorithm), QVariant(1));
}

QTEST_MAIN(TestComboSettings)

#include "testcombosettings.moc"
