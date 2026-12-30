/*
    SPDX-FileCopyrightText: 2023 Jasem Mutlaq <mutlaqja@ikarustech.com>

    Message Channel

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QtWebSockets/QWebSocket>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QTimer>
#include <memory>

namespace EkosLive
{
class Node : public QObject
{
        Q_PROPERTY(QString name MEMBER m_Name)
        Q_PROPERTY(QUrl url MEMBER m_URL READ url)
        Q_OBJECT

    public:
        explicit Node(const QString &name);
        virtual ~Node() = default;

        const QUrl url() const
        {
            return m_URL;
        }

        void setClientState(bool value)
        {
            m_ClientState = value;
        }
        // True while the server reports a client (web page or App) on this connection.
        bool clientState() const
        {
            return m_ClientState;
        }
        void sendResponse(const QString &command, const QJsonObject &payload);
        void sendResponse(const QString &command, const QJsonArray &payload);
        void sendResponse(const QString &command, const QString &payload);
        void sendResponse(const QString &command, bool payload);
        void sendEvent(const QString &command, const QJsonObject &payload);

        /**
         * @brief How alerts are delivered. Times are in milliseconds.
         */
        struct AlertDelivery
        {
            // A server signs a new connection in before it listens to it: what is sent at once is lost.
            int settle { 5 * 1000 };
            // A connection that doesn't confirm an alert in this time is dead, though the system may not know yet.
            int confirm { 30 * 1000 };
            // Send an alert this often at most, should a server never confirm.
            int tries { 3 };
            // An alert older than a night is no news.
            qint64 longest { 12 * 60 * 60 * 1000 };
            int most { 50 };
        };
        void setAlertDelivery(const AlertDelivery &delivery)
        {
            m_AlertDelivery = delivery;
        }

        /**
         * @brief sendAlert Send a message that must not get lost. It is kept while there is no connection, and until
         * the server confirmed it. If the connection drops before that it is sent again, with the same payload.
         */
        void sendAlert(const QString &command, const QJsonObject &payload);
        // Forget the alerts that were not delivered.
        void dropAlerts();
        int pendingAlerts() const
        {
            return m_Alerts.size();
        }

        void sendTextMessage(const QString &message);
        void sendBinaryMessage(const QByteArray &message);
        void sendBinaryMessage(const QByteArray &message, bool bypassClientStateCheck);
        bool isConnected() const
        {
            return m_isConnected;
        }

        void setAuthResponse(const QJsonObject &response)
        {
            m_AuthResponse = response;
        }

    Q_SIGNALS:
        void connected();
        void disconnected();
        void onTextReceived(const QString &message);
        void onBinaryReceived(const QByteArray &message);

    public Q_SLOTS:
        void connectServer();
        void disconnectServer();

    private Q_SLOTS:
        // Connection
        void onConnected();
        void onDisconnected();
        void onError(QAbstractSocket::SocketError error);
        void onPong(quint64 elapsedTime, const QByteArray &payload);

    private:
        struct Alert
        {
            // Sent along in a ping. The pong that brings it back tells that the server got what came before it.
            QByteArray id;
            QString text;
            QElapsedTimer age;
            int tries { 0 };
            // Sent on the current connection.
            bool sent { false };
        };
        void deliverAlerts();
        void alertNotConfirmed();

        QWebSocket m_WebSocket;
        QJsonObject m_AuthResponse;
        QUrl m_URL;
        QString m_Name;
        QString m_Path;

        bool m_isConnected { false };
        bool m_ClientState { false };
        bool m_sendBlobs { true};
        bool m_isConnectingOrDisconnecting { false };

        QMap<int, bool> m_Options;

        AlertDelivery m_AlertDelivery;
        QList<Alert> m_Alerts;
        // Runs while a new connection settles.
        QTimer m_SettleTimer;
        // Runs while waiting for the server to confirm an alert.
        QTimer m_ConfirmTimer;
};
}
