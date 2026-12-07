/*
    KStars UI tests for the manual dither of the Guide module

    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "config-kstars.h"
#include "test_ekos.h"
#include "test_ekos_helper.h"

#if defined(HAVE_INDI)

#include <QObject>

/**
 * @brief Manual dither from the Guide module, with and without a guide camera.
 *
 * Regression test for Sentry KSTARS-155: Manual Dither crashed after the guide camera was removed.
 */
class TestEkosGuideManualDither : public QObject
{
        Q_OBJECT
    public:
        explicit TestEkosGuideManualDither(QObject *parent = nullptr);

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testManualDitherWithCamera();
        void testManualDitherAfterCameraRemoved();

    private:
        TestEkosHelper *m_Helper { nullptr };

        /** Select the optical train of the Guide module and wait until its camera is the expected one. */
        bool selectGuideTrain(const QString &train, const QString &camera);
        /** Press Manual Dither, and close the dither dialog if one opens. @return true if it opened. */
        bool runManualDither();
};

#endif // HAVE_INDI
