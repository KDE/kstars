/*
    SPDX-FileCopyrightText: 2026 KStars Contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "catalogsdb.h"
#include "finddialog.h"
#include "kstarsdata.h"
#include "skyobjectsearchadapter.h"
#include "skyobjects/skyobject.h"

#include <QAbstractItemModel>
#include <QAction>
#include <QComboBox>
#include <QCompleter>
#include <QCoreApplication>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QSet>
#include <QTest>
#include <QVector>

/**
 * @brief Tests object-type filtering and Radio Source discovery in FindDialog (Bug 385327).
 */
class TestFindDialog : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testFilterCategoriesPresent();
        void testBrowseAndSearchRadioSources();
        void testSearchAdapterSharesCategoriesAndFindsRadioSources();

    private:
        static QStringList visibleObjectNames(const FindDialog &dialog);
};

void TestFindDialog::initTestCase()
{
    KTEST_BEGIN();

    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestFindDialog::cleanupTestCase()
{
    KTEST_END();
}

QStringList TestFindDialog::visibleObjectNames(const FindDialog &dialog)
{
    QStringList names;
    QAbstractItemModel *model = dialog.ui->SearchList->model();
    if (!model)
        return names;

    const int rows = model->rowCount();
    names.reserve(rows);
    for (int row = 0; row < rows; ++row)
    {
        names.append(model->index(row, 0).data(Qt::DisplayRole).toString());
    }
    return names;
}

void TestFindDialog::testFilterCategoriesPresent()
{
    FindDialog dialog(nullptr);
    QCoreApplication::processEvents();

    const QList<FindDialog::FilterCategory> expectedCategories =
    {
        FindDialog::FilterAny,
        FindDialog::FilterStars,
        FindDialog::FilterSolarSystem,
        FindDialog::FilterOpenClusters,
        FindDialog::FilterGlobularClusters,
        FindDialog::FilterGaseousNebulae,
        FindDialog::FilterPlanetaryNebulae,
        FindDialog::FilterSupernovaRemnants,
        FindDialog::FilterGalaxies,
        FindDialog::FilterGalaxyClusters,
        FindDialog::FilterDarkNebulae,
        FindDialog::FilterAsterisms,
        FindDialog::FilterQuasars,
        FindDialog::FilterMultipleStars,
        FindDialog::FilterRadioSources,
        FindDialog::FilterComets,
        FindDialog::FilterAsteroids,
        FindDialog::FilterConstellations,
        FindDialog::FilterSupernovae,
        FindDialog::FilterSatellites,
        FindDialog::FilterUnknownType,
    };

    for (FindDialog::FilterCategory category : expectedCategories)
    {
        QVERIFY2(dialog.ui->FilterType->findData(static_cast<int>(category)) >= 0,
                 qPrintable(QStringLiteral("Missing FilterCategory %1 in FindDialog").arg(static_cast<int>(category))));
    }
}

void TestFindDialog::testBrowseAndSearchRadioSources()
{
    QStringList insertedNames;
    {
        CatalogsDB::DBManager db(CatalogsDB::dso_db_path());

        const QString radioName = QStringLiteral("PSR Bug385327 Radio");
        const auto radio1       = db.add_object(
                                      CatalogsDB::user_catalog_id, SkyObject::RADIO_SOURCE, dms{ 12.34 }, dms{ 45.67 },
                                      radioName, qQNaN(), QStringLiteral("Test Pulsar Without Mag"),
                                      QStringLiteral("PSR"), 0.0f, 0.0f, 0.0, 55.0f);
        QVERIFY(radio1.first);
        insertedNames.append(radioName);

        const QString galaxyName = QStringLiteral("Bug385327 Bright Galaxy");
        const auto galaxy1       = db.add_object(
                                       CatalogsDB::user_catalog_id, SkyObject::GALAXY, dms{ 13.0 }, dms{ 20.0 },
                                       galaxyName, 9.5f, QStringLiteral("Control Galaxy"),
                                       QStringLiteral("NGC"), 1.0f, 1.0f, 0.0, 0.0f);
        QVERIFY(galaxy1.first);
        insertedNames.append(galaxyName);

        for (int i = 1; i <= 12; ++i)
        {
            const QString fillerName = QStringLiteral("DenseBug385327 G%1").arg(i, 2, 10, QLatin1Char('0'));
            const auto fillerGalaxy  = db.add_object(
                                           CatalogsDB::user_catalog_id, SkyObject::GALAXY, dms{ 15.0 + i * 0.1 }, dms{ 25.0 },
                                           fillerName, 10.0f, QString(), QString(), 1.0f, 1.0f, 0.0, 0.0f);
            QVERIFY(fillerGalaxy.first);
            insertedNames.append(fillerName);
        }

        const QString denseRadioName = QStringLiteral("DenseBug385327 Pulsar");
        const auto denseRadio        = db.add_object(
                                           CatalogsDB::user_catalog_id, SkyObject::RADIO_SOURCE, dms{ 18.5 }, dms{ 30.0 },
                                           denseRadioName, qQNaN(), QStringLiteral("Dense Prefix Pulsar"),
                                           QStringLiteral("PSR"), 0.0f, 0.0f, 0.0, 12.3f);
        QVERIFY(denseRadio.first);
        insertedNames.append(denseRadioName);
    }

    {
        FindDialog dialog(nullptr);
        QCoreApplication::processEvents();

        const int radioIdx = dialog.ui->FilterType->findData(static_cast<int>(FindDialog::FilterRadioSources));
        QVERIFY(radioIdx >= 0);
        dialog.ui->SearchBox->clear();
        dialog.ui->FilterType->setCurrentIndex(radioIdx);
        dialog.filterList();

        const QStringList browsedNames = visibleObjectNames(dialog);
        QVERIFY(browsedNames.contains(QStringLiteral("PSR Bug385327 Radio")));
        QVERIFY(browsedNames.contains(QStringLiteral("DenseBug385327 Pulsar")));
        QVERIFY(!browsedNames.contains(QStringLiteral("Bug385327 Bright Galaxy")));

        dialog.ui->SearchBox->setText(QStringLiteral("DenseBug385327"));
        dialog.filterList();

        const QStringList searchedNames = visibleObjectNames(dialog);
        QVERIFY(searchedNames.contains(QStringLiteral("DenseBug385327 Pulsar")));
        QVERIFY(!searchedNames.contains(QStringLiteral("DenseBug385327 G01")));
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

void TestFindDialog::testSearchAdapterSharesCategoriesAndFindsRadioSources()
{
    QLineEdit lineEdit;
    SkyObjectSearchAdapter adapter(&lineEdit);
    QVERIFY(adapter.m_filterMenu != nullptr);

    const auto expectedCategories = FindDialog::filterCategories();
    const QList<QAction *> actions = adapter.m_filterMenu->actions();
    QCOMPARE(actions.size(), expectedCategories.size());
    for (int i = 0; i < expectedCategories.size(); ++i)
    {
        QCOMPARE(actions.at(i)->text(), expectedCategories.at(i).label);
        QCOMPARE(actions.at(i)->data().toInt(), static_cast<int>(expectedCategories.at(i).category));
    }

    QStringList insertedNames;
    {
        CatalogsDB::DBManager db(CatalogsDB::dso_db_path());
        for (int i = 1; i <= 12; ++i)
        {
            const QString fillerName = QStringLiteral("MountSearch385327 G%1").arg(i, 2, 10, QLatin1Char('0'));
            const auto fillerGalaxy  = db.add_object(
                                           CatalogsDB::user_catalog_id, SkyObject::GALAXY, dms{ 14.0 + i * 0.1 }, dms{ 22.0 },
                                           fillerName, 10.0f, QString(), QString(), 1.0f, 1.0f, 0.0, 0.0f);
            QVERIFY(fillerGalaxy.first);
            insertedNames.append(fillerName);
        }

        const QString radioName = QStringLiteral("MountSearch385327 Pulsar");
        const auto radioObj     = db.add_object(
                                      CatalogsDB::user_catalog_id, SkyObject::RADIO_SOURCE, dms{ 19.25 }, dms{ 21.88 },
                                      radioName, qQNaN(), QStringLiteral("Mount Search Pulsar"),
                                      QStringLiteral("PSR"), 0.0f, 0.0f, 0.0, 14.5f);
        QVERIFY(radioObj.first);
        insertedNames.append(radioName);
    }

    QAction *radioAction = nullptr;
    for (QAction *action : actions)
    {
        if (action->data().toInt() == static_cast<int>(FindDialog::FilterRadioSources))
        {
            radioAction = action;
            break;
        }
    }
    QVERIFY(radioAction != nullptr);

    lineEdit.setText(QStringLiteral("MountSearch385327"));
    radioAction->trigger();

    QAbstractItemModel *completionModel = adapter.m_completer->completionModel();
    QVERIFY(completionModel != nullptr);
    QStringList matches;
    for (int row = 0; row < completionModel->rowCount(); ++row)
        matches.append(completionModel->index(row, 0).data(Qt::DisplayRole).toString());

    QVERIFY(matches.contains(QStringLiteral("MountSearch385327 Pulsar")));
    QVERIFY(!matches.contains(QStringLiteral("MountSearch385327 G01")));

    {
        CatalogsDB::DBManager db(CatalogsDB::dso_db_path());
        for (const QString &name : insertedNames)
        {
            const auto matchesToRemove = db.find_objects_by_name(CatalogsDB::user_catalog_id, name, 1);
            QCOMPARE(matchesToRemove.size(), 1);
            QVERIFY(db.remove_object(CatalogsDB::user_catalog_id, matchesToRemove.front().getId()).first);
        }
    }
}

QTEST_MAIN(TestFindDialog)

#include "testfinddialog.moc"
