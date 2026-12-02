/*
    SPDX-FileCopyrightText: 2026 KStars Team

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QObject>

class TestMountModelManualDome : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        /** @brief The manual dome option starts off and the [Dome Aligned] button is disabled */
        void testDefaults();

        /** @brief A slew puts the point on hold, pressing [Dome Aligned] releases it */
        void testHoldAndRelease();

        /** @brief Clearing the option while a point is on hold releases it immediately */
        void testUncheckingReleasesHold();

        /** @brief Pausing and stopping the run drop the hold */
        void testPauseAndStopDropHold();

        /** @brief The option and the hold state survive the settings round trip */
        void testSettingsRoundTrip();
};
