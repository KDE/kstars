/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

/*
 * Tests for the decisions of the automatic PAC correction in the Polar Alignment Assistant: which errors are sent to
 * the corrector, when an axis error increase is confirmed by another solve, when Auto Change Direction reverses an
 * axis, the deadband of each axis and the no-improvement guard.
 */

#include "ekos/align/paccorrectionplanner.h"

#include <QTest>

using namespace Ekos;

namespace
{
// The planner works in degrees; the cases are easier to read in arcminutes.
double deg(double arcmin)
{
    return arcmin / 60.0;
}

bool hasMessage(const PACCorrectionPlanner::Result &result, const QString &text)
{
    for (const auto &message : result.messages)
        if (message.contains(text))
            return true;
    return false;
}
}

class TestPACCorrectionPlanner : public QObject
{
        Q_OBJECT

    private slots:
        void testFirstCorrectionIsSent();
        void testDeadbandLeavesOutSmallAxis();
        void testBothAxesInsideDeadband();
        void testIncreaseIsConfirmedBeforeReversing();
        void testIncreaseNotConfirmedKeepsDirection();
        void testReversalAppliesToLaterCorrections_data();
        void testReversalAppliesToLaterCorrections();
        void testReversalAppliesDuringConfirmationOfOtherAxis();
        void testAutoChangeDirectionOff();
        void testAxisInsideDeadbandIsNotReversed();
        void testNoImprovementStops();
        void testReset();
};

void TestPACCorrectionPlanner::testFirstCorrectionIsSent()
{
    PACCorrectionPlanner planner;
    const auto result = planner.next(deg(-30), deg(10), 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(-30));
    QCOMPARE(result.altError, deg(10));
    QVERIFY(result.messages.isEmpty());
}

void TestPACCorrectionPlanner::testDeadbandLeavesOutSmallAxis()
{
    // Threshold 2' gives a deadband of 0.2' per axis.
    PACCorrectionPlanner planner;
    const auto result = planner.next(deg(10), deg(0.1), 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(10));
    QCOMPARE(result.altError, 0.0);
    QVERIFY(hasMessage(result, "not correcting altitude"));
}

void TestPACCorrectionPlanner::testBothAxesInsideDeadband()
{
    // Threshold 30' gives a deadband of 3' per axis.
    PACCorrectionPlanner planner;
    const auto result = planner.next(deg(1), deg(-1), 30.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::NOTHING_TO_CORRECT);
    QCOMPARE(result.azError, 0.0);
    QCOMPARE(result.altError, 0.0);
}

void TestPACCorrectionPlanner::testIncreaseIsConfirmedBeforeReversing()
{
    PACCorrectionPlanner planner;
    QCOMPARE(planner.next(deg(-60), 0, 2.0, true).action, PACCorrectionPlanner::SEND_CORRECTION);

    // The error grew after the correction: solve again before reversing, without a correction.
    auto result = planner.next(deg(-90), 0, 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::CONFIRM);
    QVERIFY(hasMessage(result, "re-solving to confirm"));

    // Confirmed: the correction goes the other way.
    result = planner.next(deg(-95), 0, 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(95));
    QVERIFY(hasMessage(result, "reversing Az direction"));
}

void TestPACCorrectionPlanner::testIncreaseNotConfirmedKeepsDirection()
{
    PACCorrectionPlanner planner;
    planner.next(deg(-60), 0, 2.0, true);
    QCOMPARE(planner.next(deg(-90), 0, 2.0, true).action, PACCorrectionPlanner::CONFIRM);

    // The second solve is below the error before the increase: it was noise.
    const auto result = planner.next(deg(-50), 0, 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(-50));
    QVERIFY(hasMessage(result, "Az error increase not confirmed"));
}

void TestPACCorrectionPlanner::testReversalAppliesToLaterCorrections_data()
{
    QTest::addColumn<bool>("altitude");
    QTest::newRow("azimuth") << false;
    QTest::newRow("altitude") << true;
}

void TestPACCorrectionPlanner::testReversalAppliesToLaterCorrections()
{
    // The errors of an Ekos run with an Avalon UPAS whose azimuth axis moved the wrong way: once the reversal is
    // confirmed, every later correction of that axis must be reversed too, not only the first one.
    QFETCH(bool, altitude);
    PACCorrectionPlanner planner;
    auto next = [&](double arcmin)
    {
        return altitude ? planner.next(0, deg(arcmin), 2.0, true) : planner.next(deg(arcmin), 0, 2.0, true);
    };
    auto sent = [&](const PACCorrectionPlanner::Result & result)
    {
        return altitude ? result.altError : result.azError;
    };

    QCOMPARE(next(-60).action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(next(-92.7).action, PACCorrectionPlanner::CONFIRM);

    auto result = next(-145.9);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(sent(result), deg(145.9));

    for (double error :
            {
                -37.7, -10.0, 3.0
            })
    {
        result = next(error);
        QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
        QCOMPARE(sent(result), deg(-error));
    }
}

void TestPACCorrectionPlanner::testReversalAppliesDuringConfirmationOfOtherAxis()
{
    PACCorrectionPlanner planner;
    planner.next(deg(-60), deg(20), 2.0, true);
    QCOMPARE(planner.next(deg(-90), deg(15), 2.0, true).action, PACCorrectionPlanner::CONFIRM);

    // Azimuth reversed, altitude unchanged.
    auto result = planner.next(deg(-95), deg(14), 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(95));
    QCOMPARE(result.altError, deg(14));

    // Now altitude grows. The correction after its confirmation reverses altitude and keeps azimuth reversed.
    QCOMPARE(planner.next(deg(-40), deg(25), 2.0, true).action, PACCorrectionPlanner::CONFIRM);
    result = planner.next(deg(-38), deg(26), 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(38));
    QCOMPARE(result.altError, deg(-26));
}

void TestPACCorrectionPlanner::testAutoChangeDirectionOff()
{
    PACCorrectionPlanner planner;
    planner.next(deg(-60), 0, 2.0, false);

    // No confirmation and no reversal without Auto Change Direction.
    const auto result = planner.next(deg(-90), 0, 2.0, false);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(-90));
}

void TestPACCorrectionPlanner::testAxisInsideDeadbandIsNotReversed()
{
    // Altitude stays inside the 0.2' deadband, so it was never moved and its change is noise.
    PACCorrectionPlanner planner;
    planner.next(deg(-60), deg(0.1), 2.0, true);
    const auto result = planner.next(deg(-30), deg(0.15), 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(-30));
    QCOMPARE(result.altError, 0.0);
}

void TestPACCorrectionPlanner::testNoImprovementStops()
{
    PACCorrectionPlanner planner;
    QCOMPARE(planner.next(deg(-60), 0, 2.0, false).action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(planner.next(deg(-70), 0, 2.0, false).action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(planner.next(deg(-80), 0, 2.0, false).action, PACCorrectionPlanner::SEND_CORRECTION);

    const auto result = planner.next(deg(-90), 0, 2.0, false);
    QCOMPARE(result.action, PACCorrectionPlanner::STOP_NO_IMPROVEMENT);
    QVERIFY(hasMessage(result, "Stopping polar alignment"));
}

void TestPACCorrectionPlanner::testReset()
{
    PACCorrectionPlanner planner;
    planner.next(deg(-60), 0, 2.0, true);
    QCOMPARE(planner.next(deg(-90), 0, 2.0, true).action, PACCorrectionPlanner::CONFIRM);

    // A new refresh session starts without the earlier errors.
    planner.reset();
    const auto result = planner.next(deg(-90), 0, 2.0, true);
    QCOMPARE(result.action, PACCorrectionPlanner::SEND_CORRECTION);
    QCOMPARE(result.azError, deg(-90));
    QVERIFY(!hasMessage(result, "No improvement"));
}

QTEST_GUILESS_MAIN(TestPACCorrectionPlanner)

#include "testpaccorrectionplanner.moc"
