/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QStringList>

#include <limits>

namespace Ekos
{

/**
 * @brief The PACCorrectionPlanner class decides what the Polar Alignment Assistant does with each refresh solve
 * while a Polar Alignment Corrector (PAC) applies the corrections: send a correction, solve again first to confirm
 * that an axis error increased, or stop because the error no longer improves. With Auto Change Direction it reverses
 * an axis whose corrections are confirmed to move it the wrong way. An axis whose error is negligible compared to the
 * success threshold is left out.
 *
 * It holds no devices or widgets, so it can be tested on its own. The caller checks the success threshold and the
 * correction timeout before it calls next().
 */
class PACCorrectionPlanner
{
    public:
        enum Action
        {
            /** Send azError and altError of the result to the PAC. */
            SEND_CORRECTION,
            /** An axis error increased: capture and solve again, without a correction, to confirm it. */
            CONFIRM,
            /** Both axes are inside the deadband: capture and solve again without a correction. */
            NOTHING_TO_CORRECT,
            /** The total error did not improve for MAX_NO_IMPROVEMENT iterations: stop polar alignment. */
            STOP_NO_IMPROVEMENT
        };

        struct Result
        {
            Action action { NOTHING_TO_CORRECT };
            /** Errors to correct in degrees, with the direction applied; 0 for an axis that is left out. */
            double azError { 0 };
            double altError { 0 };
            /** Messages for the user, in the order they occurred. */
            QStringList messages;
        };

        /** @brief Forget all earlier corrections, for a new refresh session. */
        void reset();

        /**
         * @brief next Decide what to do with a new measurement of the polar alignment error.
         * @param azError Azimuth error in degrees.
         * @param altError Altitude error in degrees.
         * @param successThreshold Total error in arcminutes at which polar alignment succeeds. The deadband of each
         * axis is AXIS_DEADBAND_FRACTION of it.
         * @param autoChangeDirection True to reverse an axis whose error is confirmed to increase after a correction.
         */
        Result next(double azError, double altError, double successThreshold, bool autoChangeDirection);

        // Stop after this many consecutive iterations without an improvement of the total error.
        static constexpr int MAX_NO_IMPROVEMENT { 3 };
        // An axis whose error is below this fraction of the success threshold is not corrected.
        // Correcting the other axis alone can still reach the threshold, and a tiny move would
        // otherwise cost a full backlash cycle on correctors that compensate backlash.
        static constexpr double AXIS_DEADBAND_FRACTION { 0.1 };

    private:
        // Stored errors from the previous correction iteration, used by Auto Change Direction logic.
        // m_HasPrevCorrectionErrors becomes true after the first correction is sent.
        bool m_HasPrevCorrectionErrors { false };
        double m_PrevAzError  { 0.0 };
        double m_PrevAltError { 0.0 };
        // Whether each axis was actually sent in the previous correction. An axis inside the
        // deadband was not moved, so a change in its error is noise and must not flip its direction.
        bool m_PrevAzCorrected  { false };
        bool m_PrevAltCorrected { false };
        // Direction-reversal may only be applied once per axis per session to prevent oscillation.
        // Once an axis is reversed, all its later corrections are reversed.
        bool m_AzDirectionFlipped  { false };
        bool m_AltDirectionFlipped { false };
        // Set to true when an error increase is detected and we are waiting for a confirmation
        // re-solve (no correction sent) before committing to a direction flip.
        bool m_ConfirmationPending { false };
        // No-improvement tracking: if total error fails to beat m_BestTotalError for this
        // many consecutive iterations, the process is aborted.
        double m_BestTotalError     { std::numeric_limits<double>::max() };
        int    m_NoImprovementCount { 0 };
};

}
