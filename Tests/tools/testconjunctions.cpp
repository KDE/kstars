/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"
#include "threadpoolblocker.h"

#include "conjunctions.h"
#include "ksplanetbase.h"
#include "kstarsdata.h"
#include "skycomponents/skymapcomposite.h"

#include <QAbstractItemModel>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QElapsedTimer>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableView>
#include <QTest>
#include <QThreadPool>
#include <QTimeZone>
#include <QTimer>

/**
 * @brief Tests that the Conjunctions tool uses widgets and the sky composite only on the GUI thread.
 *
 * The closest approaches are computed on worker threads. The tool must read its inputs when
 * Compute is pressed, create its progress dialog on the GUI thread, and not be used by a
 * worker after it is deleted.
 */
class TestConjunctions : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();
        void cleanup();

        void testFindsVenusJupiter2025();
        void testSingleObject();
        void testInputsAreReadWhenComputeIsPressed();
        void testProgressDialogOnGuiThread();
        void testCancelStopsSearch();
        void testDeletedBeforeSearchStarts();

    private:
        struct Widgets
        {
            QDateTimeEdit *startDate { nullptr };
            QDateTimeEdit *stopDate { nullptr };
            QComboBox *filter { nullptr };
            QComboBox *object2 { nullptr };
            QPushButton *compute { nullptr };
            QStackedWidget *stack { nullptr };
            QAbstractItemModel *model { nullptr };
            bool valid() const
            {
                return startDate && stopDate && filter && object2 && compute && stack && model;
            }
        };
        static Widgets widgets(ConjunctionsTool &tool);
        static void setRange(const Widgets &w, const QDate &start, const QDate &stop);
        /** Rows as "object 1, object 2, date". */
        static QStringList rows(const Widgets &w);
        static bool searchEnded(ConjunctionsTool &tool);

        // The filter entries, as the tool fills them in.
        static constexpr int SingleObject = 0;
        static constexpr int Planets = 4;
};

void TestConjunctions::initTestCase()
{
    KTEST_BEGIN();

    // The tool takes the location and the objects from KStarsData.
    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestConjunctions::cleanupTestCase()
{
    KTEST_END();
}

void TestConjunctions::cleanup()
{
    // A failed test may leave a worker running: let it end before the next test.
    QThreadPool::globalInstance()->waitForDone();
    QTest::qWait(100);
}

TestConjunctions::Widgets TestConjunctions::widgets(ConjunctionsTool &tool)
{
    Widgets w;
    w.startDate = tool.findChild<QDateTimeEdit *>(QStringLiteral("startDate"));
    w.stopDate  = tool.findChild<QDateTimeEdit *>(QStringLiteral("stopDate"));
    w.filter    = tool.findChild<QComboBox *>(QStringLiteral("FilterTypeComboBox"));
    w.object2   = tool.findChild<QComboBox *>(QStringLiteral("Obj2ComboBox"));
    w.compute   = tool.findChild<QPushButton *>(QStringLiteral("ComputeButton"));
    w.stack     = tool.findChild<QStackedWidget *>(QStringLiteral("ComputeStack"));
    auto *view  = tool.findChild<QTableView *>(QStringLiteral("OutputList"));
    w.model     = view ? view->model() : nullptr;
    return w;
}

void TestConjunctions::setRange(const Widgets &w, const QDate &start, const QDate &stop)
{
    w.startDate->setDateTime(QDateTime(start, QTime(0, 0), QTimeZone::utc()));
    w.stopDate->setDateTime(QDateTime(stop, QTime(0, 0), QTimeZone::utc()));
}

QStringList TestConjunctions::rows(const Widgets &w)
{
    QStringList result;
    for (int row = 0; row < w.model->rowCount(); ++row)
    {
        const QDate date = QDateTime::fromString(w.model->index(row, 1).data().toString(), Qt::ISODate).date();
        result << QStringLiteral("%1, %2, %3").arg(w.model->index(row, 2).data().toString(),
                w.model->index(row, 3).data().toString(), date.toString(Qt::ISODate));
    }
    return result;
}

bool TestConjunctions::searchEnded(ConjunctionsTool &tool)
{
    // A search through a list of objects keeps its progress dialog until it ends. Between two
    // objects no worker runs, so the dialog is what shows that the search goes on.
    return tool.findChildren<QProgressDialog *>().isEmpty() && QThreadPool::globalInstance()->activeThreadCount() == 0;
}

void TestConjunctions::testFindsVenusJupiter2025()
{
    ConjunctionsTool tool(nullptr);
    const Widgets w = widgets(tool);
    QVERIFY(w.valid());

    // Venus passed 0.9 degrees from Jupiter on 12 August 2025. The other planets stayed further away.
    setRange(w, QDate(2025, 8, 1), QDate(2025, 8, 31));
    w.filter->setCurrentIndex(Planets);
    w.object2->setCurrentIndex(KSPlanetBase::JUPITER);
    w.compute->click();

    QTRY_VERIFY_WITH_TIMEOUT(searchEnded(tool), 120000);
    QCOMPARE(rows(w), QStringList({ QStringLiteral("Venus, Jupiter, 2025-08-12") }));
}

void TestConjunctions::testSingleObject()
{
    ConjunctionsTool tool(nullptr);
    const Widgets w = widgets(tool);
    QVERIFY(w.valid());

    SkyObject *venus = KStarsData::Instance()->skyComposite()->findByName(QStringLiteral("Venus"));
    QVERIFY(venus != nullptr);
    tool.Object1 = SkyObject_s(venus->clone());

    setRange(w, QDate(2025, 8, 1), QDate(2025, 8, 31));
    w.filter->setCurrentIndex(SingleObject);
    w.object2->setCurrentIndex(KSPlanetBase::JUPITER);
    w.compute->click();

    // The single object search shows a progress bar in place of the Compute button until it ends.
    QTRY_VERIFY_WITH_TIMEOUT(w.stack->currentIndex() == 0 && searchEnded(tool), 120000);
    QCOMPARE(rows(w), QStringList({ QStringLiteral("Venus, Jupiter, 2025-08-12") }));
    QVERIFY(QApplication::overrideCursor() == nullptr);
}

void TestConjunctions::testInputsAreReadWhenComputeIsPressed()
{
    ConjunctionsTool tool(nullptr);
    const Widgets w = widgets(tool);
    QVERIFY(w.valid());

    {
        // Keep the worker from starting until the inputs have been changed again.
        ThreadPoolBlocker blocker;

        setRange(w, QDate(2025, 8, 1), QDate(2025, 8, 31));
        w.filter->setCurrentIndex(Planets);
        w.object2->setCurrentIndex(KSPlanetBase::JUPITER);
        w.compute->click();

        // While the dialog is modal, only code can change the widgets, but the worker must
        // still use the values it was started with.
        setRange(w, QDate(2026, 1, 1), QDate(2026, 1, 31));
        w.object2->setCurrentIndex(KSPlanetBase::SATURN);
    }

    QTRY_VERIFY_WITH_TIMEOUT(searchEnded(tool), 120000);
    QCOMPARE(rows(w), QStringList({ QStringLiteral("Venus, Jupiter, 2025-08-12") }));
}

void TestConjunctions::testProgressDialogOnGuiThread()
{
    ConjunctionsTool tool(nullptr);
    const Widgets w = widgets(tool);
    QVERIFY(w.valid());

    // Record each progress dialog the tool creates, from the GUI thread.
    QList<QThread *> dialogThreads;
    QTimer watch;
    watch.setInterval(1);
    connect(&watch, &QTimer::timeout, this, [&tool, &dialogThreads]()
    {
        for (auto *dialog : tool.findChildren<QProgressDialog *>())
            dialogThreads.append(dialog->thread());
    });

    setRange(w, QDate(2025, 1, 1), QDate(2030, 1, 1));
    w.filter->setCurrentIndex(Planets);
    w.object2->setCurrentIndex(KSPlanetBase::JUPITER);
    watch.start();
    w.compute->click();

    QTRY_VERIFY_WITH_TIMEOUT(searchEnded(tool), 300000);
    watch.stop();

    QVERIFY(!dialogThreads.isEmpty());
    for (auto *thread : dialogThreads)
        QCOMPARE(thread, QThread::currentThread());
}

void TestConjunctions::testCancelStopsSearch()
{
    ConjunctionsTool tool(nullptr);
    const Widgets w = widgets(tool);
    QVERIFY(w.valid());

    // Twenty years for every planet: the search is still running when it is canceled.
    setRange(w, QDate(2025, 1, 1), QDate(2045, 1, 1));
    w.filter->setCurrentIndex(Planets);
    w.object2->setCurrentIndex(KSPlanetBase::JUPITER);
    w.compute->click();

    QPointer<QProgressDialog> dialog;
    QTRY_VERIFY((dialog = tool.findChild<QProgressDialog *>()) != nullptr);
    QTRY_VERIFY(dialog->value() >= 1);
    const int objectsAtCancel = dialog->value();
    const int objects = dialog->maximum();
    QElapsedTimer timer;
    timer.start();
    QMetaObject::invokeMethod(dialog, "cancel", Qt::QueuedConnection);

    QTRY_VERIFY_WITH_TIMEOUT(searchEnded(tool), 120000);
    qInfo() << "canceled at object" << objectsAtCancel << "of" << objects << ", ended" << timer.elapsed() << "ms later";
    QVERIFY(objectsAtCancel < objects);
}

void TestConjunctions::testDeletedBeforeSearchStarts()
{
    auto *tool = new ConjunctionsTool(nullptr);
    const Widgets w = widgets(*tool);
    QVERIFY(w.valid());
    setRange(w, QDate(2025, 8, 1), QDate(2025, 8, 31));
    w.filter->setCurrentIndex(Planets);
    w.object2->setCurrentIndex(KSPlanetBase::JUPITER);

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

QTEST_MAIN(TestConjunctions)

#include "testconjunctions.moc"
