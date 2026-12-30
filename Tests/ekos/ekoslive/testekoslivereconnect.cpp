/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "testekoslivereconnect.h"

#include "ekos/ekoslive/message.h"
#include "ekos/ekoslive/node.h"
#include "ekos/ekoslive/nodemanager.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QPointer>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QWebSocket>
#include <QWebSocketServer>

using EkosLive::Node;
using EkosLive::NodeManager;

QTEST_GUILESS_MAIN(TestEkosLiveReconnect)

namespace
{
const QByteArray ACCEPTED = R"({"success":true,"token":"secret-token","username":"me","email":"me@example.com"})";

NodeManager::ReconnectPauses shortPauses()
{
    NodeManager::ReconnectPauses pauses;
    pauses.first = 50;
    pauses.longest = 200;
    pauses.longestLocal = 200;
    pauses.networkBackMin = 10;
    pauses.networkBackMax = 30;
    pauses.stable = 60000;
    pauses.attempt = 5000;
    return pauses;
}

Node::AlertDelivery shortDelivery()
{
    Node::AlertDelivery delivery;
    delivery.settle = 50;
    delivery.confirm = 300;
    return delivery;
}

QJsonObject alert(const QString &text)
{
    return {{"message", text}};
}

QStringList logged;
QtMessageHandler previousHandler { nullptr };
void keepLog(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    logged.append(message);
    previousHandler(type, context, message);
}
}

/// An EkosLive server: answers logins as told, and accepts websockets.
class FakeEkosLive
{
    public:
        enum Answer { Accept, HangUp, Silent, Page, Reject401, Reject200 };

        FakeEkosLive() : sockets(QStringLiteral("fake"), QWebSocketServer::NonSecureMode)
        {
            http.listen(QHostAddress::AnyIPv4, 0);
            sockets.listen(QHostAddress::AnyIPv4, 0);
            QObject::connect(&http, &QTcpServer::newConnection, &http, [this]()
            {
                QTcpSocket *socket = http.nextPendingConnection();
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket]()
                {
                    // The whole request comes at once here, or its body follows: answer the body.
                    const QByteArray request = socket->property("request").toByteArray() + socket->readAll();
                    socket->setProperty("request", request);
                    if (!request.contains("machine_id"))
                        return;
                    socket->setProperty("request", QByteArray());
                    logins++;
                    reply(socket);
                });
            });
            QObject::connect(&sockets, &QWebSocketServer::newConnection, &sockets, [this]()
            {
                QWebSocket *client = sockets.nextPendingConnection();
                clients.append(client);
                QObject::connect(client, &QWebSocket::textMessageReceived, client, [this](const QString & text)
                {
                    received.append(QJsonDocument::fromJson(text.toUtf8()).object()["payload"].toObject()["message"].toString());
                });
            });
        }

        void reply(QTcpSocket *socket)
        {
            switch (answer)
            {
                case Accept:
                    return send(socket, "200 OK", ACCEPTED);
                case HangUp:
                    return socket->abort();
                case Silent:
                    return;
                case Page:
                    return send(socket, "200 OK", "<html>Welcome to our Wi-Fi</html>");
                case Reject401:
                    return send(socket, "401 Unauthorized", R"({"success":false,"message":"Wrong password"})");
                case Reject200:
                    return send(socket, "200 OK", R"({"success":false,"message":"Wrong password"})");
            }
        }

        void send(QTcpSocket *socket, const QByteArray &status, const QByteArray &body)
        {
            socket->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: "
                          + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        }

        void dropClients()
        {
            for (auto &client : clients)
                if (client)
                    client->abort();
            clients.clear();
        }

        // 0.0.0.0 reaches this machine without being a loopback address, as a server elsewhere.
        void serve(NodeManager &manager, const QString &host = QStringLiteral("127.0.0.1"))
        {
            manager.setURLs(QUrl(QStringLiteral("http://%1:%2").arg(host).arg(http.serverPort())),
                            QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(sockets.serverPort())));
            manager.setCredentials(QStringLiteral("me"), QStringLiteral("password"));
        }

        Answer answer { Accept };
        int logins { 0 };
        QTcpServer http;
        QWebSocketServer sockets;
        QList<QPointer<QWebSocket>> clients;
        // The messages of the alerts that arrived.
        QStringList received;
};

/// Takes connections and answers their websocket handshake, then never reads or says anything again, as a link that died.
class DeadEnd
{
    public:
        DeadEnd()
        {
            tcp.listen(QHostAddress::AnyIPv4, 0);
            QObject::connect(&tcp, &QTcpServer::newConnection, &tcp, [this]()
            {
                connections++;
                QTcpSocket *socket = tcp.nextPendingConnection();
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket]()
                {
                    const QByteArray data = socket->readAll();
                    const int at = data.indexOf("Sec-WebSocket-Key: ");
                    if (at < 0)
                    {
                        sent += data.size();
                        return;
                    }
                    const QByteArray key = data.mid(at + 19, data.indexOf("\r\n", at) - at - 19);
                    socket->write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                  "Sec-WebSocket-Accept: "
                                  + QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
                                          QCryptographicHash::Sha1).toBase64() + "\r\n\r\n");
                });
            });
        }

        QTcpServer tcp;
        int connections { 0 };
        qint64 sent { 0 };
};

void TestEkosLiveReconnect::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

void TestEkosLiveReconnect::testTriesAgainAfterAnyNetworkError()
{
    // A closed connection isn't "connection refused", the only failure that used to be tried again.
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);

    manager.authenticate();
    QTRY_VERIFY(server.logins >= 2);
    QVERIFY(!manager.isConnected());

    server.answer = FakeEkosLive::Accept;
    QTRY_VERIFY(manager.isConnected());
    QVERIFY(!manager.isWaitingToReconnect());
    QVERIFY(!manager.isReauthenticating());
}

void TestEkosLiveReconnect::testTriesAgainAfterForeignAnswer()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::Page;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);

    manager.authenticate();
    QTRY_VERIFY(server.logins >= 1 && manager.isWaitingToReconnect());
    server.answer = FakeEkosLive::Accept;
    QTRY_VERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testTriesAgainWhenOnlyWebsocketFails()
{
    FakeEkosLive server;
    const quint16 port = server.sockets.serverPort();
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);
    server.sockets.close();

    manager.authenticate();
    QTRY_VERIFY(server.logins >= 2);
    QVERIFY(!manager.isConnected());

    QVERIFY(server.sockets.listen(QHostAddress::AnyIPv4, port));
    QTRY_VERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testTriesAgainWhenServerIsSilent()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::Silent;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    auto pauses = shortPauses();
    pauses.attempt = 200;
    manager.setReconnectPauses(pauses);
    server.serve(manager);
    QSignalSpy errors(&manager, &NodeManager::authenticationError);

    manager.authenticate();
    QTRY_VERIFY(server.logins >= 2);
    QVERIFY(errors.count() >= 1);
    server.answer = FakeEkosLive::Accept;
    QTRY_VERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testConnectsAgainAfterDrop()
{
    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());
    QTRY_COMPARE(server.clients.size(), 2);

    server.dropClients();
    QTRY_VERIFY(!manager.isConnected());
    QTRY_VERIFY(manager.isConnected());
    // Two connections dropped, but they are one failure.
    QCOMPARE(server.logins, 2);
}

void TestEkosLiveReconnect::testPausesGrow()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    auto pauses = shortPauses();
    pauses.first = 100;
    pauses.longestLocal = 100000;
    manager.setReconnectPauses(pauses);
    server.serve(manager);

    // Pauses of 100, 200, 400, 800 and 1600 ms, give or take 20%: the 5th attempt starts after
    // 1200 to 1800 ms, the 6th after 2480 at the earliest. Every 100 ms would make over 20.
    manager.authenticate();
    QTest::qWait(2200);
    QVERIFY2(server.logins >= 4 && server.logins <= 5, qPrintable(QString::number(server.logins)));
}

void TestEkosLiveReconnect::testStopsWhenLoginRejected_data()
{
    QTest::addColumn<int>("answer");
    QTest::newRow("401, as ekoslive.com") << static_cast<int>(FakeEkosLive::Reject401);
    QTest::newRow("200 without success, as the offline server") << static_cast<int>(FakeEkosLive::Reject200);
}

void TestEkosLiveReconnect::testStopsWhenLoginRejected()
{
    QFETCH(int, answer);
    FakeEkosLive server;
    server.answer = static_cast<FakeEkosLive::Answer>(answer);
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);
    QSignalSpy errors(&manager, &NodeManager::authenticationError);

    manager.authenticate();
    QTRY_COMPARE(errors.count(), 1);
    QCOMPARE(errors.first().first().toString(), QStringLiteral("Wrong password"));
    manager.networkAvailable();
    QTest::qWait(600);
    QCOMPARE(server.logins, 1);
    QVERIFY(!manager.isWaitingToReconnect());

    // The user signs in with the right password.
    server.answer = FakeEkosLive::Accept;
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testStopsWhenCancelled()
{
    // What the Disconnect button does.
    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());

    manager.cancelReconnect();
    manager.disconnectNodes();
    QTRY_VERIFY(!manager.message()->isConnected() && !manager.media()->isConnected());
    manager.networkAvailable();
    QTest::qWait(600);
    QCOMPARE(server.logins, 1);
    QVERIFY(!manager.isConnected());
}

void TestEkosLiveReconnect::testCancelDuringLogin()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::Silent;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);
    QSignalSpy errors(&manager, &NodeManager::authenticationError);

    manager.authenticate();
    QTRY_COMPARE(server.logins, 1);
    manager.cancelReconnect();
    QTest::qWait(400);
    QCOMPARE(server.logins, 1);
    QCOMPARE(errors.count(), 0);
    QVERIFY(!manager.isReauthenticating());
}

void TestEkosLiveReconnect::testNetworkBackEndsLongPause()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    auto pauses = shortPauses();
    pauses.first = pauses.longestLocal = 600000;
    manager.setReconnectPauses(pauses);
    server.serve(manager);

    manager.authenticate();
    QTRY_VERIFY(manager.isWaitingToReconnect());
    server.answer = FakeEkosLive::Accept;
    QTest::qWait(300);
    QCOMPARE(server.logins, 1);

    // The system reports it in steps, within half a second.
    manager.networkAvailable();
    manager.networkAvailable();
    QTRY_VERIFY(manager.isConnected());
    QCOMPARE(server.logins, 2);
}

void TestEkosLiveReconnect::testNetworkBackStartsNothingUnwanted()
{
    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);

    // Never connected by the user.
    manager.networkAvailable();
    QTest::qWait(300);
    QCOMPARE(server.logins, 0);

    // Connected all along.
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());
    manager.networkAvailable();
    QTest::qWait(300);
    QCOMPARE(server.logins, 1);
    QVERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testRareWithoutNetwork()
{
#ifndef Q_OS_LINUX
    QSKIP("0.0.0.0 reaches this machine on Linux only.");
#endif
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    auto pauses = shortPauses();
    pauses.longest = 600000;
    manager.setReconnectPauses(pauses);
    server.serve(manager, QStringLiteral("0.0.0.0"));

    manager.setNetworkDown(true);
    manager.authenticate();
    QTRY_VERIFY(manager.isWaitingToReconnect());
    QTest::qWait(500);
    QCOMPARE(server.logins, 1);

    server.answer = FakeEkosLive::Accept;
    manager.networkAvailable();
    QTRY_VERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testLocalServerIgnoresNetwork()
{
    // The offline server on this machine works without any network.
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    auto pauses = shortPauses();
    pauses.longest = 600000;
    manager.setReconnectPauses(pauses);
    server.serve(manager);

    manager.setNetworkDown(true);
    manager.authenticate();
    QTRY_VERIFY(server.logins >= 2);
    server.answer = FakeEkosLive::Accept;
    QTRY_VERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testLocalServerTriedOften()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    auto pauses = shortPauses();
    pauses.longest = 600000;
    pauses.longestLocal = 100;
    manager.setReconnectPauses(pauses);
    server.serve(manager);

    // Pauses of 50, 100, 100... give or take 20%. Growing on, the 7th attempt would start after 2520 ms at the earliest.
    manager.authenticate();
    QTest::qWait(2000);
    QVERIFY2(server.logins >= 10, qPrintable(QString::number(server.logins)));
}

void TestEkosLiveReconnect::testNoTokenInLog()
{
    QLoggingCategory::setFilterRules(QStringLiteral("org.kde.kstars.ekos*=true"));
    logged.clear();
    previousHandler = qInstallMessageHandler(keepLog);

    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    server.serve(manager);
    manager.authenticate();
    const bool connected = QTest::qWaitFor([&manager]()
    {
        return manager.isConnected();
    });
    qInstallMessageHandler(previousHandler);
    QLoggingCategory::setFilterRules(QString());

    QVERIFY(connected);
    const QString log = logged.join('\n');
    QVERIFY(log.contains(QLatin1String("Websocket server at")));
    QVERIFY(!log.contains(QLatin1String("secret-tok")));
    QVERIFY(!log.contains(QLatin1String("me@example.com")));
}

void TestEkosLiveReconnect::testAlertWhileConnected()
{
    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    manager.message()->setAlertDelivery(shortDelivery());
    server.serve(manager);
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());

    manager.sendAlert("new_notification", alert("one"));
    manager.sendAlert("new_notification", alert("two"));
    QTRY_COMPARE(server.received, QStringList({"one", "two"}));
    // The server's pongs confirm them.
    QTRY_COMPARE(manager.message()->pendingAlerts(), 0);

    // Nothing is sent twice, and the connection stays.
    QTest::qWait(600);
    QCOMPARE(server.received.size(), 2);
    QCOMPARE(server.logins, 1);
}

void TestEkosLiveReconnect::testAlertKeptWhileOffline()
{
    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    manager.message()->setAlertDelivery(shortDelivery());
    server.serve(manager);
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());
    QTRY_COMPARE(server.clients.size(), 2);

    server.answer = FakeEkosLive::HangUp;
    server.dropClients();
    QTRY_VERIFY(!manager.message()->isConnected());
    manager.sendAlert("new_notification", alert("one"));
    manager.sendAlert("new_notification", alert("two"));
    // An event that is no alert is of no use later.
    manager.message()->sendEvent("new_notification", alert("info"));
    QCOMPARE(manager.message()->pendingAlerts(), 2);

    server.answer = FakeEkosLive::Accept;
    QTRY_COMPARE(server.received, QStringList({"one", "two"}));
    QTRY_COMPARE(manager.message()->pendingAlerts(), 0);
}

void TestEkosLiveReconnect::testAlertWaitsUntilConnectionSettles()
{
    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    auto delivery = shortDelivery();
    delivery.settle = 500;
    manager.message()->setAlertDelivery(delivery);
    server.serve(manager);
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());

    manager.sendAlert("new_notification", alert("one"));
    QTest::qWait(200);
    QCOMPARE(server.received.size(), 0);
    QTRY_COMPARE(server.received, QStringList({"one"}));
}

void TestEkosLiveReconnect::testAlertSentAgainWhenNotConfirmed()
{
    // The link dies without a word: only the missing answer tells.
    FakeEkosLive server;
    DeadEnd dead;
    NodeManager manager(NodeManager::Message);
    manager.setReconnectPauses(shortPauses());
    manager.message()->setAlertDelivery(shortDelivery());
    server.serve(manager);
    manager.message()->setProperty("url", QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(dead.tcp.serverPort())));
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());

    manager.sendAlert("new_notification", alert("one"));
    QTRY_VERIFY(dead.sent > 0);
    QCOMPARE(manager.message()->pendingAlerts(), 1);

    // The next connection reaches the server.
    manager.message()->setProperty("url", QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.sockets.serverPort())));
    QTRY_COMPARE(server.received, QStringList({"one"}));
    QTRY_COMPARE(manager.message()->pendingAlerts(), 0);
    QCOMPARE(dead.connections, 1);
}

void TestEkosLiveReconnect::testAlertGivenUpWhenNeverConfirmed()
{
    // A server that never confirms must not bring the same alert, and a new connection, for ever.
    FakeEkosLive server;
    DeadEnd dead;
    NodeManager manager(NodeManager::Message);
    manager.setReconnectPauses(shortPauses());
    auto delivery = shortDelivery();
    delivery.confirm = 100;
    manager.message()->setAlertDelivery(delivery);
    server.serve(manager);
    manager.message()->setProperty("url", QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(dead.tcp.serverPort())));
    manager.authenticate();
    QTRY_VERIFY(manager.isConnected());

    manager.sendAlert("new_notification", alert("one"));
    QTRY_COMPARE(manager.message()->pendingAlerts(), 0);
    // The three connections it was sent on, and the one that stays.
    QCOMPARE(dead.connections, 4);
    QTest::qWait(500);
    QCOMPARE(dead.connections, 4);
    QVERIFY(manager.isConnected());
}

void TestEkosLiveReconnect::testAlertsKeptAreLimited()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    auto delivery = shortDelivery();
    delivery.most = 3;
    delivery.longest = 400;
    manager.message()->setAlertDelivery(delivery);
    server.serve(manager);
    manager.authenticate();

    manager.sendAlert("new_notification", alert("old"));
    QTest::qWait(500);
    for (int i = 1; i <= 2; i++)
        manager.sendAlert("new_notification", alert(QString::number(i)));
    QCOMPARE(manager.message()->pendingAlerts(), 3);

    // The one that is too old is left out.
    server.answer = FakeEkosLive::Accept;
    QTRY_COMPARE(server.received, QStringList({"1", "2"}));

    // Of too many the last ones are kept.
    server.answer = FakeEkosLive::HangUp;
    server.dropClients();
    server.received.clear();
    QTRY_VERIFY(!manager.message()->isConnected());
    for (int i = 1; i <= 5; i++)
        manager.sendAlert("new_notification", alert(QString::number(i)));
    server.answer = FakeEkosLive::Accept;
    QTRY_COMPARE(server.received, QStringList({"3", "4", "5"}));
}

void TestEkosLiveReconnect::testAlertOfAnotherUserDropped()
{
    FakeEkosLive server;
    server.answer = FakeEkosLive::HangUp;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    manager.setReconnectPauses(shortPauses());
    manager.message()->setAlertDelivery(shortDelivery());
    server.serve(manager);
    manager.authenticate();
    manager.sendAlert("new_notification", alert("one"));

    // The same user signs in again, as after a session expired.
    manager.setCredentials(QStringLiteral("me"), QStringLiteral("other password"));
    QCOMPARE(manager.message()->pendingAlerts(), 1);
    manager.setCredentials(QStringLiteral("you"), QStringLiteral("password"));
    QCOMPARE(manager.message()->pendingAlerts(), 0);
}

void TestEkosLiveReconnect::testAlertNotKeptWithoutConnectionWanted()
{
    FakeEkosLive server;
    NodeManager manager(NodeManager::Message | NodeManager::Media);
    server.serve(manager);
    manager.sendAlert("new_notification", alert("one"));
    QCOMPARE(manager.message()->pendingAlerts(), 0);
}

void TestEkosLiveReconnect::testNotificationPayload()
{
    const QJsonObject payload = EkosLive::Message::notificationPayload("EkosSchedulerJobFail", "Ekos job failed (M 42)",
                                KSNotification::Scheduler, KSNotification::Alert);
    QCOMPARE(payload["name"].toString(), QStringLiteral("EkosSchedulerJobFail"));
    QCOMPARE(payload["message"].toString(), QStringLiteral("Ekos job failed (M 42)"));
    // The server goes by these numbers.
    QCOMPARE(payload["source"].toInt(), 8);
    QCOMPARE(payload["severity"].toInt(), 3);
    QVERIFY(!payload["uuid"].toString().isEmpty());
    QVERIFY(payload["time"].toString().endsWith('Z'));
    const QDateTime time = QDateTime::fromString(payload["time"].toString(), Qt::ISODateWithMs);
    QVERIFY(qAbs(time.secsTo(QDateTime::currentDateTimeUtc())) < 60);
}
