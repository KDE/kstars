/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "paccorrectionplanner.h"

#include <KLocalizedString>

#include <cmath>

namespace Ekos
{

void PACCorrectionPlanner::reset()
{
    *this = PACCorrectionPlanner();
}

PACCorrectionPlanner::Result PACCorrectionPlanner::next(double azError, double altError, double successThreshold,
        bool autoChangeDirection)
{
    Result result;

    // Total error in arcminutes.
    const double totalErrorArcMin = std::hypot(azError, altError) * 60.0;

    // Determine corrected errors. A confirmed reversal applies to every later correction of the axis, not only to
    // the first one: the axis keeps moving the wrong way otherwise, with growing corrections.
    double correctedAzError  = m_AzDirectionFlipped  ? -azError  : azError;
    double correctedAltError = m_AltDirectionFlipped ? -altError : altError;

    // -----------------------------------------------------------------------
    // CONFIRMATION PATH
    // A confirmation re-solve was triggered last iteration because an axis
    // error increased. We now check whether the increase is real (confirmed)
    // or was just measurement noise (not confirmed). No correction was sent
    // during the confirmation capture, so we intentionally skip the
    // no-improvement counter here — the mount hasn't moved.
    // -----------------------------------------------------------------------
    if (m_ConfirmationPending)
    {
        m_ConfirmationPending = false;

        if (autoChangeDirection)
        {
            // Compare against the same m_Prev* values stored before the confirmation solve.
            if (m_PrevAzCorrected && std::fabs(azError) > std::fabs(m_PrevAzError) && !m_AzDirectionFlipped)
            {
                correctedAzError     = -azError;
                m_AzDirectionFlipped = true;
                result.messages << i18n("PAC: Az error increase confirmed (%1' → %2') – reversing Az direction.",
                                        QString::number(m_PrevAzError * 60.0, 'f', 1),
                                        QString::number(azError       * 60.0, 'f', 1));
            }
            else
            {
                result.messages << i18n("PAC: Az error increase not confirmed (likely noise) – keeping original direction.");
            }

            if (m_PrevAltCorrected && std::fabs(altError) > std::fabs(m_PrevAltError) && !m_AltDirectionFlipped)
            {
                correctedAltError     = -altError;
                m_AltDirectionFlipped = true;
                result.messages << i18n("PAC: Alt error increase confirmed (%1' → %2') – reversing Alt direction.",
                                        QString::number(m_PrevAltError * 60.0, 'f', 1),
                                        QString::number(altError       * 60.0, 'f', 1));
            }
            else
            {
                result.messages << i18n("PAC: Alt error increase not confirmed (likely noise) – keeping original direction.");
            }
        }

        // Update stored errors and fall through to send the (possibly flipped) correction.
        m_PrevAzError             = azError;
        m_PrevAltError            = altError;
        m_HasPrevCorrectionErrors = true;
    }
    else
    {
        // -----------------------------------------------------------------------
        // NORMAL PATH
        // -----------------------------------------------------------------------

        // No-improvement guard: counts iterations where a real correction was sent
        // but total error still did not improve. Aborts after MAX_NO_IMPROVEMENT.
        if (totalErrorArcMin < m_BestTotalError)
        {
            m_BestTotalError     = totalErrorArcMin;
            m_NoImprovementCount = 0;
        }
        else
        {
            ++m_NoImprovementCount;
            result.messages << i18n("PAC: No improvement for %1 consecutive iteration(s) (best: %2', current: %3').",
                                    m_NoImprovementCount,
                                    QString::number(m_BestTotalError, 'f', 1),
                                    QString::number(totalErrorArcMin, 'f', 1));
            if (m_NoImprovementCount >= MAX_NO_IMPROVEMENT)
            {
                result.messages << i18n("PAC: No improvement after %1 consecutive iterations. "
                                        "Best error reached: %2'. Stopping polar alignment.",
                                        MAX_NO_IMPROVEMENT,
                                        QString::number(m_BestTotalError, 'f', 1));
                result.action = STOP_NO_IMPROVEMENT;
                return result;
            }
        }

        // Check whether any axis error increased compared with the previous correction.
        // If so, request a confirmation re-solve (no correction sent) before flipping.
        bool needConfirmation = false;
        if (autoChangeDirection && m_HasPrevCorrectionErrors)
        {
            if (m_PrevAzCorrected && std::fabs(azError) > std::fabs(m_PrevAzError) && !m_AzDirectionFlipped)
            {
                needConfirmation = true;
                result.messages << i18n("PAC: Az error increased (%1' → %2') – re-solving to confirm before direction change.",
                                        QString::number(m_PrevAzError * 60.0, 'f', 1),
                                        QString::number(azError       * 60.0, 'f', 1));
            }
            if (m_PrevAltCorrected && std::fabs(altError) > std::fabs(m_PrevAltError) && !m_AltDirectionFlipped)
            {
                needConfirmation = true;
                result.messages << i18n("PAC: Alt error increased (%1' → %2') – re-solving to confirm before direction change.",
                                        QString::number(m_PrevAltError * 60.0, 'f', 1),
                                        QString::number(altError       * 60.0, 'f', 1));
            }
        }

        if (needConfirmation)
        {
            // Trigger a confirmation re-solve without sending any correction.
            // m_PrevAzError / m_PrevAltError are intentionally NOT updated here so
            // the same baseline is used for comparison in the confirmation call.
            m_ConfirmationPending = true;
            result.action = CONFIRM;
            return result;
        }

        // No confirmation needed: update stored errors and send correction.
        m_PrevAzError             = azError;
        m_PrevAltError            = altError;
        m_HasPrevCorrectionErrors = true;
    }

    // Leave out an axis whose error is negligible compared to the success threshold.
    const double deadbandArcMin = successThreshold * AXIS_DEADBAND_FRACTION;
    const bool correctAz  = std::fabs(correctedAzError)  * 60.0 >= deadbandArcMin;
    const bool correctAlt = std::fabs(correctedAltError) * 60.0 >= deadbandArcMin;
    m_PrevAzCorrected  = correctAz;
    m_PrevAltCorrected = correctAlt;

    if (!correctAz)
    {
        result.messages << i18n("PAC: Az error %1' is below %2', not correcting azimuth.",
                                QString::number(correctedAzError * 60.0, 'f', 2),
                                QString::number(deadbandArcMin, 'f', 2));
        correctedAzError = 0;
    }
    if (!correctAlt)
    {
        result.messages << i18n("PAC: Alt error %1' is below %2', not correcting altitude.",
                                QString::number(correctedAltError * 60.0, 'f', 2),
                                QString::number(deadbandArcMin, 'f', 2));
        correctedAltError = 0;
    }

    // Both axes inside the deadband cannot exceed the success threshold, but guard anyway.
    if (!correctAz && !correctAlt)
    {
        result.action = NOTHING_TO_CORRECT;
        return result;
    }

    result.action   = SEND_CORRECTION;
    result.azError  = correctedAzError;
    result.altError = correctedAltError;
    return result;
}

}
