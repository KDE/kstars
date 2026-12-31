/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QObject>

/**
 * The device name that KStars tells EkosLive, and that EkosLive replaces while the device is linked to an observatory.
 */
class TestEkosLiveDeviceName : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void init();

        void testDefaultIsHostName();
        void testSetByServer();
        void testAccountChange_data();
        void testAccountChange();
};
