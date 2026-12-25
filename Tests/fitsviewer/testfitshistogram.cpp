/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "fitsviewer/fitsdata.h"
#include "fitsviewer/fitshistogrameditor.h"
#include "fitsviewer/fitshistogramview.h"
#include "Options.h"

#include "../testhelpers.h"

#include <QPointer>
#include <QSignalSpy>
#include <QTest>

/**
 * @brief The histogram widgets' connections to the image they show.
 *
 * The image (FITSData) is shared: the FITS Viewer tab, Ekos and the histogram all hold it, and it can
 * outlive the histogram. Each call to setImageData() connected the image's dataChanged signal to a lambda
 * on the widget, with no context object, and never removed it. So the connections piled up when the same
 * image was set again (the histogram was rebuilt once for each), and a dataChanged after the widget was
 * deleted ran the lambda on the deleted widget (AddressSanitizer: heap-use-after-free).
 */
class TestFITSHistogram : public QObject
{
        Q_OBJECT

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void testViewRebuildsOnceAfterRepeatedSet();
        void testViewDeletedBeforeImage();
        void testEditorDeletedBeforeImage();
        void testViewFollowsOnlyTheLatestImage();

    private:
        QSharedPointer<FITSData> loadImage();
};

void TestFITSHistogram::initTestCase()
{
    KTEST_BEGIN();
    // The view rebuilds the histogram from the image data only when it is linear.
    Options::setNonLinearHistogram(false);
}

void TestFITSHistogram::cleanupTestCase()
{
    KTEST_END();
}

QSharedPointer<FITSData> TestFITSHistogram::loadImage()
{
    const QString file = QFINDTESTDATA("m47_sim_stars.fits");
    if (file.isEmpty())
        return {};

    QSharedPointer<FITSData> data(new FITSData(FITS_NORMAL));
    QFuture<bool> worker = data->loadFromFile(file);
    worker.waitForFinished();
    if (!worker.result())
        return {};
    return data;
}

// Setting the same image again, as each FITS Viewer reload of the tab does, must not add a connection.
void TestFITSHistogram::testViewRebuildsOnceAfterRepeatedSet()
{
    QSharedPointer<FITSData> data = loadImage();
    QVERIFY(data);

    FITSHistogramView view;
    view.setImageData(data);
    view.setImageData(data);
    view.setImageData(data);

    QSignalSpy rebuilt(data.data(), &FITSData::histogramReady);
    Q_EMIT data->dataChanged();
    QCOMPARE(rebuilt.count(), 1);
}

void TestFITSHistogram::testViewDeletedBeforeImage()
{
    QSharedPointer<FITSData> data = loadImage();
    QVERIFY(data);

    QPointer<FITSHistogramView> view(new FITSHistogramView());
    view->setImageData(data);
    delete view;
    QVERIFY(view.isNull());

    QSignalSpy rebuilt(data.data(), &FITSData::histogramReady);
    Q_EMIT data->dataChanged();
    QCOMPARE(rebuilt.count(), 0);
}

void TestFITSHistogram::testEditorDeletedBeforeImage()
{
    QSharedPointer<FITSData> data = loadImage();
    QVERIFY(data);

    QPointer<FITSHistogramEditor> editor(new FITSHistogramEditor(nullptr));
    editor->setImageData(data);
    delete editor;
    QVERIFY(editor.isNull());

    QSignalSpy rebuilt(data.data(), &FITSData::histogramReady);
    Q_EMIT data->dataChanged();
    QCOMPARE(rebuilt.count(), 0);
}

// After a new image is set, a change to the previous one is no reason to rebuild the histogram.
void TestFITSHistogram::testViewFollowsOnlyTheLatestImage()
{
    QSharedPointer<FITSData> first = loadImage();
    QSharedPointer<FITSData> second = loadImage();
    QVERIFY(first);
    QVERIFY(second);

    FITSHistogramView view;
    view.setImageData(first);
    view.setImageData(second);

    QSignalSpy rebuiltFirst(first.data(), &FITSData::histogramReady);
    QSignalSpy rebuiltSecond(second.data(), &FITSData::histogramReady);
    Q_EMIT first->dataChanged();
    QCOMPARE(rebuiltFirst.count(), 0);
    QCOMPARE(rebuiltSecond.count(), 0);

    Q_EMIT second->dataChanged();
    QCOMPARE(rebuiltSecond.count(), 1);
}

QTEST_MAIN(TestFITSHistogram)

#include "testfitshistogram.moc"
