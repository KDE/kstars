/*
    Unit tests for the file list of a FITS Viewer blink tab
    SPDX-FileCopyrightText: 2026 Andreas R. <temp@ruthner.net>
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "fitsviewer/blinklist.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

class TestBlinkList : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void testIsImageFile_data();
        void testIsImageFile();
        void testNaturalCompare_data();
        void testNaturalCompare();
        void testSortPaths();
        void testScanDirectory();
        void testScanYoungFiles();
        void testUpdate_data();
        void testUpdate();
        void testUpdateKeepsKnownYoungFiles();
        void testRemoveCurrent();
        void testStepIndex_data();
        void testStepIndex();

    private:
        static bool touch(const QString &path, const QDateTime &modified = QDateTime());
};

bool TestBlinkList::touch(const QString &path, const QDateTime &modified)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write("x");
    // Flush first: a write at close() would set the modification time again
    file.flush();
    if (modified.isValid() && !file.setFileTime(modified, QFileDevice::FileModificationTime))
        return false;
    file.close();
    return true;
}

void TestBlinkList::testIsImageFile_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<bool>("image");

    QTest::newRow("fits") << "M_45_Light_001.fits" << true;
    QTest::newRow("fits.fz") << "frame.fits.fz" << true;
    QTest::newRow("fit") << "frame.fit" << true;
    QTest::newRow("fts") << "frame.fts" << true;
    QTest::newRow("xisf") << "frame.xisf" << true;
    QTest::newRow("jpg") << "frame.jpg" << true;
    QTest::newRow("png") << "frame.png" << true;
    QTest::newRow("cr2") << "frame.cr2" << true;
    QTest::newRow("dots in the name") << "M45_2026-11-22T21.30.05_001.fits" << true;
    QTest::newRow("text") << "notes.txt" << false;
    QTest::newRow("sequence") << "LRGB.esq" << false;
    QTest::newRow("no suffix") << "fits" << false;
}

void TestBlinkList::testIsImageFile()
{
    QFETCH(QString, name);
    QFETCH(bool, image);
    QCOMPARE(BlinkList::isImageFile(QFileInfo(QDir::temp().filePath(name))), image);
}

void TestBlinkList::testNaturalCompare_data()
{
    QTest::addColumn<QString>("a");
    QTest::addColumn<QString>("b");
    QTest::addColumn<int>("order");

    QTest::newRow("numbers by value") << "img_2" << "img_10" << -1;
    QTest::newRow("numbers by value, reversed") << "img_10" << "img_2" << 1;
    QTest::newRow("capture numbering") << "M_45_Light_100.fits" << "M_45_Light_99.fits" << 1;
    QTest::newRow("padded numbers") << "x_0001" << "x_0010" << -1;
    QTest::newRow("several numbers") << "a1b2" << "a1b10" << -1;
    QTest::newRow("long numbers") << "1000" << "999" << 1;
    QTest::newRow("equal") << "img_1.fits" << "img_1.fits" << 0;
    QTest::newRow("letters") << "abc" << "abd" << -1;
    QTest::newRow("prefix first") << "ab" << "abc" << -1;
    QTest::newRow("letter case ignored first") << "B" << "a" << 1;
    QTest::newRow("letter case decides a tie") << "IMG_1" << "img_1" << -1;
    QTest::newRow("leading zeros decide a tie") << "img_007" << "img_7" << -1;
    QTest::newRow("leading zeros decide a tie, reversed") << "img_7" << "img_007" << 1;
    QTest::newRow("value before leading zeros") << "img_007b" << "img_7c" << -1;
}

void TestBlinkList::testNaturalCompare()
{
    QFETCH(QString, a);
    QFETCH(QString, b);
    QFETCH(int, order);
    QCOMPARE(BlinkList::naturalCompare(a, b), order);
    QCOMPARE(BlinkList::naturalCompare(b, a), -order);
}

void TestBlinkList::testSortPaths()
{
    QStringList paths =
    {
        "/t/sub/b_10.fits", "/t/a_2.fits", "/t/sub/b_9.fits", "/t/a_10.fits", "/t/sub-2/c.fits",
        "/t/sub/deep/d.fits", "/t/A_1.fits"
    };
    BlinkList::sortPaths(paths);

    // The files of a directory first, then its sub-directories; sub/deep stays with sub
    const QStringList expected =
    {
        "/t/A_1.fits", "/t/a_2.fits", "/t/a_10.fits", "/t/sub/b_9.fits", "/t/sub/b_10.fits", "/t/sub/deep/d.fits",
        "/t/sub-2/c.fits"
    };
    QCOMPARE(paths, expected);
}

void TestBlinkList::testScanDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString top = QDir(dir.path()).absolutePath();
    const QStringList names =
    {
        "img_10.fits", "img_9.fits", "notes.txt", ".hidden.fits", "sub/img_1.fits", "sub/deeper/x.xisf"
    };
    for (const QString &name : names)
        QVERIFY(touch(top + "/" + name));
    // Symbolic links are not followed
    QVERIFY(QFile::link(top + "/sub", top + "/linkdir"));
    QVERIFY(QFile::link(top + "/sub/img_1.fits", top + "/linked.fits"));

    const BlinkList::ScanResult scan = BlinkList::scanDirectory(top);

    const QStringList expectedFiles =
    {
        top + "/img_9.fits", top + "/img_10.fits", top + "/sub/img_1.fits", top + "/sub/deeper/x.xisf"
    };
    QCOMPARE(scan.files, expectedFiles);
    QVERIFY(scan.youngFiles.isEmpty());
    const QStringList expectedDirs = { top, top + "/sub", top + "/sub/deeper" };
    QCOMPARE(scan.dirs, expectedDirs);

    // An empty directory
    QTemporaryDir empty;
    QVERIFY(empty.isValid());
    const BlinkList::ScanResult emptyScan = BlinkList::scanDirectory(empty.path());
    QVERIFY(emptyScan.files.isEmpty());
    QCOMPARE(emptyScan.dirs.size(), 1);
}

void TestBlinkList::testScanYoungFiles()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString top = QDir(dir.path()).absolutePath();
    const QDateTime now = QDateTime::currentDateTime();

    QVERIFY(touch(top + "/old.fits", now.addSecs(-10)));
    QVERIFY(touch(top + "/new.fits", now.addMSecs(-500)));
    QVERIFY(touch(top + "/slightly_ahead.fits", now.addMSecs(800)));
    QVERIFY(touch(top + "/far_ahead.fits", now.addSecs(10)));

    const BlinkList::ScanResult scan = BlinkList::scanDirectory(top, 2000, now);
    // A file stamped far in the future (a network share with another clock) is not treated as being written
    const QStringList expectedFiles = { top + "/far_ahead.fits", top + "/old.fits" };
    QCOMPARE(scan.files, expectedFiles);
    QStringList young = scan.youngFiles;
    young.sort();
    const QStringList expectedYoung = { top + "/new.fits", top + "/slightly_ahead.fits" };
    QCOMPARE(young, expectedYoung);

    // Without a minimum age every image counts
    QCOMPARE(BlinkList::scanDirectory(top, 0, now).files.size(), 4);
}

void TestBlinkList::testUpdate_data()
{
    QTest::addColumn<QStringList>("files");
    QTest::addColumn<int>("current");
    QTest::addColumn<QStringList>("newFiles");
    QTest::addColumn<bool>("changed");
    QTest::addColumn<int>("newCurrent");
    QTest::addColumn<QString>("newCurrentFile");

    QTest::newRow("image added at the end") << QStringList{"a", "b", "c"} << 2 << QStringList{"a", "b", "c", "d"}
                                            << true << 2 << "c";
    QTest::newRow("image added before the shown one") << QStringList{"a", "c"} << 1 << QStringList{"a", "b", "c"}
            << true << 2 << "c";
    QTest::newRow("shown image removed") << QStringList{"a", "b", "c"} << 1 << QStringList{"a", "c"}
                                         << true << 1 << "c";
    QTest::newRow("shown last image removed") << QStringList{"a", "b", "c"} << 2 << QStringList{"a", "b"}
            << true << 1 << "b";
    QTest::newRow("unchanged") << QStringList{"a", "b"} << 1 << QStringList{"a", "b"} << false << 1 << "b";
    QTest::newRow("all removed") << QStringList{"a", "b"} << 1 << QStringList{} << true << 0 << "";
    QTest::newRow("first scan finds images") << QStringList{} << 0 << QStringList{"a", "b"} << true << 0 << "a";
}

void TestBlinkList::testUpdate()
{
    QFETCH(QStringList, files);
    QFETCH(int, current);
    QFETCH(QStringList, newFiles);
    QFETCH(bool, changed);
    QFETCH(int, newCurrent);
    QFETCH(QString, newCurrentFile);

    BlinkList list;
    list.setFiles(files, current);
    QCOMPARE(list.current(), current);
    QCOMPARE(list.update(newFiles), changed);
    QCOMPARE(list.files(), newFiles);
    QCOMPARE(list.current(), newCurrent);
    QCOMPARE(list.currentFile(), newCurrentFile);
}

void TestBlinkList::testUpdateKeepsKnownYoungFiles()
{
    BlinkList list;
    list.setFiles({"/t/a.fits", "/t/b.fits"}, 1);

    // b.fits was saved again (young now): it stays, and stays the shown one. The new young c.fits waits.
    BlinkList::ScanResult scan;
    scan.files = QStringList{"/t/a.fits"};
    scan.youngFiles = QStringList{"/t/c.fits", "/t/b.fits"};
    QVERIFY(!list.update(scan));
    QCOMPARE(list.files(), QStringList({"/t/a.fits", "/t/b.fits"}));
    QCOMPARE(list.currentFile(), QString("/t/b.fits"));

    // A new complete image is added in sorted order, the kept young one included
    scan.files = QStringList{"/t/a.fits", "/t/d.fits"};
    scan.youngFiles = QStringList{"/t/b.fits"};
    QVERIFY(list.update(scan));
    QCOMPARE(list.files(), QStringList({"/t/a.fits", "/t/b.fits", "/t/d.fits"}));
    QCOMPARE(list.currentFile(), QString("/t/b.fits"));
}

void TestBlinkList::testRemoveCurrent()
{
    BlinkList list;
    list.setFiles({"a", "b", "c"}, 1);

    list.removeCurrent();
    QCOMPARE(list.files(), QStringList({"a", "c"}));
    QCOMPARE(list.currentFile(), QString("c"));

    // Removing the last one shows the one before it
    list.removeCurrent();
    QCOMPARE(list.files(), QStringList({"a"}));
    QCOMPARE(list.currentFile(), QString("a"));

    list.removeCurrent();
    QVERIFY(list.isEmpty());
    QCOMPARE(list.current(), 0);
    QCOMPARE(list.currentFile(), QString());

    // Nothing left to remove
    list.removeCurrent();
    QVERIFY(list.isEmpty());
}

void TestBlinkList::testStepIndex_data()
{
    QTest::addColumn<int>("count");
    QTest::addColumn<int>("current");
    QTest::addColumn<int>("steps");
    QTest::addColumn<int>("index");

    QTest::newRow("next") << 3 << 0 << 1 << 1;
    QTest::newRow("previous") << 3 << 2 << -1 << 1;
    QTest::newRow("next wraps to the first") << 3 << 2 << 1 << 0;
    QTest::newRow("previous wraps to the last") << 3 << 0 << -1 << 2;
    QTest::newRow("several steps") << 3 << 0 << 4 << 1;
    QTest::newRow("several steps back") << 3 << 0 << -4 << 2;
    QTest::newRow("single image") << 1 << 0 << 1 << 0;
    QTest::newRow("empty") << 0 << 0 << 1 << -1;
}

void TestBlinkList::testStepIndex()
{
    QFETCH(int, count);
    QFETCH(int, current);
    QFETCH(int, steps);
    QFETCH(int, index);

    QStringList files;
    for (int i = 0; i < count; ++i)
        files << QString("img_%1").arg(i);

    BlinkList list;
    list.setFiles(files, current);
    QCOMPARE(list.stepIndex(steps), index);
}

QTEST_GUILESS_MAIN(TestBlinkList)

#include "testblinklist.moc"
