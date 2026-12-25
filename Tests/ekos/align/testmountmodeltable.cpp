/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

/*
 * Tests for the point table of the Mount Model Tool: dragging a row in the vertical header must reorder the
 * alignment points the tool works through, not only the rows on screen.
 */

#include "ekos/align/mountmodel.h"
#include "kstarsdata.h"

#include "../../testhelpers.h"

#include <QHeaderView>
#include <QTableWidgetItem>
#include <QTest>

#include <memory>

class TestMountModelTable : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testMoveAlignPoint_data();
        void testMoveAlignPoint();
        void testMoveAlignPointDuringRun_data();
        void testMoveAlignPointDuringRun();
        void testStatusStaysInPlace_data();
        void testStatusStaysInPlace();

    private:
        // fill the table with one row per name, every column of a row holding "<name><column>"
        static void fillTable(QTableWidget *table, const QStringList &names);
        // names of the rows in their logical order, the order the tool works through them
        static QStringList logicalNames(QTableWidget *table);
        // texts of the status column, row by row
        static QStringList statusTexts(QTableWidget *table);

        // the status column, after RA, DE and the object name
        static constexpr int statusColumn = 3;
};

void TestMountModelTable::initTestCase()
{
    KTEST_BEGIN();
    // The Mount Model Tool builds its list of alignment stars from the sky composite
    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestMountModelTable::cleanupTestCase()
{
    KTEST_END();
}

void TestMountModelTable::fillTable(QTableWidget *table, const QStringList &names)
{
    table->setRowCount(0);
    for (const QString &name : names)
    {
        const int row = table->rowCount();
        table->insertRow(row);
        for (int column = 0; column < table->columnCount(); column++)
            table->setItem(row, column, new QTableWidgetItem(name + QString::number(column)));
    }
}

QStringList TestMountModelTable::logicalNames(QTableWidget *table)
{
    QStringList names;
    for (int row = 0; row < table->rowCount(); row++)
    {
        // every column of the point must have moved with its row
        const QString name = table->item(row, 0)->text().chopped(1);
        for (int column = 1; column < statusColumn; column++)
            if (table->item(row, column)->text() != name + QString::number(column))
                return QStringList();
        names << name;
    }
    return names;
}

void TestMountModelTable::testMoveAlignPoint_data()
{
    QTest::addColumn<int>("from");
    QTest::addColumn<int>("to");
    QTest::addColumn<QStringList>("expected");

    // moveAlignPoint() swaps the dragged row with the row at the drop position
    QTest::newRow("first to last") << 0 << 2 << QStringList({"C", "B", "A"});
    QTest::newRow("last to first") << 2 << 0 << QStringList({"C", "B", "A"});
    QTest::newRow("neighbours") << 1 << 2 << QStringList({"A", "C", "B"});
}

void TestMountModelTable::testMoveAlignPoint()
{
    QFETCH(int, from);
    QFETCH(int, to);
    QFETCH(QStringList, expected);

    // the tool reads nothing from its Align parent while the table is edited
    auto model = std::make_unique<Ekos::MountModel>(nullptr);
    QTableWidget *table = model->alignTable;
    QVERIFY(table->columnCount() > 1);
    fillTable(table, {"A", "B", "C"});

    // a drag in the vertical header moves its section, as moveSection() does
    table->verticalHeader()->moveSection(from, to);

    // the points have changed places in the table
    QCOMPARE(logicalNames(table), expected);
    // and the header shows the rows in their logical order again
    for (int row = 0; row < table->rowCount(); row++)
        QCOMPARE(table->verticalHeader()->visualIndex(row), row);
}

void TestMountModelTable::testMoveAlignPointDuringRun_data()
{
    QTest::addColumn<bool>("running");
    QTest::addColumn<int>("from");
    QTest::addColumn<int>("to");
    QTest::addColumn<QStringList>("expected");

    // B is the current point: A has been visited, C and D have not
    const QStringList unchanged({"A", "B", "C", "D"});
    QTest::newRow("running, visited point") << true << 0 << 3 << unchanged;
    QTest::newRow("running, onto visited point") << true << 3 << 0 << unchanged;
    QTest::newRow("running, current point") << true << 1 << 3 << unchanged;
    QTest::newRow("running, onto current point") << true << 3 << 1 << unchanged;
    QTest::newRow("running, points to visit") << true << 2 << 3 << QStringList({"A", "B", "D", "C"});
    QTest::newRow("paused, visited point") << false << 0 << 2 << unchanged;
    QTest::newRow("paused, current point") << false << 1 << 3 << QStringList({"A", "D", "C", "B"});
}

void TestMountModelTable::testMoveAlignPointDuringRun()
{
    QFETCH(bool, running);
    QFETCH(int, from);
    QFETCH(int, to);
    QFETCH(QStringList, expected);

    auto model = std::make_unique<Ekos::MountModel>(nullptr);
    QTableWidget *table = model->alignTable;
    fillTable(table, {"A", "B", "C", "D"});

    // a run in progress, or paused, at the second point: starting a real run needs a mount
    model->m_IsRunning = running;
    model->currentAlignmentPoint = 1;

    table->verticalHeader()->moveSection(from, to);

    // the points visited, and the one being solved, keep their places, so the run carries on where it was
    QCOMPARE(logicalNames(table), expected);
    for (int row = 0; row < table->rowCount(); row++)
        QCOMPARE(table->verticalHeader()->visualIndex(row), row);
    QCOMPARE(model->currentAlignmentPoint, 1);
}

QStringList TestMountModelTable::statusTexts(QTableWidget *table)
{
    QStringList texts;
    for (int row = 0; row < table->rowCount(); row++)
        texts << table->item(row, statusColumn)->text();
    return texts;
}

void TestMountModelTable::testStatusStaysInPlace_data()
{
    QTest::addColumn<bool>("running");
    QTest::addColumn<int>("from");
    QTest::addColumn<int>("to");
    QTest::addColumn<QStringList>("expected");

    // B is the current point
    QTest::newRow("running, points to visit") << true << 2 << 3 << QStringList({"A", "B", "D", "C"});
    QTest::newRow("paused, paused point") << false << 1 << 3 << QStringList({"A", "D", "C", "B"});
}

void TestMountModelTable::testStatusStaysInPlace()
{
    QFETCH(bool, running);
    QFETCH(int, from);
    QFETCH(int, to);
    QFETCH(QStringList, expected);

    auto model = std::make_unique<Ekos::MountModel>(nullptr);
    QTableWidget *table = model->alignTable;
    QCOMPARE(table->columnCount(), statusColumn + 1);
    fillTable(table, {"A", "B", "C", "D"});
    // the status shows how far the run has come; each row's text differs, so a moved status shows
    const QStringList status({"done", "current", "third", "fourth"});
    for (int row = 0; row < table->rowCount(); row++)
        table->item(row, statusColumn)->setText(status[row]);

    model->m_IsRunning = running;
    model->currentAlignmentPoint = 1;

    table->verticalHeader()->moveSection(from, to);

    // the points change places, their status stays with the row, where the run is
    QCOMPARE(logicalNames(table), expected);
    QCOMPARE(statusTexts(table), status);
}

QTEST_MAIN(TestMountModelTable)

#include "testmountmodeltable.moc"
