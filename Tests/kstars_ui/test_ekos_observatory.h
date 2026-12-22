/*  KStars observatory tests with the INDI simulators
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "config-kstars.h"

#if defined(HAVE_INDI)

#include <QObject>
#include <QtTest>

class TestEkosObservatory : public QObject
{
        Q_OBJECT

    public:
        explicit TestEkosObservatory(QObject *parent = nullptr);

    private Q_SLOTS:
        void init();

        // A weather alert closes the shutter and parks the dome
        void testWeatherAlertSimulator();
        // The same after the dome and the weather station were disconnected and connected again
        void testReconnectSimulator();
        // A relative move turns the dome once by the set angle, also after reconnections
        void testRelativeMoveSimulator();
};

#endif // HAVE_INDI
