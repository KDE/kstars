/* EkosLive Node

    SPDX-FileCopyrightText: 2023 Jasem Mutlaq <mutlaqja@ikarustech.com>

    Communication Node

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "node.h"
#include "version.h"
#include "Options.h"
#include "ekos_debug.h"

#include <algorithm>

#include <QWebSocket>
#include <QUrlQuery>
#include <QTimer>
#include <QJsonDocument>

#include <KActionCollection>
#include <basedevice.h>
#include <QUuid>

namespace EkosLive
{
Node::Node(const QString &name) : m_Name(name)
{
    connect(&m_WebSocket, &QWebSocket::connected, this, &Node::onConnected);
    connect(&m_WebSocket, &QWebSocket::disconnected, this, &Node::onDisconnected);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    connect(&m_WebSocket, &QWebSocket::errorOccurred, this, &Node::onError);
#else
    connect(&m_WebSocket, static_cast<void(QWebSocket::*)(QAbstractSocket::SocketError)>(&QWebSocket::error), this,
            &Node::onError);
#endif
    connect(&m_WebSocket, &QWebSocket::pong, this, &Node::onPong);

    m_SettleTimer.setSingleShot(true);
    connect(&m_SettleTimer, &QTimer::timeout, this, &Node::deliverAlerts);
    m_ConfirmTimer.setSingleShot(true);
    connect(&m_ConfirmTimer, &QTimer::timeout, this, &Node::alertNotConfirmed);

    m_Path = "/" + m_Name + "/ekos";
}

void Node::connectServer()
{
    if (m_isConnectingOrDisconnecting)
    {
        qCWarning(KSTARS_EKOS) << "Node(" << m_Name <<
                                  "): connectServer() called while already connecting/disconnecting. Ignoring.";
        return;
    }

    m_isConnectingOrDisconnecting = true;
    qCDebug(KSTARS_EKOS) << "Node(" << m_Name << "): Entered connectServer(). Base URL:" << m_URL.toDisplayString() << "Path:"
                         << m_Path;
    QUrl requestURL(m_URL);

    QUrlQuery query;
    query.addQueryItem("observatory", Options::ekosLiveObservatory());
    query.addQueryItem("username", m_AuthResponse["username"].toString());
    query.addQueryItem("token", m_AuthResponse["token"].toString());
    if (m_AuthResponse.contains("remoteToken"))
        query.addQueryItem("remoteToken", m_AuthResponse["remoteToken"].toString());
    if (m_AuthResponse.contains("machine_id"))
        query.addQueryItem("machine_id", m_AuthResponse["machine_id"].toString());
    query.addQueryItem("email", m_AuthResponse["email"].toString());
    query.addQueryItem("from_date", m_AuthResponse["from_date"].toString());
    query.addQueryItem("to_date", m_AuthResponse["to_date"].toString());
    query.addQueryItem("plan_id", m_AuthResponse["plan_id"].toString());
    query.addQueryItem("type", m_AuthResponse["type"].toString());
    query.addQueryItem("version", KSTARS_VERSION);


    requestURL.setPath(m_Path);
    requestURL.setQuery(query);

    if (m_Name == "message" || m_Name == "Message")   // Log more details for message node
    {
        qCDebug(KSTARS_EKOS) << "Node(" << m_Name << "): About to open websocket. Is valid:" << requestURL.isValid();
    }

    m_WebSocket.open(requestURL);

    // Never log the query: it has the user's email and login token, and logs get shared.
    qCInfo(KSTARS_EKOS) << "Connecting to " << m_Name << "Websocket server at" <<
                        requestURL.toDisplayString(QUrl::RemoveQuery);
}

void Node::disconnectServer()
{
    if (m_isConnectingOrDisconnecting)
    {
        qCWarning(KSTARS_EKOS) << "Node(" << m_Name <<
                                  "): disconnectServer() called while already connecting/disconnecting. Ignoring.";
        return;
    }

    m_isConnectingOrDisconnecting = true;
    m_WebSocket.close();
}

void Node::onConnected()
{
    //qCInfo(KSTARS_EKOS) << "Connected to" << m_Name << "Websocket server at" << m_URL.toDisplayString();

    m_isConnected = true;
    m_isConnectingOrDisconnecting = false; // Reset flag on successful connection

    connect(&m_WebSocket, &QWebSocket::textMessageReceived,  this, &Node::onTextReceived, Qt::UniqueConnection);
    connect(&m_WebSocket, &QWebSocket::binaryMessageReceived,  this, &Node::onBinaryReceived, Qt::UniqueConnection);

    m_SettleTimer.start(m_AlertDelivery.settle);

    Q_EMIT connected();
}

void Node::onDisconnected()
{
    qCInfo(KSTARS_EKOS) << "Disconnected from" << m_Name << "Websocket server at" << m_URL.toDisplayString();
    m_isConnected = false;
    m_isConnectingOrDisconnecting = false; // Reset flag on disconnection

    disconnect(&m_WebSocket, &QWebSocket::textMessageReceived,  this, &Node::onTextReceived);
    disconnect(&m_WebSocket, &QWebSocket::binaryMessageReceived,  this, &Node::onBinaryReceived);

    // What was not confirmed goes out again on the next connection
    m_SettleTimer.stop();
    m_ConfirmTimer.stop();
    for (auto &alert : m_Alerts)
        alert.sent = false;

    Q_EMIT disconnected();
}

void Node::onError(QAbstractSocket::SocketError error)
{
    Q_UNUSED(error)
    qCritical(KSTARS_EKOS) << m_Name << "Websocket connection error from" << m_URL.toDisplayString() << ":" <<
                           m_WebSocket.errorString();

    // When a websocket error occurs, the node is for all intents and purposes disconnected.
    // The QWebSocket::disconnected signal should also be emitted, but we call onDisconnected()
    // here to ensure the state is updated immediately and propagated to the NodeManager,
    // which is responsible for any retry logic.
    // Reset flag on error, as the node is effectively disconnected.
    m_isConnectingOrDisconnecting = false;
    onDisconnected();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendEvent(const QString &command, const QJsonObject &payload)
{
    if (m_isConnected == false)
        return;

    m_WebSocket.sendTextMessage(QJsonDocument({{"type", command}, {"payload", payload}}).toJson(QJsonDocument::Compact));
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendAlert(const QString &command, const QJsonObject &payload)
{
    Alert alert;
    alert.id = QUuid::createUuid().toByteArray();
    alert.text = QJsonDocument({{"type", command}, {"payload", payload}}).toJson(QJsonDocument::Compact);
    alert.age.start();
    m_Alerts.append(alert);
    while (m_Alerts.size() > m_AlertDelivery.most)
        m_Alerts.removeFirst();

    if (m_isConnected == false)
        qCInfo(KSTARS_EKOS) << "No connection to" << m_Name << "Websocket server at" << m_URL.toDisplayString()
                            << ". Keeping an alert for later. Alerts kept:" << m_Alerts.size();
    deliverAlerts();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::dropAlerts()
{
    m_Alerts.clear();
    m_ConfirmTimer.stop();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::deliverAlerts()
{
    if (m_isConnected == false || m_SettleTimer.isActive())
        return;

    m_Alerts.erase(std::remove_if(m_Alerts.begin(), m_Alerts.end(), [this](const Alert & alert)
    {
        return !alert.sent && (alert.age.hasExpired(m_AlertDelivery.longest) || alert.tries >= m_AlertDelivery.tries);
    }), m_Alerts.end());

    for (auto &alert : m_Alerts)
    {
        if (alert.sent)
            continue;
        alert.sent = true;
        alert.tries++;
        m_WebSocket.sendTextMessage(alert.text);
        m_WebSocket.ping(alert.id);
        if (!m_ConfirmTimer.isActive())
            m_ConfirmTimer.start(m_AlertDelivery.confirm);
    }
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::onPong(quint64 elapsedTime, const QByteArray &payload)
{
    Q_UNUSED(elapsedTime)

    const auto confirmed = std::find_if(m_Alerts.begin(), m_Alerts.end(), [&payload](const Alert & alert)
    {
        return alert.sent && alert.id == payload;
    });
    if (confirmed == m_Alerts.end())
        return;

    // They are sent in order, so the ones before it arrived as well
    m_Alerts.erase(m_Alerts.begin(), confirmed + 1);
    m_ConfirmTimer.stop();
    if (!m_Alerts.isEmpty())
        m_ConfirmTimer.start(m_AlertDelivery.confirm);
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::alertNotConfirmed()
{
    qCWarning(KSTARS_EKOS) << m_Name << "Websocket server at" << m_URL.toDisplayString() <<
                                        "did not confirm an alert in time. Dropping the connection to make a new one.";
    m_WebSocket.abort();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendResponse(const QString &command, const QJsonObject &payload)
{
    if (m_isConnected == false || m_ClientState == false)
        return;

    m_WebSocket.sendTextMessage(QJsonDocument({{"type", command}, {"payload", payload}}).toJson(QJsonDocument::Compact));
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendResponse(const QString &command, const QJsonArray &payload)
{
    if (m_isConnected == false || m_ClientState == false)
        return;

    m_WebSocket.sendTextMessage(QJsonDocument({{"type", command}, {"payload", payload}}).toJson(QJsonDocument::Compact));
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendResponse(const QString &command, const QString &payload)
{
    if (m_isConnected == false || m_ClientState == false)
        return;

    m_WebSocket.sendTextMessage(QJsonDocument({{"type", command}, {"payload", payload}}).toJson(QJsonDocument::Compact));
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendResponse(const QString &command, bool payload)
{
    if (m_isConnected == false || m_ClientState == false)
        return;

    m_WebSocket.sendTextMessage(QJsonDocument({{"type", command}, {"payload", payload}}).toJson(QJsonDocument::Compact));
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendTextMessage(const QString &message)
{
    if (m_isConnected == false || m_ClientState == false)
        return;
    m_WebSocket.sendTextMessage(message);
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Node::sendBinaryMessage(const QByteArray &message)
{
    sendBinaryMessage(message, false);
}

void Node::sendBinaryMessage(const QByteArray &message, bool bypassClientStateCheck)
{
    if (m_isConnected == false || (m_ClientState == false && bypassClientStateCheck == false))
        return;

    m_WebSocket.sendBinaryMessage(message);
}

}
