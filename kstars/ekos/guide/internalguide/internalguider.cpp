/*
    SPDX-FileCopyrightText: 2016 Jasem Mutlaq <mutlaqja@ikarustech.com>.

    Based on lin_guider

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "internalguider.h"

#include "ekos_guide_debug.h"
#include "gmath.h"
#include "Options.h"
#include "auxiliary/kspaths.h"
#include "fitsviewer/fitsdata.h"
#include "fitsviewer/fitsview.h"
#include "guidealgorithms.h"
#include "kstarsdata.h"
#include "ksnotification.h"
#include "ekos/auxiliary/stellarsolverprofileeditor.h"
#include "fitsviewer/fitsdata.h"
#include "../guideview.h"
#include "ekos/guide/opsguide.h"

#include <KMessageBox>

#include <random>
#include <chrono>
#include <QTimer>
#include <QString>

#define MAX_GUIDE_STARS           10

using namespace std::chrono_literals;

namespace Ekos
{
InternalGuider::InternalGuider()
    : m_generator(m_randomDevice()), m_randomAngle(0.0, 360.0)
{
    // Create math object
    pmath.reset(new cgmath());
    connect(pmath.get(), &cgmath::newStarPosition, this, &InternalGuider::newStarPosition);
    connect(pmath.get(), &cgmath::guideStats, this, &InternalGuider::guideStats);
    connect(pmath.get(), &cgmath::newLog, this, &InternalGuider::newLog);
    connect(pmath.get(), &cgmath::newAIState, this, &InternalGuider::newAIState);

    state = GUIDE_IDLE;
    m_DitherOrigin = QVector3D(0, 0, 0);

    Q_EMIT guideInfo("");

    m_darkGuideTimer = std::make_unique<QTimer>(this);
    m_captureTimer = std::make_unique<QTimer>(this);
    m_ditherSettleTimer = std::make_unique<QTimer>(this);

    setDarkGuideTimerInterval();

    setExposureTime();

    connect(this, &Ekos::GuideInterface::frameCaptureRequested, this, [ = ]()
    {
        this->m_captureTimer->start();
    });
}

void InternalGuider::setExposureTime()
{
    Seconds seconds(Options::guideExposure());
    setTimer(m_captureTimer, seconds);
}

void InternalGuider::setTimer(std::unique_ptr<QTimer> &timer, Seconds seconds)
{
    const std::chrono::duration<double, std::milli> inMilliseconds(seconds);
    timer->setInterval((int)(inMilliseconds.count()));
}

void InternalGuider::setDarkGuideTimerInterval()
{
    constexpr double kMinInterval = 0.5;  // 0.5s is the shortest allowed dark-guiding period.
    double interval = Options::gPGDarkGuidingInterval();
    if (Options::aIDarkGuiding() && Options::rAGuidePulseAlgorithm() == Ekos::OpsGuide::AI_ALGORITHM)
    {
        interval = Options::aIDarkGuidingInterval();
    }
    const Seconds seconds(std::max(kMinInterval, interval));
    setTimer(m_darkGuideTimer, seconds);
}

void InternalGuider::resetDarkGuiding()
{
    m_darkGuideTimer->stop();
    m_captureTimer->stop();
}

bool InternalGuider::isInferencePeriodFinished()
{
    auto const contribution = pmath->getGPG().predictionContribution();
    return contribution >= 0.99;
}
bool InternalGuider::guide()
{
    if (state >= GUIDE_GUIDING)
    {
        return processGuiding();
    }

    if (state == GUIDE_SUSPENDED)
    {
        return true;
    }
    m_GuideFrame->disconnect(this);

    pmath->start();
    // A fresh guiding session must never inherit a suspension. The scheduler restarts guiding with
    // connectGuider() + guide() while guiding is suspended (e.g. after a block of flats), and Connect()
    // resets the state to IDLE without clearing it, so cgmath silently skipped every frame: no
    // corrections and no guide stats for the rest of the session (bug 526397).
    pmath->suspend(false);

    // AI algorithm selected but the AI guider could not be loaded (no/invalid weights): abort the
    // session rather than silently guiding with the standard algorithm. cgmath has already logged
    // the reason and shown a notification.
    if (pmath->aiRequiredButUnavailable())
    {
        state = GUIDE_ABORTED;
        Q_EMIT newStatus(state);
        return false;
    }

    Q_EMIT guideInfo("");

    m_starLostCounter = 0;
    m_highRMSCounter = 0;
    m_DitherOrigin = QVector3D(0, 0, 0);

    m_isFirstFrame = true;

    if (state == GUIDE_IDLE)
    {
        if (Options::saveGuideLog())
            guideLog.enable();
        GuideLog::GuideInfo info;
        fillGuideInfo(&info);
        guideLog.startGuiding(info);
    }
    state = GUIDE_GUIDING;

    Q_EMIT newStatus(state);

    Q_EMIT frameCaptureRequested();

    startDarkGuiding();

    return true;
}

/**
 * @brief InternalGuider::abort Abort all internal guider operations.
 * This includes calibration, dithering, guiding, capturing, and reacquiring.
 * The state is set to IDLE or ABORTED depending on the current state since
 * ABORTED can lead to different behavior by external actors than IDLE
 * @return True if abort succeeds, false otherwise.
 */
bool InternalGuider::abort()
{
    // calibrationStage = CAL_IDLE; remove totally when understand trackingStarSelected

    disableDitherSettleTimer();

    logFile.close();
    guideLog.endGuiding();
    Q_EMIT guideInfo("");

    if (state == GUIDE_CALIBRATING ||
            state == GUIDE_GUIDING ||
            state == GUIDE_DITHERING ||
            state == GUIDE_MANUAL_DITHERING ||
            state == GUIDE_REACQUIRE)
    {
        if (state == GUIDE_DITHERING || state == GUIDE_MANUAL_DITHERING)
            Q_EMIT newStatus(GUIDE_DITHERING_ERROR);
        Q_EMIT newStatus(GUIDE_ABORTED);

        qCDebug(KSTARS_EKOS_GUIDE) << "Aborting" << getGuideStatusString(state);
    }
    else
    {
        Q_EMIT newStatus(GUIDE_IDLE);
        qCDebug(KSTARS_EKOS_GUIDE) << "Stopping internal guider.";
    }

    resetDarkGuiding();
    disconnect(m_darkGuideTimer.get(), nullptr, nullptr, nullptr);

    pmath->abort();



    m_ProgressiveDither.clear();
    m_starLostCounter = 0;
    m_highRMSCounter = 0;

    m_DitherOrigin = QVector3D(0, 0, 0);

    pmath->suspend(false);
    state = GUIDE_IDLE;
    qCDebug(KSTARS_EKOS_GUIDE) << "Guiding aborted.";

    return true;
}

bool InternalGuider::suspend()
{
    disableDitherSettleTimer();
    guideLog.pauseInfo();
    state = GUIDE_SUSPENDED;

    resetDarkGuiding();
    Q_EMIT newStatus(state);

    pmath->suspend(true);
    Q_EMIT guideInfo("");

    return true;
}

void InternalGuider::startDarkGuiding()
{
    bool gpgReady = Options::gPGDarkGuiding();
    bool aiReady = (Options::aIDarkGuiding() && Options::rAGuidePulseAlgorithm() == Ekos::OpsGuide::AI_ALGORITHM);

    if (gpgReady || aiReady)
    {
        connect(m_darkGuideTimer.get(), &QTimer::timeout, this, &InternalGuider::darkGuide, Qt::UniqueConnection);

        // Start the two dark guide timers. The capture timer is started automatically by a signal.
        m_darkGuideTimer->start();

        qCDebug(KSTARS_EKOS_GUIDE) << "Starting dark guiding.";
    }
}

bool InternalGuider::resume()
{
    qCDebug(KSTARS_EKOS_GUIDE) << "Resuming...";
    Q_EMIT guideInfo("");
    guideLog.resumeInfo();
    state = GUIDE_GUIDING;
    Q_EMIT newStatus(state);

    pmath->suspend(false);

    startDarkGuiding();

    setExposureTime();

    Q_EMIT frameCaptureRequested();

    return true;
}

bool InternalGuider::ditherXY(double x, double y)
{
    m_ProgressiveDither.clear();
    m_DitherRetries = 0;
    double cur_x, cur_y;
    pmath->getTargetPosition(&cur_x, &cur_y);

    // Find out how many "jumps" we need to perform in order to get to target.
    // The current limit is now 1/4 of the box size to make sure the star stays within detection
    // threshold inside the window.
    double oneJump = (guideBoxSize / 4.0);
    double targetX = cur_x, targetY = cur_y;
    int xSign = (x >= cur_x) ? 1 : -1;
    int ySign = (y >= cur_y) ? 1 : -1;

    do
    {
        if (std::abs(targetX - x) > oneJump)
            targetX += oneJump * xSign;
        else if (std::abs(targetX - x) < oneJump)
            targetX = x;

        if (std::abs(targetY - y) > oneJump)
            targetY += oneJump * ySign;
        else if (std::abs(targetY - y) < oneJump)
            targetY = y;

        m_ProgressiveDither.enqueue(GuiderUtils::Vector(targetX, targetY, -1));

    }
    while (targetX != x || targetY != y);

    m_DitherTargetPosition = m_ProgressiveDither.dequeue();
    pmath->setTargetPosition(m_DitherTargetPosition.x, m_DitherTargetPosition.y);
    guideLog.ditherInfo(x, y, m_DitherTargetPosition.x, m_DitherTargetPosition.y);

    state = GUIDE_MANUAL_DITHERING;
    Q_EMIT newStatus(state);

    processGuiding();

    return true;
}

bool InternalGuider::dither(double pixels)
{
    if (Options::ditherWithOnePulse() )
        return onePulseDither(pixels);

    double ret_x, ret_y;
    pmath->getTargetPosition(&ret_x, &ret_y);

    // Just calling getStarScreenPosition() will get the position at the last time the guide star
    // was found, which is likely before the most recent guide pulse.
    // Instead we call findLocalStarPosition() which does the analysis from the image.
    // Unfortunately, processGuiding() will repeat that computation.
    // We currently don't cache it.
    GuiderUtils::Vector star_position = pmath->findLocalStarPosition(m_ImageData, m_GuideFrame, false);
    if (pmath->isStarLost() || (star_position.x == -1) || (star_position.y == -1))
    {
        // If the star position is lost, just lose this iteration.
        // If it happens too many time, abort.
        if (++m_starLostCounter > MAX_LOST_STAR_THRESHOLD)
        {
            qCDebug(KSTARS_EKOS_GUIDE) << "Too many consecutive lost stars." << m_starLostCounter << "Aborting dither.";
            return abortDither();
        }
        qCDebug(KSTARS_EKOS_GUIDE) << "Dither lost star. Trying again.";
        Q_EMIT frameCaptureRequested();
        return true;
    }
    else
        m_starLostCounter = 0;

    if (state != GUIDE_DITHERING)
    {
        m_DitherRetries = 0;

        double angle  = m_randomAngle(m_generator) * dms::DegToRad;
        double diff_x = pixels * cos(angle);
        double diff_y = pixels * sin(angle);

        if (m_DitherOrigin.x() == 0 && m_DitherOrigin.y() == 0)
        {
            m_DitherOrigin = QVector3D(ret_x, ret_y, 0);
        }
        double totalXOffset = ret_x - m_DitherOrigin.x();
        double totalYOffset = ret_y - m_DitherOrigin.y();

        // If we've dithered too far, and diff_x or diff_y is pushing us even further away, then change its direction.
        // Note: it is possible that we've dithered too far, but diff_x/y is pointing in the right direction.
        // Don't change it in that 2nd case.
        if (((diff_x + totalXOffset > MAX_DITHER_TRAVEL) && (diff_x > 0)) ||
                ((diff_x + totalXOffset < -MAX_DITHER_TRAVEL) && (diff_x < 0)))
        {
            qCDebug(KSTARS_EKOS_GUIDE)
                    << QString("Dithering target off by too much in X (std::abs(%1 + %2) > %3), adjust diff_x from %4 to %5")
                    .arg(diff_x).arg(totalXOffset).arg(MAX_DITHER_TRAVEL).arg(diff_x).arg(diff_x * -1.5);
            diff_x *= -1.5;
        }
        if (((diff_y + totalYOffset > MAX_DITHER_TRAVEL) && (diff_y > 0)) ||
                ((diff_y + totalYOffset < -MAX_DITHER_TRAVEL) && (diff_y < 0)))
        {
            qCDebug(KSTARS_EKOS_GUIDE)
                    << QString("Dithering target off by too much in Y (std::abs(%1 + %2) > %3), adjust diff_y from %4 to %5")
                    .arg(diff_y).arg(totalYOffset).arg(MAX_DITHER_TRAVEL).arg(diff_y).arg(diff_y * -1.5);
            diff_y *= -1.5;
        }

        m_DitherTargetPosition = GuiderUtils::Vector(ret_x, ret_y, 0) + GuiderUtils::Vector(diff_x, diff_y, 0);

        qCDebug(KSTARS_EKOS_GUIDE)
                << QString("Dithering by %1 pixels. Target:  %2,%3 Current: %4,%5 Move: %6,%7 Wander: %8,%9")
                .arg(pixels, 3, 'f', 1)
                .arg(m_DitherTargetPosition.x, 5, 'f', 1).arg(m_DitherTargetPosition.y, 5, 'f', 1)
                .arg(ret_x, 5, 'f', 1).arg(ret_y, 5, 'f', 1)
                .arg(diff_x, 4, 'f', 1).arg(diff_y, 4, 'f', 1)
                .arg(totalXOffset + diff_x, 5, 'f', 1).arg(totalYOffset + diff_y, 5, 'f', 1);
        guideLog.ditherInfo(diff_x, diff_y, m_DitherTargetPosition.x, m_DitherTargetPosition.y);

        pmath->setTargetPosition(m_DitherTargetPosition.x, m_DitherTargetPosition.y);

        if (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM)
            // This is the offset in image coordinates, but needs to be converted to RA.
            pmath->getGPG().startDithering(diff_x, diff_y, pmath->getCalibration());

        state = GUIDE_DITHERING;
        Q_EMIT newStatus(state);

        processGuiding();

        return true;
    }

    // These will be the RA & DEC drifts of the current star position from the reticle position in pixels.
    double driftRA, driftDEC;
    pmath->getCalibration().computeDrift(
        star_position,
        GuiderUtils::Vector(m_DitherTargetPosition.x, m_DitherTargetPosition.y, 0),
        &driftRA, &driftDEC);

    double pixelOffsetX = m_DitherTargetPosition.x - star_position.x;
    double pixelOffsetY = m_DitherTargetPosition.y - star_position.y;

    qCDebug(KSTARS_EKOS_GUIDE)
            << QString("Dithering in progress.   Current: %1,%2 Target:  %3,%4 Diff: %5,%6 Wander: %8,%9")
            .arg(star_position.x, 5, 'f', 1).arg(star_position.y, 5, 'f', 1)
            .arg(m_DitherTargetPosition.x, 5, 'f', 1).arg(m_DitherTargetPosition.y, 5, 'f', 1)
            .arg(pixelOffsetX, 4, 'f', 1).arg(pixelOffsetY, 4, 'f', 1)
            .arg(star_position.x - m_DitherOrigin.x(), 5, 'f', 1)
            .arg(star_position.y - m_DitherOrigin.y(), 5, 'f', 1);

    if (Options::ditherWithOnePulse() || (std::abs(driftRA) < 1 && std::abs(driftDEC) < 1))
    {
        pmath->setTargetPosition(star_position.x, star_position.y);

        // In one-pulse dithering we want the target to be wherever we end up
        // after the pulse. So, the first guide frame should not send any pulses
        // and should reset the reticle to the position it finds.
        if (Options::ditherWithOnePulse())
            m_isFirstFrame = true;

        qCDebug(KSTARS_EKOS_GUIDE) << "Dither complete.";

        if (Options::ditherSettle() > 0)
        {
            state = GUIDE_DITHERING_SETTLE;
            guideLog.settleStartedInfo();
            Q_EMIT newStatus(state);
        }

        if (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM)

            pmath->getGPG().ditheringSettled(true);

        startDitherSettleTimer(Options::ditherSettle() * 1000);
    }
    else
    {
        if (++m_DitherRetries > Options::ditherMaxIterations())
            return abortDither();

        processGuiding();
    }

    return true;
}
bool InternalGuider::onePulseDither(double pixels)
{
    qCDebug(KSTARS_EKOS_GUIDE) << "OnePulseDither(" << "pixels" << ")";

    // Cancel any current guide exposures.
    Q_EMIT abortExposure();

    double ret_x, ret_y;
    pmath->getTargetPosition(&ret_x, &ret_y);

    double angle  = m_randomAngle(m_generator) * dms::DegToRad;
    double diff_x = pixels * cos(angle);
    double diff_y = pixels * sin(angle);

    qCDebug(KSTARS_EKOS_GUIDE) << QString("OPD:  orig angle %1 dX %2 dy %3")
                               .arg(angle, 0, 'f', 0).arg(diff_x, 0, 'f', 1).arg(diff_y, 0, 'f', 1);

    if (m_DitherOrigin.x() == 0 && m_DitherOrigin.y() == 0)
    {
        m_DitherOrigin = QVector3D(ret_x, ret_y, 0);
    }
    double totalXOffset = ret_x - m_DitherOrigin.x();
    double totalYOffset = ret_y - m_DitherOrigin.y();

    // If we've dithered too far, and diff_x or diff_y is pushing us even further away, then change its direction.
    // Note: it is possible that we've dithered too far, but diff_x/y is pointing in the right direction.
    // Don't change it in that 2nd case.
    if (((diff_x + totalXOffset > MAX_DITHER_TRAVEL) && (diff_x > 0)) ||
            ((diff_x + totalXOffset < -MAX_DITHER_TRAVEL) && (diff_x < 0)))
    {
        qCDebug(KSTARS_EKOS_GUIDE)
                << QString("OPD: Dithering target off by too much in X (std::abs(%1 + %2) > %3), adjust diff_x from %4 to %5")
                .arg(diff_x).arg(totalXOffset).arg(MAX_DITHER_TRAVEL).arg(diff_x).arg(diff_x * -1.5);
        diff_x *= -1.5;
    }
    if (((diff_y + totalYOffset > MAX_DITHER_TRAVEL) && (diff_y > 0)) ||
            ((diff_y + totalYOffset < -MAX_DITHER_TRAVEL) && (diff_y < 0)))
    {
        qCDebug(KSTARS_EKOS_GUIDE)
                << QString("OPD: Dithering target off by too much in Y (std::abs(%1 + %2) > %3), adjust diff_y from %4 to %5")
                .arg(diff_y).arg(totalYOffset).arg(MAX_DITHER_TRAVEL).arg(diff_y).arg(diff_y * -1.5);
        diff_y *= -1.5;
    }

    m_DitherTargetPosition = GuiderUtils::Vector(ret_x, ret_y, 0) + GuiderUtils::Vector(diff_x, diff_y, 0);
    qCDebug(KSTARS_EKOS_GUIDE) << QString("OPD: ret %1 %2 + %3 %4 --> target %5 %6 (for offset %7 %8)")
                               .arg(ret_x, 5, 'f', 1).arg(ret_y, 5, 'f', 1)
                               .arg(diff_x, 3, 'f', 1).arg(diff_y, 3, 'f', 1)
                               .arg(m_DitherTargetPosition.x, 5, 'f', 1).arg(m_DitherTargetPosition.y, 5, 'f', 1)
                               .arg(totalXOffset + diff_x, 3, 'f', 1).arg(totalYOffset + diff_y, 3, 'f', 1);

    guideLog.ditherInfo(diff_x, diff_y, m_DitherTargetPosition.x, m_DitherTargetPosition.y);

    // We set the target position here, but then we also set m_isFirstFrame, so this is probably meaningless
    pmath->setTargetPosition(m_DitherTargetPosition.x, m_DitherTargetPosition.y);

    if (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM)
        // This is the offset in image coordinates, but needs to be converted to RA.
        pmath->getGPG().startDithering(diff_x, diff_y, pmath->getCalibration());

    state = GUIDE_DITHERING;
    Q_EMIT newStatus(state);

    const GuiderUtils::Vector xyMove(diff_x, diff_y, 0);
    const GuiderUtils::Vector raDecMove = pmath->getCalibration().rotateToRaDec(xyMove);
    double raPulse = std::abs(raDecMove.x * pmath->getCalibration().raPulseMillisecondsPerArcsecond());
    double decPulse = std::abs(raDecMove.y * pmath->getCalibration().decPulseMillisecondsPerArcsecond());
    auto raDir = raDecMove.x > 0 ? RA_INC_DIR : RA_DEC_DIR;
    auto decDir = raDecMove.y < 0 ? DEC_DEC_DIR : DEC_INC_DIR;

    m_isFirstFrame = true;

    // Send pulse if we have one active direction at least.
    QString raDirString = raDir == RA_DEC_DIR ? "RA_DEC" : "RA_INC";
    QString decDirString = decDir == DEC_INC_DIR ? "DEC_INC" : "DEC_DEC";

    qCDebug(KSTARS_EKOS_GUIDE) << QString("OPD: xy move %1 %2 --> raDec move %3 %4 pulses: %5 %6, %7 %8")
                               .arg(xyMove.x, 3, 'f', 1).arg(xyMove.y, 3, 'f', 1)
                               .arg(raDecMove.x, 3, 'f', 1).arg(raDecMove.y, 3, 'f', 1)
                               .arg(raPulse, 0, 'f', 0).arg(raDirString)
                               .arg(decPulse, 0, 'f', 0).arg(decDirString);

    // Don't capture because the single shot timer below will trigger a capture.
    Q_EMIT newMultiPulse(raDir, raPulse, decDir, decPulse, DontCaptureAfterPulses);

    double totalMSecs = 1000.0 * Options::ditherSettle() + std::max(raPulse, decPulse) + 100;

    state = GUIDE_DITHERING_SETTLE;
    guideLog.settleStartedInfo();
    Q_EMIT newStatus(state);

    if (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM)
        pmath->getGPG().ditheringSettled(true);

    startDitherSettleTimer(totalMSecs);
    return true;
}

bool InternalGuider::abortDither()
{
    if (Options::ditherFailAbortsAutoGuide())
    {
        // Only a dither failure that stops guiding is a failure; one that continues guiding reports nothing
        setFailReason(Ekos::GuideFailReason::DitherFailed);
        Q_EMIT newStatus(Ekos::GUIDE_DITHERING_ERROR);
        abort();
        return false;
    }
    else
    {
        Q_EMIT newLog(i18n("Warning: Dithering failed. Autoguiding shall continue as set in the options in case "
                           "of dither failure."));

        if (Options::ditherSettle() > 0)
        {
            state = GUIDE_DITHERING_SETTLE;
            guideLog.settleStartedInfo();
            Q_EMIT newStatus(state);
        }

        if (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM)
            pmath->getGPG().ditheringSettled(false);

        startDitherSettleTimer(Options::ditherSettle() * 1000);
        return true;
    }
}

bool InternalGuider::processManualDithering()
{
    double cur_x, cur_y;
    pmath->getTargetPosition(&cur_x, &cur_y);
    pmath->getStarScreenPosition(&cur_x, &cur_y);

    // These will be the RA & DEC drifts of the current star position from the reticle position in pixels.
    double driftRA, driftDEC;
    pmath->getCalibration().computeDrift(
        GuiderUtils::Vector(cur_x, cur_y, 0),
        GuiderUtils::Vector(m_DitherTargetPosition.x, m_DitherTargetPosition.y, 0),
        &driftRA, &driftDEC);

    qCDebug(KSTARS_EKOS_GUIDE) << "Manual Dithering in progress. Diff star X:" << driftRA << "Y:" << driftDEC;

    if (std::abs(driftRA) < guideBoxSize / 5.0 && std::abs(driftDEC) < guideBoxSize / 5.0)
    {
        if (m_ProgressiveDither.empty() == false)
        {
            m_DitherTargetPosition = m_ProgressiveDither.dequeue();
            pmath->setTargetPosition(m_DitherTargetPosition.x, m_DitherTargetPosition.y);
            qCDebug(KSTARS_EKOS_GUIDE) << "Next Dither Jump X:" << m_DitherTargetPosition.x << "Jump Y:" << m_DitherTargetPosition.y;
            m_DitherRetries = 0;

            processGuiding();

            return true;
        }

        if (std::abs(driftRA) < 1 && std::abs(driftDEC) < 1)
        {
            pmath->setTargetPosition(cur_x, cur_y);
            qCDebug(KSTARS_EKOS_GUIDE) << "Manual Dither complete.";

            if (Options::ditherSettle() > 0)
            {
                state = GUIDE_DITHERING_SETTLE;
                guideLog.settleStartedInfo();
                Q_EMIT newStatus(state);
            }

            startDitherSettleTimer(Options::ditherSettle() * 1000);
        }
        else
        {
            processGuiding();
        }
    }
    else
    {
        if (++m_DitherRetries > Options::ditherMaxIterations())
        {
            Q_EMIT newLog(i18n("Warning: Manual Dithering failed."));

            if (Options::ditherSettle() > 0)
            {
                state = GUIDE_DITHERING_SETTLE;
                guideLog.settleStartedInfo();
                Q_EMIT newStatus(state);
            }

            startDitherSettleTimer(Options::ditherSettle() * 1000);
            return true;
        }

        processGuiding();
    }

    return true;
}

void InternalGuider::startDitherSettleTimer(int ms)
{
    m_ditherSettleTimer->setSingleShot(true);
    connect(m_ditherSettleTimer.get(), &QTimer::timeout, this, &InternalGuider::setDitherSettled, Qt::UniqueConnection);
    m_ditherSettleTimer->start(ms);
}

void InternalGuider::disableDitherSettleTimer()
{
    disconnect(m_ditherSettleTimer.get());
    m_ditherSettleTimer->stop();
}

void InternalGuider::setDitherSettled()
{
    disableDitherSettleTimer();

    // Shouldn't be in these states, but just in case...
    if (state != GUIDE_IDLE && state != GUIDE_ABORTED && state != GUIDE_SUSPENDED)
    {
        guideLog.settleCompletedInfo();
        Q_EMIT newStatus(Ekos::GUIDE_DITHERING_SUCCESS);

        // Back to guiding
        state = GUIDE_GUIDING;
    }
}

// (*) [reverseDecOnPierChange] describes a feature of the mount. If after a flip
// the mount returns a reversed DEC direction (for coordinate and pulse) the option
// has to be set to true and there is no DecSwap needed (i.e. DecSwap remains false).
// Otherwise internalguider must reverse DEC direction and the option has to be set
// to false which in turn reverts the DecSwap of the calibration in case the current pierside differs
// from the one used for calibration.
// Doing it this way makes the option consistent with other programs the user may be familiar with (PHD2).

bool InternalGuider::calibrate()
{
    bool ccdInfo = true, scopeInfo = true;
    QString errMsg;

    if (subW == 0 || subH == 0)
    {
        errMsg  = "CCD";
        ccdInfo = false;
    }

    if (mountAperture == 0.0 || mountFocalLength == 0.0)
    {
        scopeInfo = false;
        if (ccdInfo == false)
            errMsg += " & Telescope";
        else
            errMsg += "Telescope";
    }

    if (ccdInfo == false || scopeInfo == false)
    {
        KSNotification::error(i18n("%1 info are missing. Please set the values in INDI Control Panel.", errMsg),
                              i18n("Missing Information"));
        return false;
    }

    if (state != GUIDE_CALIBRATING)
    {
        pmath->getTargetPosition(&calibrationStartX, &calibrationStartY);
        calibrationProcess.reset(
            new CalibrationProcess(calibrationStartX, calibrationStartY,
                                   !Options::twoAxisEnabled()));
        state = GUIDE_CALIBRATING;
        m_calibrationStarLostCounter = 0;
        Q_EMIT newStatus(GUIDE_CALIBRATING);
    }

    if (calibrationProcess->inProgress())
    {
        iterateCalibration();
        return true;
    }

    if (restoreCalibration())
    {
        calibrationProcess.reset();
        Q_EMIT newStatus(Ekos::GUIDE_CALIBRATION_SUCCESS);
        KSNotification::event(QLatin1String("CalibrationRestored"),
                              i18n("Guiding calibration restored"), KSNotification::Guide);
        reset();
        return true;
    }

    // Initialize the calibration parameters.
    // CCD pixel values comes in in microns and we want mm.
    pmath->getMutableCalibration()->setParameters(
        ccdPixelSizeX / 1000.0, ccdPixelSizeY / 1000.0, mountFocalLength,
        subBinX, subBinY, pierSide, mountRA, mountDEC);
    pmath->getMutableCalibration()->setCamera(m_GuideCameraName, m_GuideChipWidth, m_GuideChipHeight);

    calibrationProcess->useCalibration(pmath->getMutableCalibration());

    m_GuideFrame->disconnect(this);

    // Must reset dec swap before we run any calibration procedure!
    Q_EMIT DESwapChanged(false);
    pmath->setLostStar(false);

    if (Options::saveGuideLog())
        guideLog.enable();
    GuideLog::GuideInfo info;
    fillGuideInfo(&info);
    guideLog.startCalibration(info);

    calibrationProcess->startup();
    calibrationProcess->setGuideLog(&guideLog);
    iterateCalibration();

    return true;
}

void InternalGuider::iterateCalibration()
{
    if (calibrationProcess->inProgress())
    {
        auto const timeStep = calculateGPGTimeStep();
        pmath->performProcessing(GUIDE_CALIBRATING, m_ImageData, m_GuideFrame, timeStep);

        QString info = "";
        if (pmath->usingSEPMultiStar())
        {
            auto gs = pmath->getGuideStars();
            info = QString("%1 stars, %2/%3 refs")
                   .arg(gs.getNumStarsDetected())
                   .arg(gs.getNumReferencesFound())
                   .arg(gs.getNumReferences());
        }
        Q_EMIT guideInfo(info);

        if (pmath->isStarLost())
        {
            // A single lost-star frame used to abort calibration unconditionally, discarding
            // every step already completed (West/East/North could all be done and South
            // would still throw all of it away on one bad frame). Tolerate the same number
            // of consecutive misses guiding/dithering already do before giving up, since a
            // transient blip (seeing, a passing cloud) is common and calibration itself
            // takes long enough that restarting it from scratch each time is expensive.
            if (++m_calibrationStarLostCounter > MAX_LOST_STAR_THRESHOLD)
            {
                qCDebug(KSTARS_EKOS_GUIDE) << "Too many consecutive lost stars during calibration."
                                           << m_calibrationStarLostCounter << "Aborting.";
                setFailReason(Ekos::GuideFailReason::CalibrationStarLost);
                Q_EMIT newLog(i18n("Lost track of the guide star. "
                                   "Try increasing binning, square size or reducing pulse duration."));
                Q_EMIT newStatus(Ekos::GUIDE_CALIBRATION_ERROR);
                Q_EMIT calibrationUpdate(GuideInterface::CALIBRATION_MESSAGE_ONLY,
                                         i18n("Guide Star lost."));
                reset();
                return;
            }
            qCDebug(KSTARS_EKOS_GUIDE) << "Calibration lost star, try" << m_calibrationStarLostCounter
                                       << "of" << static_cast<int>(MAX_LOST_STAR_THRESHOLD) << "; waiting for next frame.";
            return;
        }
        m_calibrationStarLostCounter = 0;
    }
    double starX, starY;
    pmath->getStarScreenPosition(&starX, &starY);
    calibrationProcess->iterate(starX, starY);

    auto status = calibrationProcess->getStatus();
    // Guide reads why it failed when the error state arrives
    if (status == GUIDE_CALIBRATION_ERROR)
    {
        FailInfo info;
        info.reason = calibrationProcess->getFailReason();
        info.pulse = calibrationProcess->getFailPulse();
        info.drift = calibrationProcess->getFailDrift();
        setFailInfo(info);
    }

    // The log first: a failure reported with the state, e.g. its diagnosis, then follows the reason in the log
    QString logStatus = calibrationProcess->getLogStatus();
    if (logStatus.length())
        Q_EMIT newLog(logStatus);

    if (status != GUIDE_CALIBRATING)
        Q_EMIT newStatus(status);

    QString updateMessage;
    double x, y;
    GuideInterface::CalibrationUpdateType type;
    calibrationProcess->getCalibrationUpdate(&type, &updateMessage, &x, &y);
    if (updateMessage.length())
        Q_EMIT calibrationUpdate(type, updateMessage, x, y);

    GuideDirection pulseDirection;
    int pulseMsecs;
    calibrationProcess->getPulse(&pulseDirection, &pulseMsecs);
    if (pulseDirection != NO_DIR)
    {
        // In streaming mode frames arrive continuously — don't trigger an extra capture after
        // the pulse. In single-capture mode the pulse timer must request the next frame.
        const auto captureMode = m_StreamingMode ? DontCaptureAfterPulses : StartCaptureAfterPulses;
        Q_EMIT newSinglePulse(pulseDirection, pulseMsecs, captureMode);
    }

    if (status == GUIDE_CALIBRATION_ERROR)
    {
        KSNotification::event(QLatin1String("CalibrationFailed"), i18n("Guiding calibration failed"),
                              KSNotification::Guide, KSNotification::Alert);
        reset();
    }
    else if (status == GUIDE_CALIBRATION_SUCCESS)
    {
        KSNotification::event(QLatin1String("CalibrationSuccessful"),
                              i18n("Guiding calibration completed successfully"), KSNotification::Guide);
        Q_EMIT DESwapChanged(pmath->getCalibration().declinationSwapEnabled());
        pmath->setTargetPosition(calibrationStartX, calibrationStartY);
        reset();
    }
}

void InternalGuider::setGuideView(const QSharedPointer<GuideView> &guideView)
{
    m_GuideFrame = guideView;
}

void InternalGuider::setImageData(const QSharedPointer<FITSData> &data)
{
    m_ImageData = data;
    if (Options::saveGuideImages())
    {
        QDateTime now(QDateTime::currentDateTime());
        QString path = QDir(KSPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("guide/" +
                       now.toString("yyyy-MM-dd"));
        QDir dir;
        dir.mkpath(path);
        // IS8601 contains colons but they are illegal under Windows OS, so replacing them with '-'
        // The timestamp is no longer ISO8601 but it should solve interoperality issues between different OS hosts
        QString name     = "guide_frame_" + now.toString("HH-mm-ss") + ".fits";
        QString filename = path + QStringLiteral("/") + name;
        m_ImageData->saveImage(filename);
    }
}

void InternalGuider::reset()
{
    qCDebug(KSTARS_EKOS_GUIDE) << "Resetting internal guider...";
    state = GUIDE_IDLE;

    resetDarkGuiding();

    connect(m_GuideFrame.get(), &FITSView::trackingStarSelected, this, &InternalGuider::trackingStarSelected,
            Qt::UniqueConnection);
    calibrationProcess.reset();
}

bool InternalGuider::clearCalibration()
{
    Options::setSerializedCalibration("");
    pmath->getMutableCalibration()->reset();
    return true;
}

bool InternalGuider::restoreCalibration()
{
    if (Options::reuseGuideCalibration() == false)
        return false;

    const Calibration::Optics current = currentOptics();
    QString mismatch;
    bool success = pmath->getMutableCalibration()->restore(
                       pierSide, Options::reverseDecOnPierSideChange(),
                       subBinX, subBinY, &mountDEC, &current, &mismatch);
    if (success)
    {
        // A calibration saved before the camera was recorded matched by pixel size and focal length.
        // Take the current camera as its camera, so a later change of camera or size is noticed.
        if (pmath->getCalibration().optics().camera.isEmpty())
            pmath->getMutableCalibration()->setCamera(m_GuideCameraName, m_GuideChipWidth, m_GuideChipHeight);
        Q_EMIT DESwapChanged(pmath->getCalibration().declinationSwapEnabled());
    }
    else if (!mismatch.isEmpty())
        Q_EMIT newLog(i18n("The saved guide calibration was made with other optics (%1). Calibrating again.", mismatch));
    return success;
}

QString InternalGuider::calibrationOpticsMismatch() const
{
    return pmath->getCalibration().opticsMismatch(currentOptics());
}

QString InternalGuider::savedCalibrationOpticsMismatch() const
{
    if (Options::reuseGuideCalibration() == false || Options::serializedCalibration().isEmpty())
        return QString();
    return Calibration::savedOpticsMismatch(Options::serializedCalibration(), currentOptics());
}

void InternalGuider::setGuideCamera(const QString &name, int chipWidth, int chipHeight)
{
    m_GuideCameraName = name;
    m_GuideChipWidth  = chipWidth;
    m_GuideChipHeight = chipHeight;
}

Calibration::Optics InternalGuider::currentOptics() const
{
    Calibration::Optics optics;
    optics.camera        = m_GuideCameraName;
    optics.chipWidth     = m_GuideChipWidth;
    optics.chipHeight    = m_GuideChipHeight;
    // CCD pixel values come in microns, the calibration keeps mm
    optics.pixelWidthMm  = ccdPixelSizeX / 1000.0;
    optics.pixelHeightMm = ccdPixelSizeY / 1000.0;
    optics.focalLengthMm = mountFocalLength;
    return optics;
}

void InternalGuider::setStarPosition(QVector3D &starCenter)
{
    pmath->setTargetPosition(starCenter.x(), starCenter.y());
}

void InternalGuider::trackingStarSelected(int x, int y)
{
    Q_UNUSED(x);
    Q_UNUSED(y);
    /*

      Not sure what's going on here--manual star selection for calibration?
      Don't really see how the logic works.

    if (calibrationStage == CAL_IDLE)
        return;

    pmath->setTargetPosition(x, y);

    calibrationStage = CAL_START;
    */
}

void InternalGuider::setDECSwap(bool enable)
{
    pmath->getMutableCalibration()->setDeclinationSwapEnabled(enable);
}

void InternalGuider::setMountCoords(const SkyPoint &position, ISD::Mount::PierSide side)
{
    GuideInterface::setMountCoords(position, side);

    if (!pmath)
        return;

    // The AI feed-forward physics model needs altitude (refraction), declination and site latitude
    // (parallactic angle) and the pier side (to reset its state across a meridian flip). Sourcing them
    // here rather than from FITS header keywords means they are available for every guide frame -- the
    // header values only exist when the camera driver snoops the mount -- and that they match the
    // values OpsAIGuide recorded during data collection.
    cgmath::MountState state;
    state.altitude_deg    = mountAltitude.Degrees();
    state.azimuth_deg     = mountAzimuth.Degrees();
    state.declination_deg = mountDEC.Degrees();
    state.pier_side_east  = (side == ISD::Mount::PIER_EAST);
    if (KStarsData::Instance() && KStarsData::Instance()->geo() && KStarsData::Instance()->geo()->lat())
        state.latitude_deg = KStarsData::Instance()->geo()->lat()->Degrees();
    state.valid = true;

    pmath->setMountState(state);
}

void InternalGuider::setStarDetectionAlgorithm(int index)
{
    if (index == SEP_MULTISTAR && !pmath->usingSEPMultiStar())
        m_isFirstFrame = true;
    pmath->setStarDetectionAlgorithmIndex(index);
}

bool InternalGuider::getReticleParameters(double * x, double * y)
{
    return pmath->getTargetPosition(x, y);
}

bool InternalGuider::setGuiderParams(double ccdPixelSizeX, double ccdPixelSizeY, double mountAperture,
                                     double mountFocalLength)
{
    this->ccdPixelSizeX    = ccdPixelSizeX;
    this->ccdPixelSizeY    = ccdPixelSizeY;
    this->mountAperture    = mountAperture;
    this->mountFocalLength = mountFocalLength;
    return pmath->setGuiderParameters(mountAperture);
}

bool InternalGuider::setFrameParams(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t binX, uint16_t binY)
{
    if (w <= 0 || h <= 0)
        return false;

    subX = x;
    subY = y;
    subW = w;
    subH = h;

    subBinX = binX;
    subBinY = binY;

    pmath->setVideoParameters(w, h, subBinX, subBinY);

    return true;
}

void InternalGuider::emitAxisPulse(const cproc_out_params * out)
{
    double raPulse = out->pulse_length[GUIDE_RA];
    double dePulse = out->pulse_length[GUIDE_DEC];

    //If the pulse was not sent to the mount, it should have 0 value
    if(out->pulse_dir[GUIDE_RA] == NO_DIR)
        raPulse = 0;
    //If the pulse was not sent to the mount, it should have 0 value
    if(out->pulse_dir[GUIDE_DEC] == NO_DIR)
        dePulse = 0;
    //If the pulse was to the east, it should have a negative sign.
    //(Tracking pulse has to be decreased.)
    if(out->pulse_dir[GUIDE_RA] == RA_INC_DIR)
        raPulse = -raPulse;
    //If the pulse was to the south, it should have a negative sign.
    if(out->pulse_dir[GUIDE_DEC] == DEC_DEC_DIR)
        dePulse = -dePulse;

    Q_EMIT newAxisPulse(raPulse, dePulse);
}

bool InternalGuider::processGuiding()
{
    const cproc_out_params *out;

    // On first frame, center the box (reticle) around the star so we do not start with an offset the results in
    // unnecessary guiding pulses.
    bool process = true;
    bool fullFrameSearched = false;

    if (m_isFirstFrame)
    {
        m_isFirstFrame = false;
        if (state == GUIDE_GUIDING)
        {
            GuiderUtils::Vector star_pos = pmath->findLocalStarPosition(m_ImageData, m_GuideFrame, true);
            fullFrameSearched = true;
            if (star_pos.x != -1 && star_pos.y != -1)
                pmath->setTargetPosition(star_pos.x, star_pos.y);
            else
            {
                // We were not able to get started.
                process = false;
                m_isFirstFrame = true;
            }
        }
    }

    if (!process)
    {
        // No guide star to start from, e.g. when guiding was restarted under clouds: there is no correction and no
        // deviation to report. Count the frame as a lost star, so that guiding searches for a star and gives up after
        // the lost star timeout, instead of reporting a deviation of 0 on every frame while Capture exposes unguided.
        m_starLostCounter++;
        if (isPoorGuiding(pmath->getOutputParameters()))
            return true;
        if (!m_StreamingMode)
            Q_EMIT frameCaptureRequested();
        return true;
    }

    if (process)
    {
        auto const timeStep = calculateGPGTimeStep();
        pmath->performProcessing(state, m_ImageData, m_GuideFrame, timeStep, &guideLog);
        // Blue guide star boxes only for frames searched purely locally. This frame was also searched on the
        // full frame above, so keep it green. Repaint now: Guide copies the view when the frame is done.
        if (fullFrameSearched && m_GuideFrame->localSearchUsed())
        {
            m_GuideFrame->setLocalSearchUsed(false);
            m_GuideFrame->updateFrame(true);
        }
        if (pmath->usingSEPMultiStar())
        {
            QString info = "";
            auto gs = pmath->getGuideStars();
            info = QString("%1 stars, %2/%3 refs")
                   .arg(gs.getNumStarsDetected())
                   .arg(gs.getNumReferencesFound())
                   .arg(gs.getNumReferences());

            Q_EMIT guideInfo(info);
        }

        // Restart the dark-guiding timer, so we get the full interval on its 1st timeout.
        if (this->m_darkGuideTimer->isActive())
            this->m_darkGuideTimer->start();
    }

    if (state == GUIDE_SUSPENDED)
    {
        // In streaming mode the next frame is already on its way — no need to request a capture.
        if (!m_StreamingMode && Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM)
            Q_EMIT frameCaptureRequested();
        return true;
    }
    else
    {
        if (pmath->isStarLost())
            m_starLostCounter++;
        else
            m_starLostCounter = 0;
    }

    // do pulse
    out = pmath->getOutputParameters();

    if (isPoorGuiding(out))
        return true;

    // This is an old guide computation that should be ignored.
    // One-pulse-dither sends out its own pulse signal.
    if ((state == GUIDE_DITHERING_SETTLE || state == GUIDE_DITHERING) && Options::ditherWithOnePulse())
        return true;

    bool sendPulses = !pmath->isStarLost();

    // Send pulse if we have one active direction at least.
    // In streaming mode: always use DontCaptureAfterPulses because the next frame arrives automatically.
    // In single-capture mode: use StartCaptureAfterPulses so a new exposure is triggered after the mount settles.
    if (sendPulses && (out->pulse_dir[GUIDE_RA] != NO_DIR || out->pulse_dir[GUIDE_DEC] != NO_DIR))
    {
        const auto captureMode = m_StreamingMode ? DontCaptureAfterPulses : StartCaptureAfterPulses;
        Q_EMIT newMultiPulse(out->pulse_dir[GUIDE_RA], out->pulse_length[GUIDE_RA],
                             out->pulse_dir[GUIDE_DEC], out->pulse_length[GUIDE_DEC], captureMode);
    }
    else if (!m_StreamingMode)
    {
        // In streaming mode there is nothing to request — frames keep coming continuously.
        Q_EMIT frameCaptureRequested();
    }

    if (state == GUIDE_DITHERING || state == GUIDE_MANUAL_DITHERING || state == GUIDE_DITHERING_SETTLE)
        return true;

    // Hy 9/13/21: Check above just looks for GUIDE_DITHERING or GUIDE_MANUAL_DITHERING or GUIDE_DITHERING_SETTLE
    // but not the other dithering possibilities (error, success).
    // Not sure if they should be included above, so conservatively not changing the
    // code, but don't think they should broadcast the newAxisDelta which might
    // interrupt a capture.
    if (state < GUIDE_DITHERING)
        // out->delta[] is saved as STAR drift in the camera sensor coordinate system in
        // gmath->processAxis(). To get these values in the RADEC system they have to be negated.
        // But we want the MOUNT drift (cf. PHD2) and hence the values have to be negated once more! So...
        Q_EMIT newAxisDelta(out->delta[GUIDE_RA], out->delta[GUIDE_DEC]);

    emitAxisPulse(out);
    Q_EMIT newAxisSigma(out->sigma[GUIDE_RA], out->sigma[GUIDE_DEC]);
    if (SEPMultiStarEnabled())
        Q_EMIT newSNR(pmath->getGuideStarSNR());

    return true;
}


// Here we calculate the time until the next time we will be emitting guiding corrections.
std::pair<Seconds, Seconds> InternalGuider::calculateGPGTimeStep()
{
    Seconds timeStep;

    const Seconds guideDelay{(Options::guideDelay())};

    auto const captureInterval = Seconds(m_captureTimer->intervalAsDuration()) + guideDelay;
    auto const darkGuideInterval = Seconds(m_darkGuideTimer->intervalAsDuration());

    bool gpgReady = (Options::gPGDarkGuiding() && isInferencePeriodFinished());
    bool aiReady = (Options::aIDarkGuiding() && Options::rAGuidePulseAlgorithm() == Ekos::OpsGuide::AI_ALGORITHM
                    && pmath->getAIGuider() && pmath->getAIGuider()->isLoaded());

    if (!gpgReady && !aiReady)
    {
        return std::pair<Seconds, Seconds>(captureInterval, captureInterval);
    }
    auto const captureTimeRemaining = Seconds(m_captureTimer->remainingTimeAsDuration()) + guideDelay;
    auto const darkGuideTimeRemaining = Seconds(m_darkGuideTimer->remainingTimeAsDuration());
    // Are both firing at the same time (or at least, both due)?
    if (captureTimeRemaining <= Seconds::zero()
            && darkGuideTimeRemaining <= Seconds::zero())
    {
        timeStep = std::min(captureInterval, darkGuideInterval);
    }
    else if (captureTimeRemaining <= Seconds::zero())
    {
        timeStep = std::min(captureInterval, darkGuideTimeRemaining);
    }
    else if (darkGuideTimeRemaining <= Seconds::zero())
    {
        timeStep = std::min(captureTimeRemaining, darkGuideInterval);
    }
    else
    {
        timeStep = std::min(captureTimeRemaining, darkGuideTimeRemaining);
    }
    return std::pair<Seconds, Seconds>(timeStep, captureInterval);
}



void InternalGuider::darkGuide()
{
    // Only dark guide when guiding--e.g. don't dark guide if dithering.
    if (state != GUIDE_GUIDING)
        return;

    bool gpgReady = (Options::gPGDarkGuiding() && isInferencePeriodFinished());
    bool aiReady = (Options::aIDarkGuiding() && Options::rAGuidePulseAlgorithm() == Ekos::OpsGuide::AI_ALGORITHM
                    && pmath->getAIGuider() && pmath->getAIGuider()->isLoaded());

    if(gpgReady || aiReady)
    {
        const cproc_out_params *out;
        auto const timeStep = calculateGPGTimeStep();
        pmath->performDarkGuiding(state, timeStep);

        out = pmath->getOutputParameters();
        // DarkGuidePulse (not DontCaptureAfterPulses): in streaming this must not arm the frame gate,
        // or each between-frame prediction would drop the next real frame and starve the measurement loop.
        Q_EMIT newSinglePulse(out->pulse_dir[GUIDE_RA], out->pulse_length[GUIDE_RA], DarkGuidePulse);

        emitAxisPulse(out);
    }
}

bool InternalGuider::isPoorGuiding(const cproc_out_params * out)
{
    double delta_rms = std::hypot(out->delta[GUIDE_RA], out->delta[GUIDE_DEC]);
    if (delta_rms > Options::guideMaxDeltaRMS())
        m_highRMSCounter++;
    else
        m_highRMSCounter = 0;

    uint8_t abortStarLostThreshold = (state == GUIDE_DITHERING
                                      || state == GUIDE_MANUAL_DITHERING) ? MAX_LOST_STAR_THRESHOLD * 3 : MAX_LOST_STAR_THRESHOLD;
    uint8_t abortRMSThreshold = (state == GUIDE_DITHERING
                                 || state == GUIDE_MANUAL_DITHERING) ? MAX_RMS_THRESHOLD * 3 : MAX_RMS_THRESHOLD;
    if (m_starLostCounter > abortStarLostThreshold || m_highRMSCounter > abortRMSThreshold)
    {
        qCDebug(KSTARS_EKOS_GUIDE) << "m_starLostCounter" << m_starLostCounter
                                   << "m_highRMSCounter" << m_highRMSCounter
                                   << "delta_rms" << delta_rms;

        if (m_starLostCounter > abortStarLostThreshold)
            Q_EMIT newLog(i18n("Lost track of the guide star. Searching for guide stars..."));
        else
            Q_EMIT newLog(i18n("Delta RMS threshold value exceeded. Searching for guide stars..."));

        reacquireTimer.start();
        rememberState = state;
        state = GUIDE_REACQUIRE;
        Q_EMIT newStatus(state);
        return true;
    }
    return false;
}
bool InternalGuider::selectAutoStarSEPMultistar()
{
    m_GuideFrame->updateFrame();
    m_DitherOrigin = QVector3D(0, 0, 0);
    QVector3D newStarCenter = pmath->selectGuideStar(m_ImageData);
    if (newStarCenter.x() >= 0)
    {
        Q_EMIT newStarPosition(newStarCenter, true);
        return true;
    }
    return false;
}

bool InternalGuider::SEPMultiStarEnabled()
{
    return Options::guideAlgorithm() == SEP_MULTISTAR;
}

void InternalGuider::setMultiStarLocalSearch(bool enable)
{
    pmath->setMultiStarLocalSearch(enable);
    // Switched off (Subframe unchecked, other algorithm or guider): green guide star boxes right away.
    if (!enable && m_GuideFrame)
        m_GuideFrame->setLocalSearchUsed(false);
}

bool InternalGuider::selectAutoStar()
{
    m_DitherOrigin = QVector3D(0, 0, 0);
    if (Options::guideAlgorithm() == SEP_MULTISTAR)
        return selectAutoStarSEPMultistar();

    bool useNativeDetection = false;

    QList<Edge *> starCenters;

    if (Options::guideAlgorithm() != SEP_THRESHOLD)
        starCenters = GuideAlgorithms::detectStars(m_ImageData, m_GuideFrame->getTrackingBox());

    if (starCenters.empty())
    {
        QVariantMap settings;
        settings["maxStarsCount"] = 50;
        settings["optionsProfileIndex"] = Options::guideOptionsProfile();
        settings["optionsProfileGroup"] = static_cast<int>(Ekos::GuideProfiles);
        m_ImageData->setSourceExtractorSettings(settings);

        if (Options::guideAlgorithm() == SEP_THRESHOLD)
            m_ImageData->findStars(ALGORITHM_SEP).waitForFinished();
        else
            m_ImageData->findStars().waitForFinished();

        starCenters = m_ImageData->getStarCenters();
        if (starCenters.empty())
            return false;

        useNativeDetection = true;
        // For SEP, prefer flux total
        if (Options::guideAlgorithm() == SEP_THRESHOLD)
            std::sort(starCenters.begin(), starCenters.end(), [](const Edge * a, const Edge * b)
        {
            return a->val > b->val;
        });
        else
            std::sort(starCenters.begin(), starCenters.end(), [](const Edge * a, const Edge * b)
        {
            return a->width > b->width;
        });

        m_GuideFrame->setStarsEnabled(true);
        m_GuideFrame->updateFrame();
    }

    int maxX = m_ImageData->width();
    int maxY = m_ImageData->height();

    int scores[MAX_GUIDE_STARS];

    int maxIndex = MAX_GUIDE_STARS < starCenters.count() ? MAX_GUIDE_STARS : starCenters.count();

    for (int i = 0; i < maxIndex; i++)
    {
        int score = 100;

        Edge *center = starCenters.at(i);

        if (useNativeDetection)
        {
            // Severely reject stars close to edges
            if (center->x < (center->width * 5) || center->y < (center->width * 5) ||
                    center->x > (maxX - center->width * 5) || center->y > (maxY - center->width * 5))
                score -= 1000;

            // Reject stars bigger than square
            if (center->width > float(guideBoxSize) / subBinX)
                score -= 1000;
            else
            {
                if (Options::guideAlgorithm() == SEP_THRESHOLD)
                    score += sqrt(center->val);
                else
                    // Moderately favor brighter stars
                    score += center->width * center->width;
            }

            // Moderately reject stars close to other stars
            for (auto edge : starCenters)
            {
                if (edge == center)
                    continue;

                if (std::abs(center->x - edge->x) < center->width * 2 && std::abs(center->y - edge->y) < center->width * 2)
                {
                    score -= 15;
                    break;
                }
            }
        }
        else
        {
            score = center->val;
        }

        scores[i] = score;
    }

    int maxScore      = -1;
    int maxScoreIndex = -1;
    for (int i = 0; i < maxIndex; i++)
    {
        if (scores[i] > maxScore)
        {
            maxScore      = scores[i];
            maxScoreIndex = i;
        }
    }

    if (maxScoreIndex < 0)
    {
        qCDebug(KSTARS_EKOS_GUIDE) << "No suitable star detected.";
        return false;
    }

    QVector3D newStarCenter(starCenters[maxScoreIndex]->x, starCenters[maxScoreIndex]->y, 0);

    if (useNativeDetection == false)
        qDeleteAll(starCenters);

    Q_EMIT newStarPosition(newStarCenter, true);

    return true;
}

bool InternalGuider::reacquire()
{
    bool rc = selectAutoStar();
    if (rc)
    {
        m_highRMSCounter = m_starLostCounter = 0;
        m_isFirstFrame = true;
        pmath->reset();
        // If we were in the process of dithering, wait until settle and resume
        if (rememberState == GUIDE_DITHERING || state == GUIDE_MANUAL_DITHERING)
        {
            if (Options::ditherSettle() > 0)
            {
                state = GUIDE_DITHERING_SETTLE;
                guideLog.settleStartedInfo();
                Q_EMIT newStatus(state);
            }

            startDitherSettleTimer(Options::ditherSettle() * 1000);
        }
        else
        {
            state = GUIDE_GUIDING;
            Q_EMIT newStatus(state);
        }

    }
    else if (reacquireTimer.elapsed() > static_cast<int>(Options::guideLostStarTimeout() * 1000))
    {
        setFailReason(Ekos::GuideFailReason::StarLost);
        Q_EMIT newLog(i18n("Failed to find any suitable guide stars. Aborting..."));
        abort();
        return false;
    }

    // In streaming mode the next frame arrives automatically from the stream pipeline.
    // Emitting frameCaptureRequested() would trigger an unnecessary Guide::capture() call
    // that restarts the m_captureTimer and can disrupt GPG time-step accounting.
    if (!m_StreamingMode)
        Q_EMIT frameCaptureRequested();
    return rc;
}

void InternalGuider::fillGuideInfo(GuideLog::GuideInfo * info)
{
    // NOTE: just using the X values, phd2logview assumes x & y the same.
    // pixel scale in arc-sec / pixel. The 2nd and 3rd values seem redundant, but are
    // in the phd2 logs.
    info->pixelScale = (206.26481 * this->ccdPixelSizeX * this->subBinX) / this->mountFocalLength;
    info->binning = this->subBinX;
    info->focalLength = this->mountFocalLength;
    info->ra = this->mountRA.Degrees();
    info->dec = this->mountDEC.Degrees();
    info->azimuth = this->mountAzimuth.Degrees();
    info->altitude = this->mountAltitude.Degrees();
    info->pierSide = this->pierSide;
    info->xangle = pmath->getCalibration().getRAAngle();
    info->yangle = pmath->getCalibration().getDECAngle();
    // Calibration values in ms/pixel, xrate is in pixels/second.
    info->xrate = 1000.0 / pmath->getCalibration().raPulseMillisecondsPerArcsecond();
    info->yrate = 1000.0 / pmath->getCalibration().decPulseMillisecondsPerArcsecond();
}

void InternalGuider::updateGPGParameters()
{
    setDarkGuideTimerInterval();
    pmath->getGPG().updateParameters();
}

void InternalGuider::resetGPG()
{
    pmath->getGPG().reset();
    resetDarkGuiding();
}

const Calibration &InternalGuider::getCalibration() const
{
    return pmath->getCalibration();
}
}
