/*
    KStars UI tests for Load & Slew with a rotator and the "preserve rotator angle" flip policy

    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "config-kstars.h"
#include "test_ekos.h"
#include "test_ekos_capture_helper.h"

#if defined(HAVE_INDI)

#include "ekos/capture/rotatorsettings.h"

#include <QObject>
#include <QTemporaryDir>

/**
 * @brief Tests Load & Slew with the Rotator Simulator on an equatorial mount, with the flip policy
 *        "preserve rotator angle".
 *
 * The mount points west of the meridian, so it is on the east side of the pier, like a setup on a
 * west-facing balcony. Each test runs with RotatorUtils in step with the mount, and with the stale state
 * seen in the field: the mount reported its pier side before RotatorUtils was connected to it, so
 * RotatorUtils still assumes the west side.
 *
 * The image for testLoadSlewImageOrientation() is Kocab.fits, or the FITS file named by the environment
 * variable KSTARS_TEST_LOADSLEW_IMAGE. The test writes PIERSIDE into a copy of it and sets the clock so its
 * field is one hour west of the meridian.
 */
class TestEkosRotatorLoadSlew : public QObject
{
        Q_OBJECT

    public:
        explicit TestEkosRotatorLoadSlew(QObject *parent = nullptr);

    protected:
        /** @brief Set the clock so the image field is at the given hour angle */
        bool setHourAngle(double hours);
        /** @brief Wait until the simulators run on the KStars time */
        bool waitForSimulatorTime();
        /** @brief Slew to the image field and wait until the mount tracks */
        bool slewToField();
        /** @brief Capture and solve once without slewing, and wait until alignment completes */
        bool captureAndSolve();
        /** @brief Turn the rotator to the given raw angle and wait until it stops */
        bool moveRotator(double angle);
        /**
         * @brief Set the safe range of the rotator around its current angle
         * @param range full range in degrees, 0 disables the limits
         */
        bool setRotatorLimits(double range);
        /**
         * @brief Run Load & Slew with the given file and wait until alignment ends
         * @param filePA position angle of the solved file, if not null
         */
        bool loadAndSlew(const QString &filename, Ekos::AlignState expected, double *filePA = nullptr);
        /** @brief Copy a FITS file and set its PIERSIDE header */
        QString copyWithPierSide(const QString &filename, const QString &pierSide);
        /** @brief Solve the image file once, without rotating, and keep its position angle */
        bool solveImageFile();
        /**
         * @brief Make RotatorUtils agree with the mount, or put it into the stale state where it
         *        missed the pier side the mount reported
         */
        void setRotatorUtilsState(bool stale);
        /** @brief Raw angle of the rotator */
        double rotatorAngle() const;
        /** @brief Check if the align log contains a message */
        bool alignLogContains(const QString &text) const;

    protected Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void init();
        void cleanup();

    private Q_SLOTS:
        /**
         * @brief The camera ends at the position angle of the image when the image is from the side of
         *        the pier the mount is on, and turned by 180° when it is from the other side.
         */
        void testLoadSlewImageOrientation_data();
        void testLoadSlewImageOrientation();

        /**
         * @brief An image taken with the same camera orientation on the same pier side does not turn the
         *        rotator, so a rotator with a safe range of ±90° does not stop the alignment.
         */
        void testLoadSlewSameOrientationWithinLimits_data();
        void testLoadSlewSameOrientationWithinLimits();

    private:
        TestEkosCaptureHelper *m_CaptureHelper = nullptr;
        QSharedPointer<RotatorSettings> m_RotatorSettings;
        QTemporaryDir m_ImageDir;
        bool m_WasRealTime { true };

        // the image for testLoadSlewImageOrientation()
        QString m_ImageFile;
        double m_ImageRA { 0 };
        double m_ImageDE { 0 };
        double m_ImagePA { std::numeric_limits<double>::quiet_NaN() };

        Ekos::AlignState m_AlignStatus { Ekos::ALIGN_IDLE };
        QStringList m_AlignLog;
        QStringList m_RotatorLog;

        // last solution of a captured frame
        int m_SolverCount { 0 };
        double m_SolvedPA { 0 };

        void alignStatusChanged(Ekos::AlignState status);
        void alignLogReceived(const QString &text);
        void solverResultReceived(double orientation, double ra, double dec, double pixscale);
};

#endif // HAVE_INDI
