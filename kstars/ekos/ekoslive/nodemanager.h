/*
    SPDX-FileCopyrightText: 2023 Jasem Mutlaq <mutlaqja@ikarustech.com>

    Node Manager

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QtWebSockets/QWebSocket>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QNetworkReply>
#include <QTimer>
#include <memory>

#include "node.h"

namespace EkosLive
{
class NodeManager : public QObject
{
        Q_PROPERTY(QUrl serviceURL MEMBER m_ServiceURL)
        Q_PROPERTY(QUrl websocketURL MEMBER m_WebsocketURL)
        Q_OBJECT

    public:
        explicit NodeManager(uint32_t mask);
        virtual ~NodeManager() = default;

        bool isConnected() const;

        typedef enum
        {
            Message = 1 << 0,
            Media   = 1 << 1,
            Cloud   = 1 << 2
        } Channels;

        void setURLs(const QUrl &service, const QUrl &websocket);
        void setCredentials(const QString &username, const QString &password);
        void setDeviceToken(const QString &token)
        {
            m_DeviceToken = token;
        }
        bool hasDeviceToken() const
        {
            return !m_DeviceToken.isEmpty();
        }
        void setAuthResponse(const QJsonObject &response)
        {
            m_AuthResponse = response;
        }

        /**
         * @brief sendAlert Send a message that must not get lost, see Node::sendAlert(). When the user doesn't want this
         * connection there is nobody to keep it for.
         */
        void sendAlert(const QString &command, const QJsonObject &payload);

        static QString ekosLiveDataPath();

        Node *message()
        {
            return m_Nodes[Message];
        }
        Node *media()
        {
            return m_Nodes[Media];
        }
        Node *cloud()
        {
            return m_Nodes.contains(Cloud) ? m_Nodes[Cloud] : nullptr;
        }

        // Methods to manage re-authentication state
        bool isReauthenticating() const
        {
            return m_isReauthenticating;
        }
        void setIsReauthenticating(bool state)
        {
            m_isReauthenticating = state;
        }

        // New methods for token expiry
        bool isTokenNearlyExpired(int bufferSeconds = 300) const;
        void clearAuthentication();

        /**
         * @brief How long to wait before connecting again, in milliseconds. The pause starts at
         * first and doubles with each failure, up to longest or longestLocal.
         */
        struct ReconnectPauses
        {
            int first { 5 * 1000 };
            int longest { 15 * 60 * 1000 };
            // The longest for a server on this machine: trying costs nothing there, and it is soon back.
            int longestLocal { 30 * 1000 };
            // The network just came back: a pause between these two, so that not every
            // observatory behind one router signs in at the same moment.
            int networkBackMin { 2 * 1000 };
            int networkBackMax { 7 * 1000 };
            // A connection that held this long starts over from the first pause when it drops.
            int stable { 60 * 1000 };
            // Give up on an attempt that got no answer in this time.
            int attempt { 30 * 1000 };
        };
        void setReconnectPauses(const ReconnectPauses &pauses)
        {
            m_Pauses = pauses;
        }

        // True while waiting to connect again.
        bool isWaitingToReconnect() const
        {
            return m_RetryTimer.isActive();
        }

        // The user doesn't want this connection (any more): forget any attempt or retry.
        void cancelReconnect();

        // Without a network there is no point in trying often.
        void setNetworkDown(bool down)
        {
            m_NetworkDown = down;
        }
        // The network came back or got better: don't wait for the rest of a long pause.
        void networkAvailable();

    Q_SIGNALS:
        void connected();
        void disconnected();
        void authenticationError(QString);
        void trainSessionResult(bool success, const QJsonObject &result);

    public Q_SLOTS:
        // Sign in and connect. From then on the connection is kept: when an attempt fails or the
        // connection drops, it is tried again until cancelReconnect(), or until the server
        // rejects the login.
        void authenticate();
        void disconnectNodes();

    public:
        void trainSession(const QJsonObject &sysidData);

        void setConnected();
        void setDisconnected();

    protected Q_SLOTS:
        void onResult(QNetworkReply *reply);

    private:
        void startAttempt();
        void attemptFailed(const QString &reason);
        void scheduleReconnect(const QString &reason);
        void dropAuthReply();
        // The server runs on this machine, so the network says nothing about it.
        bool isLocalServer() const;

        QJsonObject m_AuthResponse;
        qlonglong m_tokenExpiryTimestamp {0}; // Store token expiry in seconds since epoch
        bool m_isReauthenticating {false};
        ReconnectPauses m_Pauses;
        // The user wants this connection.
        bool m_KeepConnected {false};
        bool m_NetworkDown {false};
        // Failures in a row.
        int m_FailedTries {0};
        QTimer m_RetryTimer;
        QTimer m_AttemptTimer;
        // Valid while all nodes are connected.
        QElapsedTimer m_ConnectedSince;
        QPointer<QNetworkReply> m_AuthReply;
        QUrl m_ServiceURL, m_WebsocketURL;
        QString m_Username, m_Password;
        QString m_DeviceToken;

        QPointer<QNetworkAccessManager> m_NetworkManager;
        QMap<Channels, Node*> m_Nodes;
};
}
