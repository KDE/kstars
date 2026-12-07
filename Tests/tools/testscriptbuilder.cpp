/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "kstarsdata.h"
#include "tools/scriptbuilder.h"

#include <QListWidget>
#include <QStackedWidget>
#include <QTest>
#include <QTreeWidget>

/**
 * @brief Tests of the Script Builder argument widgets.
 *
 * Regression test for Sentry KSTARS-14Y: adding the loadColorScheme function crashed, because the
 * new function has no scheme name and the lookup of that name in the scheme list found nothing.
 */
class TestScriptBuilder : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testAddLoadColorScheme();
        void testLoadColorSchemeKeepsSelection();

    private:
        static bool addFunction(ScriptBuilder &builder, const QString &name);
};

void TestScriptBuilder::initTestCase()
{
    KTEST_BEGIN();

    // The Script Builder reads the color names from KStarsData::Instance()->colorScheme().
    QVERIFY(KStarsData::Create() != nullptr);
}

void TestScriptBuilder::cleanupTestCase()
{
    KTEST_END();
}

bool TestScriptBuilder::addFunction(ScriptBuilder &builder, const QString &name)
{
    auto tree = builder.findChild<QTreeWidget *>(QStringLiteral("FunctionTree"));
    if (tree == nullptr)
        return false;

    // The tree shows the function prototypes, e.g. "loadColorScheme( QString name )"
    const auto items = tree->findItems(name + QLatin1Char('('), Qt::MatchStartsWith | Qt::MatchRecursive);
    if (items.size() != 1)
        return false;

    tree->setCurrentItem(items.first());
    return QMetaObject::invokeMethod(&builder, "slotAddFunction");
}

void TestScriptBuilder::testAddLoadColorScheme()
{
    ScriptBuilder builder(nullptr);

    QVERIFY(addFunction(builder, QStringLiteral("loadColorScheme")));

    auto scriptList = builder.findChild<QListWidget *>(QStringLiteral("ScriptListBox"));
    QVERIFY(scriptList != nullptr);
    QCOMPARE(scriptList->count(), 1);
    QCOMPARE(scriptList->currentItem()->text(), QStringLiteral("loadColorScheme"));

    // The arguments of the new function are shown, with no scheme selected yet.
    auto argStack = builder.findChild<QStackedWidget *>(QStringLiteral("ArgStack"));
    QVERIFY(argStack != nullptr);
    QCOMPARE(argStack->currentWidget()->objectName(), QStringLiteral("ArgLoadColorScheme"));

    auto schemes = builder.findChild<QListWidget *>(QStringLiteral("SchemeList"));
    QVERIFY(schemes != nullptr);
    QVERIFY(schemes->count() > 0);
    QVERIFY(schemes->currentItem() == nullptr);
}

void TestScriptBuilder::testLoadColorSchemeKeepsSelection()
{
    ScriptBuilder builder(nullptr);

    QVERIFY(addFunction(builder, QStringLiteral("loadColorScheme")));

    auto schemes = builder.findChild<QListWidget *>(QStringLiteral("SchemeList"));
    QVERIFY(schemes != nullptr);
    const auto nightVision = schemes->findItems(QStringLiteral("Night Vision"), Qt::MatchExactly);
    QCOMPARE(nightVision.size(), 1);

    // Choose a scheme, as a click in the list does.
    schemes->setCurrentItem(nightVision.first());
    QVERIFY(QMetaObject::invokeMethod(&builder, "slotLoadColorScheme"));

    // Add a second function, then select the first one again: its scheme is selected again.
    QVERIFY(addFunction(builder, QStringLiteral("stop")));
    schemes->setCurrentItem(nullptr);

    auto scriptList = builder.findChild<QListWidget *>(QStringLiteral("ScriptListBox"));
    QVERIFY(scriptList != nullptr);
    QCOMPARE(scriptList->count(), 2);
    scriptList->setCurrentRow(0);
    QVERIFY(QMetaObject::invokeMethod(&builder, "slotArgWidget"));

    QCOMPARE(schemes->currentItem(), nightVision.first());
}

QTEST_MAIN(TestScriptBuilder)

#include "testscriptbuilder.moc"
