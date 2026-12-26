/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "conjunctions.h"
#include "kstarsdata.h"

#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTest>

/**
 * @brief Tests what the Conjunctions tool shows when it opens.
 *
 * The Compute button and the progress bar share a stacked widget. The tool must open on the
 * page with the Compute button, or no search can be started.
 */
class TestConjunctionsWindow : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testOpensWithComputeButton();
};

void TestConjunctionsWindow::initTestCase()
{
    KTEST_BEGIN();

    // The tool takes the location from KStarsData.
    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestConjunctionsWindow::cleanupTestCase()
{
    KTEST_END();
}

void TestConjunctionsWindow::testOpensWithComputeButton()
{
    // The constructor shows the tool.
    ConjunctionsTool tool(nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(&tool));

    auto *compute  = tool.findChild<QPushButton *>(QStringLiteral("ComputeButton"));
    auto *progress = tool.findChild<QProgressBar *>(QStringLiteral("progress"));
    auto *stack    = tool.findChild<QStackedWidget *>(QStringLiteral("ComputeStack"));
    QVERIFY(compute && progress && stack);

    QCOMPARE(stack->currentWidget(), compute->parentWidget());
    QVERIFY(compute->isVisible());
    QVERIFY(!progress->isVisible());
}

QTEST_MAIN(TestConjunctionsWindow)

#include "testconjunctionswindow.moc"
