/* EkosLive Node

    SPDX-FileCopyrightText: 2023 Jasem Mutlaq <mutlaqja@ikarustech.com>

    Node Manager

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "nodemanager.h"
#include "version.h"
#include "../../auxiliary/ksutils.h"
#include "ekos_debug.h"

#include <QHostAddress>
#include <QRandomGenerator>
#include <QWebSocket>
#include <QDateTime>
#include <QUrlQuery>
#include <QTimer>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QSaveFile>

#include <KActionCollection>
#include <KLocalizedString>
#include <basedevice.h>
#include <QUuid>

namespace EkosLive
{

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
NodeManager::NodeManager(uint32_t mask)
{
    m_NetworkManager = new QNetworkAccessManager(this);
    connect(m_NetworkManager, &QNetworkAccessManager::finished, this, &NodeManager::onResult);

    m_RetryTimer.setSingleShot(true);
    connect(&m_RetryTimer, &QTimer::timeout, this, &NodeManager::startAttempt);
    m_AttemptTimer.setSingleShot(true);
    connect(&m_AttemptTimer, &QTimer::timeout, this, [this]()
    {
        attemptFailed(QStringLiteral("no answer in time"));
        Q_EMIT authenticationError(i18n("EkosLive server did not answer in time."));
    });

    // Configure nodes
    if (mask & Message)
        m_Nodes[Message] = new Node("message");
    if (mask & Media)
        m_Nodes[Media] = new Node("media");
    if (mask & Cloud)
    {
        m_Nodes[Cloud] = new Node("cloud");
        // Must always be true
        m_Nodes[Cloud]->setClientState(true);
    }

    for (auto &node : m_Nodes)
    {
        connect(node, &Node::connected, this, &NodeManager::setConnected);
        connect(node, &Node::disconnected, this, &NodeManager::setDisconnected);
    }
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::setURLs(const QUrl &service, const QUrl &websocket)
{
    m_ServiceURL = service;
    m_WebsocketURL = websocket;
    for (auto &node : m_Nodes)
        node->setProperty("url", m_WebsocketURL);
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
bool NodeManager::isConnected() const
{
    return std::all_of(m_Nodes.begin(), m_Nodes.end(), [](const auto & node)
    {
        return node->isConnected();
    });
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::setConnected()
{
    auto node = qobject_cast<Node*>(sender());
    if (!node)
        return;

    auto isConnected = std::all_of(m_Nodes.begin(), m_Nodes.end(), [](const auto & node)
    {
        return node->isConnected();
    });

    // Only emit once all nodes are connected.
    if (isConnected)
    {
        // If we were re-authenticating, mark it as complete now that all nodes are connected.
        if (m_isReauthenticating)
        {
            qCInfo(KSTARS_EKOS) << "NodeManager for URL" << m_ServiceURL.toDisplayString() <<
                                   "successfully re-authenticated and connected all nodes.";
            setIsReauthenticating(false);
        }
        m_RetryTimer.stop();
        m_AttemptTimer.stop();
        m_ConnectedSince.start();
        Q_EMIT connected();
    }
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::setDisconnected()
{
    auto node = qobject_cast<Node *>(sender());
    if (!node)
        return;

    // Only emit once all nodes are disconnected.
    if (isConnected() == false)
    {
        if (m_ConnectedSince.isValid() && m_ConnectedSince.elapsed() >= m_Pauses.stable)
            m_FailedTries = 0;
        m_ConnectedSince.invalidate();

        Q_EMIT disconnected();

        // While signing in, it is an old connection that closes: the new ones come after.
        if (m_AuthReply.isNull())
            attemptFailed(QStringLiteral("connection closed"));
    }
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::disconnectNodes()
{
    for (auto &node : m_Nodes)
        node->disconnectServer();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::setCredentials(const QString &username, const QString &password)
{
    // The alerts that wait are of the user who was signed in
    if (username != m_Username && m_Nodes.contains(Message))
        message()->dropAlerts();
    m_Username = username;
    m_Password = password;
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::sendAlert(const QString &command, const QJsonObject &payload)
{
    if (m_KeepConnected || message()->isConnected())
        message()->sendAlert(command, payload);
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::authenticate()
{
    qCDebug(KSTARS_EKOS) << "NodeManager(" << m_ServiceURL.toDisplayString() <<
                            "): Entering authenticate(). Current re-auth status:" << m_isReauthenticating;
    if (m_isReauthenticating) // Check if already in progress
    {
        // Already trying to authenticate this manager, prevent stacking requests.
        qCInfo(KSTARS_EKOS) << "NodeManager::authenticate called while already in progress for URL:" <<
                            m_ServiceURL.toDisplayString() << ". Ignoring.";
        return;
    }

    m_KeepConnected = true;
    m_FailedTries = 0;
    startAttempt();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::startAttempt()
{
    m_RetryTimer.stop();
    dropAuthReply();
    m_isReauthenticating = true; // Set the flag at the start of a new authentication attempt.
    // Covers the login and the connections after it.
    m_AttemptTimer.start(m_Pauses.attempt);

    QNetworkRequest request;
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QUrl authURL(m_ServiceURL);
    authURL.setPath("/api/authenticate");

    request.setUrl(authURL);

    QJsonObject json = {{"username", m_Username}, {"machine_id", KSUtils::getMachineID()}};

    if (!m_DeviceToken.isEmpty())
        json["device_token"] = m_DeviceToken;
    else
        json["password"] = m_Password;

    auto postData = QJsonDocument(json).toJson(QJsonDocument::Compact);

    m_AuthReply = m_NetworkManager->post(request, postData);
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
bool NodeManager::isTokenNearlyExpired(int bufferSeconds) const
{
    if (m_AuthResponse.isEmpty() || m_tokenExpiryTimestamp == 0)
    {
        qCWarning(KSTARS_EKOS) << "NodeManager: Token is considered expired (empty auth response or no expiry timestamp).";
        return true; // No token or expiry unknown, assume needs auth
    }

    qlonglong currentTime = QDateTime::currentSecsSinceEpoch();
    bool expired = currentTime >= (m_tokenExpiryTimestamp - bufferSeconds);
    if (expired)
    {
        qCWarning(KSTARS_EKOS) << "NodeManager: Token is nearly expired. CurrentTime:" << currentTime
                               << "Expiry:" << m_tokenExpiryTimestamp << "Buffer:" << bufferSeconds;
    }
    return expired;
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::clearAuthentication()
{
    qCInfo(KSTARS_EKOS) << "NodeManager: Clearing authentication data.";
    m_AuthResponse = QJsonObject();
    m_tokenExpiryTimestamp = 0;
    // Also disconnect nodes if they are connected with old auth
    // disconnectNodes(); // Caller (EkosLiveClient) should manage this if needed before re-auth.
}
///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::onResult(QNetworkReply *reply)
{
    // This slot is connected to the shared QNetworkAccessManager::finished, so it fires for EVERY
    // request on m_NetworkManager. Only the authentication reply belongs here — other requests
    // (notably /api/offlinetrainer/train) have their own finished handlers. Processing a non-auth
    // reply here would overwrite m_AuthResponse with the wrong body, blank the token, reconnect every
    // node with empty credentials, and tear the session down — exactly what happened on each Train click.
    if (reply->url().path() != QLatin1String("/api/authenticate"))
        return;

    reply->deleteLater();
    // Left over from an attempt that was dropped.
    if (reply != m_AuthReply)
        return;
    m_AuthReply = nullptr;

    qCDebug(KSTARS_EKOS) << "NodeManager(" << m_ServiceURL.toDisplayString() << "): Entering onResult(). Reply error:" <<
                         reply->error() << "String:" << reply->errorString();
    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool rejected = httpStatus == 401 || httpStatus == 403;
    if (reply->error() != QNetworkReply::NoError && !rejected)
    {
        attemptFailed(reply->errorString());
        Q_EMIT authenticationError(i18n("Error authenticating with EkosLive server: %1", reply->errorString()));
        return;
    }

    QJsonParseError error;
    auto response = QJsonDocument::fromJson(reply->readAll(), &error);

    if (error.error != QJsonParseError::NoError && !rejected)
    {
        // Not our server, such as the sign-in page of a public Wi-Fi.
        attemptFailed(error.errorString());
        Q_EMIT authenticationError(i18n("Error parsing server response: %1", error.errorString()));
        return;
    }

    m_AuthResponse = response.object();

    if (rejected || m_AuthResponse["success"].toBool() == false)
    {
        // The server denied the login. The same credentials would only be denied again, so wait
        // for the user, or the App, to give new ones.
        const QString message = m_AuthResponse["message"].toString();
        qCWarning(KSTARS_EKOS) << "EkosLive server" << m_ServiceURL.toDisplayString() << "rejected the login:" << message
                               << "Not trying again until the credentials change or the user connects.";
        cancelReconnect();
        m_tokenExpiryTimestamp = 0; // Clear any old expiry on auth failure
        Q_EMIT authenticationError(message.isEmpty() ? i18n("Error authenticating with EkosLive server: %1",
                                   reply->errorString()) : message);
        return;
    }

    // Store token expiry
    m_tokenExpiryTimestamp = KSUtils::getJwtExpiryTimestamp(m_AuthResponse["token"].toString());
    if (m_tokenExpiryTimestamp > 0)
    {
        qCInfo(KSTARS_EKOS) << "NodeManager for URL" << m_ServiceURL.toDisplayString() << "authenticated. Token expiry:"
                            << QDateTime::fromSecsSinceEpoch(m_tokenExpiryTimestamp).toString(Qt::ISODate);
    }
    else
    {
        qCWarning(KSTARS_EKOS) << "NodeManager for URL" << m_ServiceURL.toDisplayString() <<
                                  "authenticated, but failed to parse token expiry.";
        // Decide if this is a critical failure. For now, proceed but token checks might fail.
    }

    // If we were re-authenticating, NodeManager::setConnected will reset the flag once all nodes connect.
    // If not re-authenticating, this is a fresh authentication.

    qCDebug(KSTARS_EKOS) << "NodeManager(" << m_ServiceURL.toDisplayString() << "): Authenticated. Processing" <<
                         m_Nodes.count() << "nodes for reconnection.";
    for (auto &node : m_Nodes)
    {
        // To get node name here, Node class would need a public name() getter.
        // For now, let's log its pointer. The actual name will be logged from Node::connectServer().
        qCDebug(KSTARS_EKOS) << "NodeManager(" << m_ServiceURL.toDisplayString() << "): Processing node with pointer" << node <<
                                "- Calling setAuthResponse and connectServer.";
        node->setAuthResponse(m_AuthResponse);
        node->connectServer();
    }
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::cancelReconnect()
{
    m_KeepConnected = false;
    m_FailedTries = 0;
    m_RetryTimer.stop();
    m_AttemptTimer.stop();
    dropAuthReply();
    setIsReauthenticating(false);
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::networkAvailable()
{
    m_NetworkDown = false;
    // An attempt may be on its way right now. Should it fail, the next one comes soon.
    m_FailedTries = 0;
    if (m_RetryTimer.isActive())
        m_RetryTimer.start(QRandomGenerator::global()->bounded(m_Pauses.networkBackMin, m_Pauses.networkBackMax + 1));
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::attemptFailed(const QString &reason)
{
    m_AttemptTimer.stop();
    dropAuthReply();
    setIsReauthenticating(false);
    scheduleReconnect(reason);
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::scheduleReconnect(const QString &reason)
{
    // Every node reports its own failure, but they share one retry.
    if (!m_KeepConnected || m_RetryTimer.isActive())
        return;

    const bool local = isLocalServer();
    const int longest = local ? m_Pauses.longestLocal : m_Pauses.longest;
    // Still tried now and then without a network, in case the system is wrong about that.
    qint64 pause = longest;
    if (!m_NetworkDown || local)
        pause = qMin<qint64>(pause, static_cast<qint64>(m_Pauses.first) << qMin(m_FailedTries, 20));
    // Between 80% and 120%, so that observatories don't all come at once after the server was down.
    pause = pause * QRandomGenerator::global()->bounded(80, 121) / 100;

    // One line when it starts, not one for each attempt.
    if (m_FailedTries++ == 0)
        qCInfo(KSTARS_EKOS) << "No connection to EkosLive server" << m_ServiceURL.toDisplayString() << ":" << reason
                            << "Trying again with growing pauses, up to" << longest / 1000 << "seconds.";
    else
        qCDebug(KSTARS_EKOS) << "No connection to EkosLive server" << m_ServiceURL.toDisplayString() << ":" << reason
                             << "Failures:" << m_FailedTries << "Next attempt in ms:" << pause;

    m_RetryTimer.start(static_cast<int>(pause));
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::dropAuthReply()
{
    if (m_AuthReply.isNull())
        return;

    // Forget it first: abort() calls onResult() at once.
    QNetworkReply *reply = m_AuthReply;
    m_AuthReply = nullptr;
    reply->abort();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
bool NodeManager::isLocalServer() const
{
    const QString host = m_ServiceURL.host();
    return host == QLatin1String("localhost") || QHostAddress(host).isLoopback();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void NodeManager::trainSession(const QJsonObject &sysidData)
{
    if (!isConnected())
    {
        QJsonObject errorResult;
        errorResult["message"] = QStringLiteral("Online server is not connected");
        Q_EMIT trainSessionResult(false, errorResult);
        return;
    }

    const QString token = m_AuthResponse["token"].toString();
    if (token.isEmpty())
    {
        QJsonObject errorResult;
        errorResult["message"] = QStringLiteral("No authentication token available");
        Q_EMIT trainSessionResult(false, errorResult);
        return;
    }

    QNetworkRequest request;
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QUrl trainURL(m_ServiceURL);
    trainURL.setPath("/api/offlinetrainer/train");

    QUrlQuery query;
    query.addQueryItem("username", m_Username);
    query.addQueryItem("token", token);
    trainURL.setQuery(query);

    request.setUrl(trainURL);

    QJsonObject body;
    body["sysid_data"] = sysidData;
    auto postData = QJsonDocument(body).toJson(QJsonDocument::Compact);

    QNetworkReply *reply = m_NetworkManager->post(request, postData);
    connect(reply, &QNetworkReply::finished, this, [this, reply]()
    {
        reply->deleteLater();

        if (reply->error() != QNetworkReply::NoError)
        {
            QJsonObject errorResult;
            errorResult["message"] = reply->errorString();
            Q_EMIT trainSessionResult(false, errorResult);
            return;
        }

        QJsonParseError parseError;
        auto response = QJsonDocument::fromJson(reply->readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError)
        {
            QJsonObject errorResult;
            errorResult["message"] = parseError.errorString();
            Q_EMIT trainSessionResult(false, errorResult);
            return;
        }

        const QJsonObject responseObj = response.object();
        const bool success = responseObj["success"].toBool(false);
        Q_EMIT trainSessionResult(success, responseObj);
    });
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
QString NodeManager::ekosLiveDataPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/ekoslive";
}

}
