/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "auxiliary/ksutils.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <zlib.h>

class TestMPCParser : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void testParsePath_data();
        void testParsePath();
        void testIsValid_data();
        void testIsValid();
};

void TestMPCParser::testParsePath_data()
{
    QTest::addColumn<QString>("dirName");
    QTest::addColumn<bool>("compressed");

    const QString accented = QString::fromUtf8("José");
    const QString cyrillic = QString::fromUtf8("Анна");

    QTest::newRow("ascii, plain") << QString("home") << false;
    QTest::newRow("ascii, gzip") << QString("home") << true;
    // The asteroid and comet data live in the user's data folder, under the home directory.
    QTest::newRow("accented, plain") << accented << false;
    QTest::newRow("accented, gzip") << accented << true;
    QTest::newRow("non-latin1, gzip") << cyrillic << true;
}

void TestMPCParser::testParsePath()
{
    QFETCH(QString, dirName);
    QFETCH(bool, compressed);

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QString dir = QDir(tmpDir.path()).filePath(dirName);
    QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath("mpc.json.gz");

    const QByteArray json = R"([{"name":"Ceres","H":3.34},{"name":"Vesta","H":3.2}])";
    if (compressed)
    {
        gzFile out = gzopen(QFile::encodeName(path).constData(), "wb");
        QVERIFY(out != nullptr);
        QCOMPARE(gzwrite(out, json.constData(), json.size()), static_cast<int>(json.size()));
        QCOMPARE(gzclose(out), Z_OK);
    }
    else
    {
        QFile out(path);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QCOMPARE(out.write(json), json.size());
    }

    QStringList names;
    KSUtils::MPCParser parser(path);
    parser.for_each([&](const auto & get)
    {
        names << get("name").toString();
    });

    QCOMPARE(names, QStringList() << "Ceres" << "Vesta");
}

void TestMPCParser::testIsValid_data()
{
    QTest::addColumn<QByteArray>("content");
    QTest::addColumn<bool>("compressed");
    QTest::addColumn<int>("size");
    QTest::addColumn<bool>("valid");

    const QByteArray json = R"([{"name":"1P/Halley"},{"name":"2P/Encke"}])";
    QTest::newRow("objects") << json << true << -1 << true;
    // The server has delivered this: a proper gzip file without content
    QTest::newRow("empty gzip") << QByteArray() << true << -1 << false;
    QTest::newRow("empty list") << QByteArray("[]") << true << -1 << false;
    QTest::newRow("incomplete download") << json << true << 40 << false;
    QTest::newRow("no data") << QByteArray() << false << -1 << false;
    QTest::newRow("web page") << QByteArray("<html><body>Service unavailable</body></html>") << false << -1 << false;
}

void TestMPCParser::testIsValid()
{
    QFETCH(QByteArray, content);
    QFETCH(bool, compressed);
    QFETCH(int, size);
    QFETCH(bool, valid);

    QByteArray data = content;
    if (compressed)
    {
        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QString path = tmpDir.filePath("mpc.json.gz");
        gzFile out = gzopen(QFile::encodeName(path).constData(), "wb");
        QVERIFY(out != nullptr);
        QCOMPARE(gzwrite(out, content.constData(), content.size()), static_cast<int>(content.size()));
        QCOMPARE(gzclose(out), Z_OK);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        data = file.readAll();
        QVERIFY(!data.isEmpty());
    }

    QCOMPARE(KSUtils::MPCParser::isValid(size < 0 ? data : data.left(size)), valid);
}

QTEST_GUILESS_MAIN(TestMPCParser)

#include "testmpcparser.moc"
