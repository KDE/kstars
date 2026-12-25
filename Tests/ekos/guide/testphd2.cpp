/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "ekos/guide/externalguide/phd2.h"
#include "Options.h"

#include "../../testhelpers.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

/**
 * @brief The PHD2 client against a local TCP server that stands in for PHD2.
 *
 * The server answers every request with an error, as PHD2 does when it refuses one. When PHD2 refuses an
 * exposure time, the client asks for PHD2's own exposure time 300 ms later, from a single-shot timer. That
 * timer had no context object, so if the client was deleted in those 300 ms (the guider type changed, or
 * Ekos stopped), the timer ran on the deleted client (AddressSanitizer: heap-use-after-free).
 */
class TestPHD2 : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void init();
        void cleanup();

        void testRefusedExposureAsksForExposure();
        void testRefusedExposureAfterClientDeleted();

    private:
        bool refuseExposure(Ekos::PHD2 *phd2);

        QTcpServer m_Server;
        QPointer<QTcpSocket> m_Connection;
        QStringList m_Methods;
};

void TestPHD2::initTestCase()
{
    KTEST_BEGIN();
    QVERIFY(m_Server.listen(QHostAddress::LocalHost));
    Options::setPHD2Host(QStringLiteral("127.0.0.1"));
    Options::setPHD2Port(m_Server.serverPort());

    connect(&m_Server, &QTcpServer::newConnection, this, [this]()
    {
        m_Connection = m_Server.nextPendingConnection();
        connect(m_Connection, &QTcpSocket::readyRead, this, [this]()
        {
            while (m_Connection->canReadLine())
            {
                const QJsonObject request = QJsonDocument::fromJson(m_Connection->readLine()).object();
                m_Methods.append(request["method"].toString());
                const QJsonObject error { { "jsonrpc", "2.0" }, { "error", QJsonObject { { "code", 1 }, { "message", "refused" } } }, { "id", request["id"] } };
                m_Connection->write(QJsonDocument(error).toJson(QJsonDocument::Compact) + "\r\n");
            }
        });
    });
}

void TestPHD2::cleanupTestCase()
{
    m_Server.close();
    KTEST_END();
}

void TestPHD2::init()
{
    m_Methods.clear();
}

void TestPHD2::cleanup()
{
    if (m_Connection)
        m_Connection->deleteLater();
    QTest::qWait(50);
}

// Connect, send an exposure time, and wait until the client has processed the server's refusal.
bool TestPHD2::refuseExposure(Ekos::PHD2 *phd2)
{
    QSignalSpy logSpy(phd2, &Ekos::PHD2::newLog);

    auto connected = [this]()
    {
        return m_Connection && m_Connection->state() == QAbstractSocket::ConnectedState;
    };
    phd2->Connect();
    if (!QTest::qWaitFor(connected, 5000))
        return false;
    // the client's side of the connection
    QTest::qWait(100);

    auto refused = [this]()
    {
        return m_Methods.contains(QStringLiteral("set_exposure"));
    };
    const int logsBefore = logSpy.count();
    phd2->requestSetExposureTime(1000);
    if (!QTest::qWaitFor(refused, 5000))
        return false;

    // the client logs the refusal when it has processed it
    auto processed = [&logSpy, logsBefore]()
    {
        return logSpy.count() > logsBefore;
    };
    return QTest::qWaitFor(processed, 5000);
}

void TestPHD2::testRefusedExposureAsksForExposure()
{
    Ekos::PHD2 phd2;
    QVERIFY(refuseExposure(&phd2));
    QTRY_VERIFY_WITH_TIMEOUT(m_Methods.contains(QStringLiteral("get_exposure")), 2000);
}

void TestPHD2::testRefusedExposureAfterClientDeleted()
{
    QPointer<Ekos::PHD2> phd2(new Ekos::PHD2());
    QVERIFY(refuseExposure(phd2));
    delete phd2;

    // longer than the client's 300 ms delay
    QTest::qWait(600);
    QVERIFY(!m_Methods.contains(QStringLiteral("get_exposure")));
}

QTEST_MAIN(TestPHD2)

#include "testphd2.moc"
