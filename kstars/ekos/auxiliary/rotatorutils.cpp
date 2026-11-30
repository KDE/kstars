/*
    SPDX-FileCopyrightText: 2022 Toni Schriber

    SPDX-License-Identifier: GPL-2.0-or-later
*/

/******************************************************************************************************
* Angle calculations are based on position measurements of
* - Rotator angle in "Circular Angle (A)" mode (0 <> 359.99° CCW)
* - Camera offset angle & Camera position angle in "Position Angle (PA)" mode (180 <> -179.99° CCW)
* This leads to the following calculations:
* - Camera PA = calcCameraAngel(Rotator A)
* - Rotator A = calcRotatorAngle(Camera PA)
* - Camera offset PA = calcOffsetAngle(Rotator A, Camera PA)
*******************************************************************************************************/

#include "rotatorutils.h"
#include "Options.h"

#include "opticaltrainmanager.h"
#include "fieldderotation.h"
#include "kstarsdata.h"
#include "ekos_debug.h"

#include <indicom.h>
#include <basedevice.h>
#include <cmath>

RotatorUtils * RotatorUtils::m_Instance = nullptr;

RotatorUtils * RotatorUtils::Instance()
{
    if (m_Instance)
        return m_Instance;

    m_Instance = new RotatorUtils();
    return m_Instance;
}

void RotatorUtils::release()
{
    delete (m_Instance);
    m_Instance = nullptr;
}

RotatorUtils::RotatorUtils() {}

RotatorUtils::~RotatorUtils() {}

void RotatorUtils::initRotatorUtils(const QString &train)
{
    m_Offset = Options::pAOffset();
    setMount(Ekos::OpticalTrainManager::Instance()->getMount(train));

    // Load the learned software-only direction parity, if one was ever confirmed
    // (see commitParity()) or set manually via the "Rotator direction reversed"
    // checkbox in Align settings. This is a hardware fact about the rotator, so it
    // should not need to be rediscovered every session.
    m_PersistedParityReversed = m_ParityReversed = Options::rotatorParityReversed();
}

void RotatorUtils::setMount(ISD::Mount *mount)
{
    m_Mount = mount;

    disconnect(m_PierSideConnection);
    if (m_Mount)
    {
        m_PierSideConnection = connect(m_Mount, &ISD::Mount::pierSideChanged, this, &RotatorUtils::updatePierSide);
    }

    disconnect(m_MountTypeConnection);
    disconnect(m_CoordsConnection);
    m_ParallacticAngle = std::numeric_limits<double>::quiet_NaN();
    m_HasFrameOffset = false;
    m_AltAz = m_Mount && m_Mount->isAltAz();
    if (m_AltAz)
        m_flippedMount = false;
    Q_EMIT altAzChanged(m_AltAz);
    if (m_Mount)
    {
        m_MountTypeConnection = connect(m_Mount, &ISD::Mount::mountTypeChanged, this, [this](ISD::Mount::MountType type)
        {
            setAltAz(type == ISD::Mount::MOUNT_TYPE_ALTAZ);
        });
        m_CoordsConnection = connect(m_Mount, &ISD::Mount::newCoords, this, [this](const SkyPoint & position,
                                     ISD::Mount::PierSide, const dms & ha)
        {
            if (!m_AltAz)
                return;
            updateParallacticAngle(Ekos::FieldDerotation::parallacticAngle(ha.Degrees(), position.dec().Degrees(),
                                   KStarsData::Instance()->geo()->lat()->Degrees()));
            Q_EMIT fieldRotationChanged(position, m_Mount->isTracking());
        });
    }
}

double RotatorUtils::calcRotatorAngle(double PositionAngle)
{
    if (m_flippedMount)
        PositionAngle += 180;

    // A reversed rotator driver maps a commanded angle A to range360(-A) when reporting
    // back ABS_ROTATOR_ANGLE. To achieve a desired camera PA we must therefore send the
    // negated (offset-relative) angle so that the driver's own reversal cancels it out:
    //   normal:   command = range360(PA - offset)
    //   reversed: command = range360(offset - PA)
    // effectiveReversed() combines the driver-mirrored reversal (m_Reversed) with the
    // software-only per-train parity correction (m_ParityReversed) via XOR.
    if (effectiveReversed())
        return KSUtils::range360(m_Offset - PositionAngle);
    else
        return KSUtils::range360(PositionAngle - m_Offset);
}

void RotatorUtils::setReversed(bool reversed)
{
    m_Reversed = reversed;
}

void RotatorUtils::trialToggleParity()
{
    m_ParityReversed = !m_ParityReversed;
}

void RotatorUtils::commitParity()
{
    Options::setRotatorParityReversed(m_ParityReversed);
    m_PersistedParityReversed = m_ParityReversed;
}

void RotatorUtils::revertParity()
{
    m_ParityReversed = m_PersistedParityReversed;
}

double RotatorUtils::calcCameraAngle(double RotatorAngle, bool flippedImage)
{
    double PositionAngle = 0;
    // Algebraic inverse of calcRotatorAngle(): when effectively reversed, the raw angle was
    // commanded as range360(offset - PA), so PA = offset - R here (instead of PA = R + offset).
    if (effectiveReversed())
    {
        if (RotatorAngle > 180)
            PositionAngle = m_Offset - (RotatorAngle - 360);
        else
            PositionAngle = m_Offset - RotatorAngle;
    }
    else
    {
        if (RotatorAngle > 180)
            PositionAngle = (RotatorAngle - 360) + m_Offset;
        else
            PositionAngle = RotatorAngle + m_Offset;
    }
    if (!m_flippedMount != !flippedImage) // XOR
    {
        if (PositionAngle > 0)
        {
            PositionAngle -= 180;
        }
        else
        {
            PositionAngle += 180;
        }

    }
    return KSUtils::rangePA(PositionAngle);
}

double RotatorUtils::calcOffsetAngle(double RotatorAngle, double PositionAngle)
{
    double OffsetAngle = 0;
    // Algebraic inverse of calcRotatorAngle(): when effectively reversed, R = offset - PA,
    // so offset = PA + R here (instead of offset = PA - R).
    if (effectiveReversed())
    {
        if (RotatorAngle > 180)
            OffsetAngle = PositionAngle + (RotatorAngle - 360);
        else
            OffsetAngle = PositionAngle + RotatorAngle;
    }
    else
    {
        if (RotatorAngle > 180)
            OffsetAngle = PositionAngle - (RotatorAngle - 360);
        else
            OffsetAngle = PositionAngle - RotatorAngle;
    }
    if (m_flippedMount)
    {
        OffsetAngle -= 180;
    }
    return KSUtils::rangePA(OffsetAngle);
}

void RotatorUtils::updateOffset(double Angle)
{
    m_Offset = Angle;
    Options::setPAOffset(Angle);
    // A new calibration (e.g. from a plate solve) is valid for the current parallactic angle
    if (m_AltAz && !std::isnan(m_ParallacticAngle))
    {
        m_FrameOffset = KSUtils::rangePA(Angle - m_ParallacticAngle);
        m_HasFrameOffset = true;
    }
}

void RotatorUtils::setAltAz(bool altAz)
{
    if (altAz == m_AltAz)
        return;
    m_AltAz = altAz;
    if (m_AltAz)
        m_flippedMount = false;
    m_ParallacticAngle = std::numeric_limits<double>::quiet_NaN();
    m_HasFrameOffset = false;
    qCInfo(KSTARS_EKOS) << "Rotator: mount is" << (altAz ? "Alt-Az, following field rotation." : "equatorial.");
    Q_EMIT altAzChanged(m_AltAz);
}

void RotatorUtils::updateParallacticAngle(double ParallacticAngle)
{
    m_ParallacticAngle = ParallacticAngle;
    if (!m_AltAz)
        return;

    if (!m_HasFrameOffset)
    {
        m_FrameOffset = KSUtils::rangePA(m_Offset - ParallacticAngle);
        m_HasFrameOffset = true;
        return;
    }

    m_Offset = KSUtils::rangePA(m_FrameOffset + ParallacticAngle);
    Options::setPAOffset(m_Offset);
}

void RotatorUtils::updatePierSide(ISD::Mount::PierSide Side)
{
    // An Alt-Az mount does not flip, whatever pier side its driver reports
    m_flippedMount = !m_AltAz && (Side != m_CalPierside);
    Q_EMIT changedPierside(Side);
}

ISD::Mount::PierSide RotatorUtils::getMountPierside()
{
    return(m_Mount->pierSide());
}

void RotatorUtils::setImagePierside(ISD::Mount::PierSide ImgPierside)
{
    m_ImgPierside = ImgPierside;
}

bool RotatorUtils::checkImageFlip()
{
    bool flipped = false;
    // Images of an Alt-Az mount are never taken on the other side of a meridian flip
    if (m_AltAz)
        return flipped;

    if (m_ImgPierside == ISD::Mount::PIER_UNKNOWN)
        return flipped;

    // Compare with the side the mount reports now. m_flippedMount only follows pierSideChanged(),
    // which the mount emits before it is connected here when it reports its side at startup. It
    // then claims the other side, an image from the current side counts as flipped, and the
    // "preserve rotator angle" policy turns the camera by 180° instead of keeping it.
    if (m_Mount)
    {
        const ISD::Mount::PierSide mountPierside = m_Mount->pierSide();
        if (mountPierside != ISD::Mount::PIER_UNKNOWN)
            flipped = (m_ImgPierside != mountPierside);
        return flipped;
    }

    if (!m_flippedMount != (m_ImgPierside == m_CalPierside)) // XOR
        flipped = true;
    return flipped;
}

double RotatorUtils::DiffPA(double diff)
{
    // Wrap into (-180,180]. The previous version only unwrapped diff > 180 (e.g. 350 -> 10)
    // but left diff < -180 untouched, so a raw difference like -340 (current/target PA
    // straddling the +/-180 boundary, genuinely only 20 degrees apart) was returned as-is,
    // making callers that do abs(DiffPA(...)) see a bogus ~340 degree deviation instead of 20.
    return KSUtils::rangePA(diff);
}

void RotatorUtils::initTimeFrame(const double EndAngle)
{
    m_EndAngle = EndAngle;
    m_initParameter = true;
    m_CCW = true;
}

int RotatorUtils::calcTimeFrame(const double CurrentAngle)
{
    m_CurrentTime = QTime::currentTime();
    m_DeltaTime = m_StartTime.secsTo(m_CurrentTime);
    m_TimeFrame = 0;
    if (m_DeltaTime >= 1)
    {
        if (m_initParameter)
        {
            m_DeltaAngle = CurrentAngle + m_ShiftAngle;
            // Moving CCW or positive
            if (m_DeltaAngle >= 360)
            {
                if (m_DiffAngle < 0)
                    m_DiffAngle = (360 + m_DiffAngle);
            }
            else // Moving CW or negative
            {
                if (m_DiffAngle > 0)
                    m_DiffAngle = (360 - m_DiffAngle);
                m_CCW = false;
            }
            m_initParameter = false;
        }
        m_DeltaAngle = KSUtils::range360(CurrentAngle + m_ShiftAngle);
        if (!m_CCW)
            m_DeltaAngle = 360 - m_DeltaAngle;

        m_TimeFrame = std::abs(m_DiffAngle) / std::abs(m_DeltaAngle / m_DeltaTime);
    }
    return m_TimeFrame;
}

void RotatorUtils::startTimeFrame(const double StartAngle)
{
    m_StartAngle = StartAngle;
    m_StartTime = QTime::currentTime();
    m_ShiftAngle = 360 - m_StartAngle;
    m_DiffAngle = m_EndAngle - m_StartAngle;
}
