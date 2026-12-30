/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QObject>

/**
 * @brief Tests how a NodeManager keeps its connection to an EkosLive server: when it tries again,
 * how often, and when it must not.
 */
class TestEkosLiveReconnect : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();

        void testTriesAgainAfterAnyNetworkError();
        void testTriesAgainAfterForeignAnswer();
        void testTriesAgainWhenOnlyWebsocketFails();
        void testTriesAgainWhenServerIsSilent();
        void testConnectsAgainAfterDrop();
        void testPausesGrow();
        void testStopsWhenLoginRejected_data();
        void testStopsWhenLoginRejected();
        void testStopsWhenCancelled();
        void testCancelDuringLogin();
        void testNetworkBackEndsLongPause();
        void testNetworkBackStartsNothingUnwanted();
        void testRareWithoutNetwork();
        void testLocalServerIgnoresNetwork();
        void testLocalServerTriedOften();
        void testNoTokenInLog();

        // Alerts: delivered once, also when the connection is down, still settling, or dead without telling.
        void testAlertWhileConnected();
        void testAlertKeptWhileOffline();
        void testAlertWaitsUntilConnectionSettles();
        void testAlertSentAgainWhenNotConfirmed();
        void testAlertGivenUpWhenNeverConfirmed();
        void testAlertsKeptAreLimited();
        void testAlertOfAnotherUserDropped();
        void testAlertNotKeptWithoutConnectionWanted();
        void testNotificationPayload();
};
