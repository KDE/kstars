/*
    SPDX-FileCopyrightText: 2026 KStars Contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "catalogsdb.h"
#include "kstarsdata.h"
#include "obslistwizard.h"
#include "skyobjects/skyobject.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QListWidget>
#include <QTest>
#include <QVector>

/**
 * @brief Tests DSO & Radio Source type filtering in ObsListWizard (Bug 385327).
 */
class TestObsListWizard : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testTypeListContainsAllCatalogTypes();
        void testFilterRadioAndDsoTypes();

    private:
        static bool containsObjectNamed(const QList<SkyObject *> &list, const QString &name);
};

void TestObsListWizard::initTestCase()
{
    KTEST_BEGIN();

    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestObsListWizard::cleanupTestCase()
{
    KTEST_END();
}

bool TestObsListWizard::containsObjectNamed(const QList<SkyObject *> &list, const QString &name)
{
    for (const SkyObject *obj : list)
    {
        if (obj && obj->name() == name)
            return true;
    }
    return false;
}

void TestObsListWizard::testTypeListContainsAllCatalogTypes()
{
    ObsListWizard wizard(nullptr);

    const QStringList expectedTypes =
    {
        i18n("Stars"),
        i18n("Open clusters"),
        i18n("Globular clusters"),
        i18n("Gaseous nebulae"),
        i18n("Planetary nebulae"),
        i18n("Supernova remnants"),
        i18n("Galaxies"),
        i18n("Galaxy clusters"),
        i18n("Dark nebulae"),
        i18n("Asterisms"),
        i18n("Quasars"),
        i18n("Multiple stars"),
        i18n("Radio sources"),
        i18n("Sun, moon, planets"),
        i18n("Comets"),
        i18n("Asteroids"),
        i18n("Supernovae"),
        i18n("Unknown type"),
    };

    for (const QString &label : expectedTypes)
    {
        QVERIFY2(!wizard.olw->TypeList->findItems(label, Qt::MatchFixedString).isEmpty(),
                 qPrintable(QStringLiteral("Missing TypeList item: %1").arg(label)));
    }

    // Exact match selection must keep "Stars" distinct from "Multiple stars".
    wizard.olw->TypeList->clearSelection();
    wizard.setItemSelected(i18n("Stars"), wizard.olw->TypeList, true);
    QVERIFY(wizard.isItemSelected(i18n("Stars"), wizard.olw->TypeList));
    QVERIFY(!wizard.isItemSelected(i18n("Multiple stars"), wizard.olw->TypeList));

    // "Only Deep Sky" must select all DSO types including Radio sources & Quasars.
    wizard.slotDeepSkyButton();
    QVERIFY(!wizard.isItemSelected(i18n("Stars"), wizard.olw->TypeList));
    QVERIFY(!wizard.isItemSelected(i18n("Unknown type"), wizard.olw->TypeList));
    QVERIFY(wizard.isItemSelected(i18n("Supernova remnants"), wizard.olw->TypeList));
    QVERIFY(wizard.isItemSelected(i18n("Galaxy clusters"), wizard.olw->TypeList));
    QVERIFY(wizard.isItemSelected(i18n("Dark nebulae"), wizard.olw->TypeList));
    QVERIFY(wizard.isItemSelected(i18n("Asterisms"), wizard.olw->TypeList));
    QVERIFY(wizard.isItemSelected(i18n("Quasars"), wizard.olw->TypeList));
    QVERIFY(wizard.isItemSelected(i18n("Multiple stars"), wizard.olw->TypeList));
    QVERIFY(wizard.isItemSelected(i18n("Radio sources"), wizard.olw->TypeList));
}

void TestObsListWizard::testFilterRadioAndDsoTypes()
{
    QStringList insertedNames;
    {
        CatalogsDB::DBManager db(CatalogsDB::dso_db_path());

        const QString radioName = QStringLiteral("PSR Bug385327 WizRadio");
        const auto radioObj     = db.add_object(
                                      CatalogsDB::user_catalog_id, SkyObject::RADIO_SOURCE, dms{ 12.34 }, dms{ 45.67 },
                                      radioName, qQNaN(), QStringLiteral("Wizard Test Pulsar"),
                                      QStringLiteral("PSR"), 0.0f, 0.0f, 0.0, 33.0f);
        QVERIFY(radioObj.first);
        insertedNames.append(radioName);

        const QString quasarName = QStringLiteral("QSO Bug385327 WizQuasar");
        const auto quasarObj     = db.add_object(
                                       CatalogsDB::user_catalog_id, SkyObject::QUASAR, dms{ 14.0 }, dms{ 20.0 },
                                       quasarName, 15.5f, QStringLiteral("Wizard Test Quasar"),
                                       QStringLiteral("QSO"), 0.0f, 0.0f, 0.0, 0.0f);
        QVERIFY(quasarObj.first);
        insertedNames.append(quasarName);

        const QString darkName = QStringLiteral("LDN Bug385327 WizDark");
        const auto darkObj     = db.add_object(
                                     CatalogsDB::user_catalog_id, SkyObject::DARK_NEBULA, dms{ 16.0 }, dms{ -10.0 },
                                     darkName, qQNaN(), QStringLiteral("Wizard Test Dark Nebula"),
                                     QStringLiteral("LDN"), 5.0f, 5.0f, 0.0, 0.0f);
        QVERIFY(darkObj.first);
        insertedNames.append(darkName);
    }

    {
        ObsListWizard wizard(nullptr);
        wizard.olw->SelectByDate->setChecked(false);
        wizard.olw->SelectByMagnitude->setChecked(false);
        wizard.olw->RegionList->clearSelection();
        QVERIFY(wizard.olw->RegionList->count() > 0);
        wizard.olw->RegionList->item(0)->setSelected(true); // all over the sky

        // Filter Radio sources only (no magnitude filter).
        wizard.olw->TypeList->clearSelection();
        wizard.setItemSelected(i18n("Radio sources"), wizard.olw->TypeList, true);

        wizard.slotUpdateObjectCount();
        QVERIFY(wizard.ObjectCount >= 1);

        wizard.slotApplyFilters();
        QVERIFY(containsObjectNamed(wizard.obsList(), QStringLiteral("PSR Bug385327 WizRadio")));
        QVERIFY(!containsObjectNamed(wizard.obsList(), QStringLiteral("QSO Bug385327 WizQuasar")));
        QVERIFY(!containsObjectNamed(wizard.obsList(), QStringLiteral("LDN Bug385327 WizDark")));

        // Verify IncludeNoMag controls whether NaN-magnitude Radio sources pass magnitude filter.
        wizard.olw->SelectByMagnitude->setChecked(true);
        wizard.olw->Mag->setValue(14.0);
        wizard.olw->IncludeNoMag->setChecked(true);
        wizard.slotApplyFilters();
        QVERIFY(containsObjectNamed(wizard.obsList(), QStringLiteral("PSR Bug385327 WizRadio")));

        wizard.olw->IncludeNoMag->setChecked(false);
        wizard.slotApplyFilters();
        QVERIFY(!containsObjectNamed(wizard.obsList(), QStringLiteral("PSR Bug385327 WizRadio")));

        // Verify newly exposed Quasars and Dark nebulae categories also populate obsList.
        wizard.olw->SelectByMagnitude->setChecked(false);
        wizard.olw->TypeList->clearSelection();
        wizard.setItemSelected(i18n("Quasars"), wizard.olw->TypeList, true);
        wizard.slotApplyFilters();
        QVERIFY(containsObjectNamed(wizard.obsList(), QStringLiteral("QSO Bug385327 WizQuasar")));

        wizard.olw->TypeList->clearSelection();
        wizard.setItemSelected(i18n("Dark nebulae"), wizard.olw->TypeList, true);
        wizard.slotApplyFilters();
        QVERIFY(containsObjectNamed(wizard.obsList(), QStringLiteral("LDN Bug385327 WizDark")));
    }

    {
        CatalogsDB::DBManager db(CatalogsDB::dso_db_path());
        for (const QString &name : insertedNames)
        {
            const auto matches = db.find_objects_by_name(CatalogsDB::user_catalog_id, name, 1);
            QCOMPARE(matches.size(), 1);
            QVERIFY(db.remove_object(CatalogsDB::user_catalog_id, matches.front().getId()).first);
        }
    }
}

QTEST_MAIN(TestObsListWizard)

#include "testobslistwizard.moc"
