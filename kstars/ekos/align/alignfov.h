/*
    SPDX-FileCopyrightText: 2026 Salman Naheed <naheedsa@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <cmath>

namespace Ekos
{
/**
 * @namespace AlignFOV
 * @brief Conversions between the field of view measured by the solver, the focal length and the pixel scale.
 *
 * Align keeps the field of view measured by the last successful solve (the effective FOV) in the user database.
 * These helpers derive the effective focal length and the pixel scale from it, so they can be restored when the
 * effective FOV is loaded again, e.g. after KStars restarts.
 */
namespace AlignFOV
{
/// Arcseconds per radian
constexpr double ArcsecPerRadian = 206264.8062470963552;

/// Smallest difference in mm between measured and nominal focal length that counts as a different focal length
constexpr double EffectiveFocalLengthTolerance = 1.0;

/**
 * @brief focalLengthFromFOV Calculate the focal length in front of the sensor that gives a field of view.
 * @param fovWidthArcmin Width of the field of view in arcminutes, for the full unbinned sensor.
 * @param sensorWidthPx Sensor width in unbinned pixels.
 * @param pixelWidthUm Pixel width in micrometers.
 * @param lens True for a camera lens (focal ratio known), which uses the exact angular formula. False for a
 * telescope, which uses the small angle approximation, as Align does when it calculates the field of view.
 * @return Focal length in mm, including any reducer or barlow, or -1 if an input is invalid.
 */
inline double focalLengthFromFOV(double fovWidthArcmin, int sensorWidthPx, double pixelWidthUm, bool lens)
{
    if (fovWidthArcmin <= 0 || sensorWidthPx <= 0 || pixelWidthUm <= 0)
        return -1;

    const double sensorWidthMm = sensorWidthPx * pixelWidthUm / 1000.0;
    if (lens)
        return sensorWidthMm / (2 * std::tan(fovWidthArcmin / 60.0 * M_PI / 180.0 / 2));

    return sensorWidthMm * ArcsecPerRadian / (fovWidthArcmin * 60.0);
}

/**
 * @brief pixelScaleFromFOV Calculate the pixel scale of a field of view.
 * @param fovWidthArcmin Width of the field of view in arcminutes, for the full unbinned sensor.
 * @param sensorWidthPx Sensor width in unbinned pixels.
 * @param binning Horizontal binning of the frames.
 * @return Arcseconds per binned pixel, or -1 if an input is invalid.
 */
inline double pixelScaleFromFOV(double fovWidthArcmin, int sensorWidthPx, int binning)
{
    if (fovWidthArcmin <= 0 || sensorWidthPx <= 0 || binning <= 0)
        return -1;

    return fovWidthArcmin * 60.0 * binning / sensorWidthPx;
}

/**
 * @brief effectiveFocalLength Calculate the effective telescope focal length from the measured focal length.
 * @param measuredFocalLength Focal length in mm in front of the sensor, as measured by the solver
 * (see focalLengthFromFOV), including any reducer.
 * @param focalLength Nominal telescope focal length in mm, without reducer.
 * @param reducer Reducer or barlow factor (1 if none).
 * @return Effective telescope focal length in mm, without reducer. -1 if it is within
 * EffectiveFocalLengthTolerance of the nominal focal length, or if an input is invalid.
 */
inline double effectiveFocalLength(double measuredFocalLength, double focalLength, double reducer)
{
    if (measuredFocalLength <= 0 || focalLength <= 0 || reducer <= 0)
        return -1;

    if (std::abs(measuredFocalLength - focalLength * reducer) <= EffectiveFocalLengthTolerance)
        return -1;

    return measuredFocalLength / reducer;
}
}
}
