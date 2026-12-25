/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "kstarsdata.h"
#include "kstarsdatetime.h"
#include "tools/eclipsetool/lunareclipsehandler.h"

#include <QSignalSpy>
#include <QTest>

/**
 * @brief Tests LunarEclipseHandler, the search behind Tools > Eclipse Finder.
 *
 * The progress checks are regression tests: the progress reported while each full moon was
 * searched was computed with an integer division (1 / total), so it was always 0 and the bar
 * only moved once per full moon.
 */
class TestLunarEclipseHandler : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testFindsEclipsesOf2025();
        void testProgressRisesWhileEachFullMoonIsSearched();
        void testSecondSearchReportsTheSameProgress();

    private:
        static long double jd(int year, int month, int day, int hour = 0, int minute = 0);
        static QList<int> progressOf(LunarEclipseHandler &handler, long double startJD, long double endJD,
                                     EclipseHandler::EclipseVector *eclipses = nullptr);
};

void TestLunarEclipseHandler::initTestCase()
{
    KTEST_BEGIN();

    // ApproachSolver takes its default location from KStarsData.
    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestLunarEclipseHandler::cleanupTestCase()
{
    KTEST_END();
}

long double TestLunarEclipseHandler::jd(int year, int month, int day, int hour, int minute)
{
    return KStarsDateTime(QDateTime(QDate(year, month, day), QTime(hour, minute), QTimeZone::UTC)).djd();
}

QList<int> TestLunarEclipseHandler::progressOf(LunarEclipseHandler &handler, long double startJD, long double endJD,
        EclipseHandler::EclipseVector *eclipses)
{
    QSignalSpy spy(&handler, &EclipseHandler::signalProgress);
    const EclipseHandler::EclipseVector found = handler.computeEclipses(startJD, endJD);
    if (eclipses != nullptr)
        *eclipses = found;

    QList<int> progress;
    for (const QList<QVariant> &arguments : std::as_const(spy))
        progress.append(arguments.at(0).toInt());
    return progress;
}

void TestLunarEclipseHandler::testFindsEclipsesOf2025()
{
    // The two total lunar eclipses of 2025: greatest eclipse 14 March 06:58 UT and 7 September 18:11 UT.
    const QList<long double> expected { jd(2025, 3, 14, 6, 58), jd(2025, 9, 7, 18, 11) };

    LunarEclipseHandler handler;
    EclipseHandler::EclipseVector eclipses;
    progressOf(handler, jd(2025, 1, 1), jd(2026, 1, 1), &eclipses);

    for (const long double expectedJD : expected)
    {
        bool found = false;
        for (const EclipseEvent_s &eclipse : std::as_const(eclipses))
        {
            if (std::abs(static_cast<double>(eclipse->getJD() - expectedJD)) < 0.1)
            {
                found = true;
                QCOMPARE(eclipse->getType(), EclipseEvent::FULL);
            }
        }
        QVERIFY2(found, qPrintable(QString("no eclipse found near JD %1").arg(static_cast<double>(expectedJD), 0, 'f', 2)));
    }
}

void TestLunarEclipseHandler::testProgressRisesWhileEachFullMoonIsSearched()
{
    LunarEclipseHandler handler;
    const QList<int> progress = progressOf(handler, jd(2025, 1, 1), jd(2026, 1, 1));

    QVERIFY(!progress.isEmpty());
    QCOMPARE(progress.last(), 100);
    for (int i = 1; i < progress.size(); ++i)
        QVERIFY2(progress.at(i) >= progress.at(i - 1), qPrintable(QString("progress went back from %1 to %2")
                 .arg(progress.at(i - 1)).arg(progress.at(i))));

    // A year has 12 or 13 full moons. If progress were reported only once per full moon, there would
    // be at most 13 different values.
    const QSet<int> distinct(progress.cbegin(), progress.cend());
    QVERIFY2(distinct.size() > 13, qPrintable(QString("only %1 different progress values").arg(distinct.size())));
}

void TestLunarEclipseHandler::testSecondSearchReportsTheSameProgress()
{
    // The handler connects a progress lambda for each search. One left over from the first search
    // would report progress a second time, from variables that no longer exist.
    LunarEclipseHandler handler;
    EclipseHandler::EclipseVector first, second;
    const QList<int> firstProgress = progressOf(handler, jd(2025, 1, 1), jd(2025, 7, 1), &first);
    const QList<int> secondProgress = progressOf(handler, jd(2025, 1, 1), jd(2025, 7, 1), &second);

    QCOMPARE(secondProgress, firstProgress);
    QCOMPARE(second.size(), first.size());
}

QTEST_MAIN(TestLunarEclipseHandler)

#include "testlunareclipsehandler.moc"
