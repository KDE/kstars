/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"
#include "threadpoolblocker.h"

#include "eclipsetool.h"
#include "kstarsdata.h"

#include <QAbstractItemModel>
#include <QDateTimeEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableView>
#include <QTest>
#include <QThreadPool>
#include <QTimeZone>

/**
 * @brief Tests that the Eclipse Finder reads its widgets only on the GUI thread.
 *
 * The search runs on a worker thread. It must take its dates from the widgets when
 * Compute is pressed, and must not use the tool after it is deleted.
 */
class TestEclipseTool : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testFindsEclipsesOf2025();
        void testDatesAreReadWhenComputeIsPressed();
        void testEmptyRangeShowsComputeAgain();
        void testDeletedBeforeSearchStarts();
        void testDeletedWhileSearching();

    private:
        struct Widgets
        {
            QDateTimeEdit *startDate { nullptr };
            QDateTimeEdit *stopDate { nullptr };
            QPushButton *compute { nullptr };
            QStackedWidget *stack { nullptr };
            QAbstractItemModel *model { nullptr };
        };
        static Widgets widgets(EclipseTool &tool);
        static void setRange(const Widgets &w, int year);
        static QList<QDate> eclipseDates(const Widgets &w);
};

void TestEclipseTool::initTestCase()
{
    KTEST_BEGIN();

    // The tool takes the location from KStarsData, and the Moon and Sun need its data files.
    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestEclipseTool::cleanupTestCase()
{
    KTEST_END();
}

TestEclipseTool::Widgets TestEclipseTool::widgets(EclipseTool &tool)
{
    Widgets w;
    w.startDate = tool.findChild<QDateTimeEdit *>(QStringLiteral("startDate"));
    w.stopDate  = tool.findChild<QDateTimeEdit *>(QStringLiteral("stopDate"));
    w.compute   = tool.findChild<QPushButton *>(QStringLiteral("ComputeButton"));
    w.stack     = tool.findChild<QStackedWidget *>(QStringLiteral("computeStack"));
    auto *view  = tool.findChild<QTableView *>(QStringLiteral("tableView"));
    w.model     = view ? view->model() : nullptr;
    return w;
}

void TestEclipseTool::setRange(const Widgets &w, int year)
{
    w.startDate->setDateTime(QDateTime(QDate(year, 1, 1), QTime(0, 0), QTimeZone::utc()));
    w.stopDate->setDateTime(QDateTime(QDate(year, 12, 31), QTime(0, 0), QTimeZone::utc()));
}

QList<QDate> TestEclipseTool::eclipseDates(const Widgets &w)
{
    QList<QDate> dates;
    for (int row = 0; row < w.model->rowCount(); ++row)
        dates.append(QDateTime::fromString(w.model->index(row, 0).data().toString(), Qt::ISODate).date());
    return dates;
}

void TestEclipseTool::testFindsEclipsesOf2025()
{
    EclipseTool tool;
    const Widgets w = widgets(tool);
    QVERIFY(w.startDate && w.stopDate && w.compute && w.stack && w.model);

    setRange(w, 2025);
    w.compute->click();

    QTRY_COMPARE_WITH_TIMEOUT(w.stack->currentIndex(), 0, 120000);
    QCOMPARE(eclipseDates(w), QList<QDate>({ QDate(2025, 3, 14), QDate(2025, 9, 7) }));
}

void TestEclipseTool::testDatesAreReadWhenComputeIsPressed()
{
    EclipseTool tool;
    const Widgets w = widgets(tool);
    QVERIFY(w.startDate && w.stopDate && w.compute && w.stack && w.model);

    // Keep the worker from starting until the dates have been changed again.
    ThreadPoolBlocker blocker;

    setRange(w, 2025);
    w.compute->click();
    setRange(w, 2026);

    blocker.release();

    QTRY_COMPARE_WITH_TIMEOUT(w.stack->currentIndex(), 0, 120000);
    QCOMPARE(eclipseDates(w), QList<QDate>({ QDate(2025, 3, 14), QDate(2025, 9, 7) }));
}

void TestEclipseTool::testEmptyRangeShowsComputeAgain()
{
    EclipseTool tool;
    const Widgets w = widgets(tool);
    QVERIFY(w.startDate && w.stopDate && w.compute && w.stack && w.model);

    // No full moon between these dates, so the search ends at once.
    w.startDate->setDateTime(QDateTime(QDate(2025, 3, 20), QTime(0, 0), QTimeZone::utc()));
    w.stopDate->setDateTime(QDateTime(QDate(2025, 3, 21), QTime(0, 0), QTimeZone::utc()));
    w.compute->click();

    QTRY_COMPARE_WITH_TIMEOUT(w.stack->currentIndex(), 0, 30000);
    QCOMPARE(w.model->rowCount(), 0);
}

void TestEclipseTool::testDeletedBeforeSearchStarts()
{
    auto *tool = new EclipseTool();
    const Widgets w = widgets(*tool);
    QVERIFY(w.startDate && w.stopDate && w.compute && w.stack && w.model);
    setRange(w, 2025);

    {
        // The worker is still queued when the tool goes.
        ThreadPoolBlocker blocker;
        w.compute->click();
        delete tool;
    }

    QThreadPool::globalInstance()->waitForDone();
    // Deliver anything the worker sent.
    QTest::qWait(100);
}

void TestEclipseTool::testDeletedWhileSearching()
{
    QPointer<EclipseTool> tool = new EclipseTool();
    const Widgets w = widgets(*tool);
    QVERIFY(w.startDate && w.stopDate && w.compute && w.stack && w.model);

    // Two years of full moons: the search is still running when the tool is deleted.
    w.startDate->setDateTime(QDateTime(QDate(2025, 1, 1), QTime(0, 0), QTimeZone::utc()));
    w.stopDate->setDateTime(QDateTime(QDate(2027, 1, 1), QTime(0, 0), QTimeZone::utc()));
    w.compute->click();
    QTRY_VERIFY(w.stack->currentIndex() == 1);
    QTest::qWait(200);

    delete tool;
    QVERIFY(tool.isNull());

    QThreadPool::globalInstance()->waitForDone();
    QTest::qWait(100);
}

QTEST_MAIN(TestEclipseTool)

#include "testeclipsetool.moc"
