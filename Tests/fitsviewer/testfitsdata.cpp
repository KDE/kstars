/*  KStars tests
    SPDX-FileCopyrightText: 2020 Eric Dejouhanet <eric.dejouhanet@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtTest/QTest>
#else
#include <QTest>
#endif

#include <memory>
#include <random>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include "testfitsdata.h"
#include "kstars_test_macros.h"
#include "Options.h"
#include "auxiliary/robuststatistics.h"
#include "ekos/auxiliary/solverutils.h"
#include "ekos/auxiliary/stellarsolverprofile.h"
#include "fitsviewer/fpack.h"
#include "fitsviewer/pipeline/stackcontroller.h"
#include "fitsviewer/pipeline/masterbuilder.h"
#include "fitsviewer/pipeline/cropoperation.h"
#include "fitsviewer/pipeline/autostretch.h"
#include "fitsviewer/pipeline/curveoperation.h"
#include "fitsviewer/pipeline/saturationoperation.h"
#include "fitsviewer/pipeline/contrastoperation.h"
#include "fitsviewer/pipeline/channelblendoperation.h"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <QSignalSpy>
#include <fitsio.h>
#include <wcs.h>
#include "config-kstars.h"
#ifdef HAVE_XISF
#include <libxisf.h>
#endif

Q_DECLARE_METATYPE(FITSMode);

// Writes a minimal single-channel 16-bit FITS file of constant `value`, with an optional
// rectangular region overridden to `outlierValue` (defaults to a single pixel) — used to
// build synthetic calibration-sub folders for testMasterBuilder() without depending on
// real camera fixture files.
static bool writeSyntheticFrame(const QString &path, int width, int height, uint16_t value,
                                int outlierRow = -1, int outlierCol = -1, uint16_t outlierValue = 0,
                                int outlierHeight = 1, int outlierWidth = 1)
{
    fitsfile *fptr = nullptr;
    int status = 0;
    long naxes[2] = { width, height };

    // fits_create_diskfile() passes the filename straight to fopen() — the "!"
    // clobber-prefix convention only applies to fits_create_file()'s extended filename
    // syntax, so remove any pre-existing file explicitly instead.
    QFile::remove(path);
    QByteArray pathBytes = path.toLocal8Bit();
    if (fits_create_diskfile(&fptr, pathBytes.constData(), &status))
        return false;
    if (fits_create_img(fptr, USHORT_IMG, 2, naxes, &status))
    {
        fits_close_file(fptr, &status);
        return false;
    }

    std::vector<uint16_t> pixels(static_cast<size_t>(width) * height, value);
    if (outlierRow >= 0 && outlierCol >= 0)
    {
        for (int r = outlierRow; r < outlierRow + outlierHeight && r < height; r++)
            for (int c = outlierCol; c < outlierCol + outlierWidth && c < width; c++)
                pixels[static_cast<size_t>(r) * width + c] = outlierValue;
    }

    // cfitsio's USHORT_IMG datatype expects signed-short-biased data via TUSHORT, which
    // handles the bias internally when writing unsigned pixel values directly.
    fits_write_img(fptr, TUSHORT, 1, pixels.size(), pixels.data(), &status);
    fits_close_file(fptr, &status);
    return status == 0;
}

// Writes a 16-bit raw colour (Bayer) frame: every photosite of a colour reads `red`, `green` or `blue`,
// laid out as `pattern`, with FRAME (or IMAGETYP) set to `frameType` when it is not empty.
static bool writeBayerFrame(const QString &path, int width, int height, const QString &pattern, uint16_t red,
                            uint16_t green, uint16_t blue, const QString &frameType, const char *frameKey = "FRAME")
{
    fitsfile *fptr = nullptr;
    int status = 0;
    long naxes[2] = { width, height };
    QFile::remove(path);
    QByteArray pathBytes = path.toLocal8Bit();
    if (fits_create_diskfile(&fptr, pathBytes.constData(), &status))
        return false;
    fits_create_img(fptr, USHORT_IMG, 2, naxes, &status);

    std::vector<uint16_t> pixels(static_cast<size_t>(width) * height);
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
        {
            const QChar colour = pattern.at((y % 2) * 2 + (x % 2));
            pixels[static_cast<size_t>(y) * width + x] = colour == 'R' ? red : (colour == 'G' ? green : blue);
        }
    fits_write_img(fptr, TUSHORT, 1, pixels.size(), pixels.data(), &status);

    QByteArray patternBytes = pattern.toLatin1();
    fits_update_key(fptr, TSTRING, "BAYERPAT", patternBytes.data(), "Bayer pattern", &status);
    int zero = 0;
    fits_update_key(fptr, TINT, "XBAYROFF", &zero, "X offset of Bayer array", &status);
    fits_update_key(fptr, TINT, "YBAYROFF", &zero, "Y offset of Bayer array", &status);
    if (!frameType.isEmpty())
    {
        QByteArray typeBytes = frameType.toLatin1();
        fits_update_key(fptr, TSTRING, frameKey, typeBytes.data(), "Frame Type", &status);
    }
    fits_close_file(fptr, &status);
    return status == 0;
}

// Writes `channels` planes of width x height pixels as a FITS image of type `bitpix` (USHORT_IMG or FLOAT_IMG)
// from `pixels` (planar, converted with cfitsio's `datatype`).
template <typename T>
static bool writeImage(const QString &path, int bitpix, int datatype, int width, int height, int channels,
                       std::vector<T> &pixels)
{
    fitsfile *fptr = nullptr;
    int status = 0;
    long naxes[3] = { width, height, channels };
    QFile::remove(path);
    QByteArray pathBytes = path.toLocal8Bit();
    if (fits_create_diskfile(&fptr, pathBytes.constData(), &status))
        return false;
    fits_create_img(fptr, bitpix, channels > 1 ? 3 : 2, naxes, &status);
    fits_write_img(fptr, datatype, 1, pixels.size(), pixels.data(), &status);
    fits_close_file(fptr, &status);
    return status == 0;
}

// A planar 16-bit cube of `planes` planes, every pixel of plane c set to 1000 * (c + 1)
static std::vector<uint16_t> cubePixels(int width, int height, int planes)
{
    const size_t plane = static_cast<size_t>(width) * height;
    std::vector<uint16_t> pixels(plane * planes);
    for (int c = 0; c < planes; c++)
        std::fill(pixels.begin() + c * plane, pixels.begin() + (c + 1) * plane, static_cast<uint16_t>(1000 * (c + 1)));
    return pixels;
}

#ifdef HAVE_XISF
// Writes a planar 16-bit XISF image of `planes` channels from `pixels`
static bool writeXISFImage(const QString &path, int width, int height, int planes, const std::vector<uint16_t> &pixels)
{
    try
    {
        LibXISF::Image image(width, height, planes, LibXISF::Image::UInt16,
                             planes == 3 ? LibXISF::Image::RGB : LibXISF::Image::Gray);
        if (image.imageDataSize() != pixels.size() * sizeof(uint16_t))
            return false;
        std::memcpy(image.imageData(), pixels.data(), image.imageDataSize());
        LibXISF::XISFWriter writer;
        writer.writeImage(image);
        writer.save(path.toStdString());
    }
    catch (LibXISF::Error &)
    {
        return false;
    }
    return true;
}
#endif

// The exact median of a sample (mean of the two middle values for an even count)
static double exactMedian(std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    const size_t n = values.size();
    return n % 2 ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) / 2.0;
}

TestFitsData::TestFitsData(QObject *parent) : QObject(parent)
{
}

void TestFitsData::initTestCase()
{
    Options::setStellarSolverPartition(true);
}

void TestFitsData::cleanupTestCase()
{
}

void TestFitsData::init()
{

}

void TestFitsData::cleanup()
{

}

void TestFitsData::testComputeHFR_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QTest::addColumn<QString>("NAME");
    QTest::addColumn<FITSMode>("MODE");
    QTest::addColumn<int>("NSTARS");
    QTest::addColumn<double>("HFR");

    // Normal HFR differs from focusHFR, in that the 'quickHFR' setting
    // defaults to true, so only the 25% in the center of the image
    // will have stars detected and HFRs computed. 'quickHFR' does not apply
    // to FITS_FOCUS images, only to FITS_NORMAL images.

    // Normal HFR tests
    QTest::newRow("NGC4535-1-FOCUS") << "ngc4535-autofocus1.fits" << FITS_FOCUS << 11 << 3.92;
    QTest::newRow("NGC4535-2-FOCUS") << "ngc4535-autofocus2.fits" << FITS_FOCUS << 17 << 2.13;
    QTest::newRow("NGC4535-3-FOCUS") << "ngc4535-autofocus3.fits" << FITS_FOCUS << 126 << 1.254911;

    // Focus HFR tests
    QTest::newRow("NGC4535-1-NORMAL") << "ngc4535-autofocus1.fits" << FITS_NORMAL << 3 << 3.17;
    QTest::newRow("NGC4535-2-NORMAL") << "ngc4535-autofocus2.fits" << FITS_NORMAL << 4 << 1.99;
    QTest::newRow("NGC4535-3-NORMAL") << "ngc4535-autofocus3.fits" << FITS_NORMAL << 30 << 1.22;
#endif
}

void TestFitsData::testComputeHFR()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QFETCH(QString, NAME);
    QFETCH(FITSMode, MODE);
    QFETCH(int, NSTARS);
    QFETCH(double, HFR);

    if(!QFile::exists(NAME))
        QSKIP("Skipping load test because of missing fixture");

    std::unique_ptr<FITSData> d(new FITSData(MODE));
    QVERIFY(d != nullptr);

    QFuture<bool> worker = d->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 60000);
    QVERIFY(worker.result());

    worker = d->findStars(ALGORITHM_SEP);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY(worker.result());

    const int detectedStars = d->getDetectedStars();
    const int starCenters = d->getStarCenters().count();
    QVERIFY2(std::abs(detectedStars - NSTARS) <= 2,
             qPrintable(QString("Detected stars %1 outside expected %2±2").arg(detectedStars).arg(NSTARS)));
    QVERIFY2(std::abs(starCenters - NSTARS) <= 2,
             qPrintable(QString("Star centers %1 outside expected %2±2").arg(starCenters).arg(NSTARS)));
    QVERIFY2(std::abs(d->getHFR() - HFR) <= 0.1,
             qPrintable(QString("HFR expected(measured): %1(%2)").arg(HFR).arg(d->getHFR())));
#endif
}

void TestFitsData::testBahtinovFocusHFR_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QTest::addColumn<QString>("NAME");
    QTest::addColumn<FITSMode>("MODE");
    QTest::addColumn<int>("NSTARS");
    QTest::addColumn<double>("HFR");

    QTest::newRow("BAHTINOV-1-NORMAL") << "bahtinov-focus.fits" << FITS_NORMAL << 1 << 1.544;
#endif
}

void TestFitsData::testBahtinovFocusHFR()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QFETCH(QString, NAME);
    QFETCH(FITSMode, MODE);
    QFETCH(int, NSTARS);
    QFETCH(double, HFR);

    if(!QFile::exists(NAME))
        QSKIP("Skipping load test because of missing fixture");

    std::unique_ptr<FITSData> d(new FITSData(MODE));
    QVERIFY(d != nullptr);

    QFuture<bool> worker = d->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY(worker.result());

    // The bahtinov algorithm depends on which star is selected and number of average rows - not sure how to fiddle with that yet
    const QRect trackingBox(204, 240, 128, 128);

    d->findStars(ALGORITHM_BAHTINOV, trackingBox).waitForFinished();
    QCOMPARE(d->getDetectedStars(), NSTARS);
    QCOMPARE(d->getStarCenters().count(), 1);
    QVERIFY(std::abs(d->getHFR() - HFR) < 0.01);
#endif
}

void TestFitsData::initGenericDataFixture()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QTest::addColumn<QString>("NAME");
    QTest::addColumn<FITSMode>("MODE");

    // Star count
    QTest::addColumn<int>("NSTARS_CENTROID");
    QTest::addColumn<int>("NSTARS_STELLARSOLVER");

    // HFRs using variouls methods
    QTest::addColumn<double>("HFR_CENTROID");
    QTest::addColumn<double>("HFR_GRADIENT");
    QTest::addColumn<double>("HFR_THRESHOLD");
    QTest::addColumn<double>("HFR_STELLARSOLVER");

    // Statistics
    QTest::addColumn<double>("ADU");
    QTest::addColumn<double>("MEAN");
    QTest::addColumn<double>("STDDEV");
    QTest::addColumn<double>("SNR");
    QTest::addColumn<long>("MAXIMUM");
    QTest::addColumn<long>("MINIMUM");
    QTest::addColumn<double>("MEDIAN");

    // This tracking box should detect a single centered star using SEP
    QTest::addColumn<QRect>("TRACKING_BOX");

    QTest::newRow("M47-1-NORMAL")
            << "m47_sim_stars.fits"
            << FITS_NORMAL
            << 80       // Stars found with the Centroid detection
            << 104      // Stars found with the StellarSolver detection - default profile limits count
            << 1.49     // HFR found with the Centroid detection
            << 1.482291 // HFR found with the Gradient detection
            << 0.0      // HFR found with the Threshold detection - not used
            << 1.482291 // HFR found with the StellarSolver detection
            << 41.08    // ADU
            << 41.08    // Mean
            << 360.2932 // StdDev
            << 0.114    // SNR
            << 57832L   // Max
            << 21L      // Min
            << 31.0     // Median
            << QRect(591 - 16 / 2, 482 - 16 / 2, 16, 16);
#endif
}

void TestFitsData::testLoadFits_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    initGenericDataFixture();
#endif
}

void TestFitsData::testLoadFits()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QFETCH(QString, NAME);
    QFETCH(FITSMode, MODE);
    QFETCH(int, NSTARS_CENTROID);
    QFETCH(int, NSTARS_STELLARSOLVER);
    QFETCH(double, HFR_CENTROID);
    QFETCH(double, HFR_GRADIENT);
    QFETCH(double, HFR_THRESHOLD);
    Q_UNUSED(HFR_THRESHOLD);
    QFETCH(double, HFR_STELLARSOLVER);
    QFETCH(double, ADU);
    QFETCH(double, MEAN);
    QFETCH(double, STDDEV);
    QFETCH(double, SNR);
    QFETCH(long, MAXIMUM);
    QFETCH(long, MINIMUM);
    QFETCH(double, MEDIAN);
    QFETCH(QRect, TRACKING_BOX);

    if(!QFile::exists(NAME))
        QSKIP("Skipping load test because of missing fixture");

    std::unique_ptr<FITSData> fd(new FITSData(MODE));
    QVERIFY(fd != nullptr);

    QFuture<bool> worker = fd->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY(worker.result());

    // Statistics computation
    QVERIFY(std::abs(fd->getADU() - ADU) < 0.01);
    QVERIFY(std::abs(fd->getMean() - MEAN) < 0.01);
    fprintf(stderr, "%f vs %f (%f\n", fd->getStdDev(), STDDEV, std::abs(fd->getStdDev() - STDDEV));
    QVERIFY(std::abs(fd->getStdDev() - STDDEV) < 0.01);
    QVERIFY(std::abs(fd->getSNR() - SNR) < 0.001);

    // Minmax
    QCOMPARE((long)fd->getMax(), MAXIMUM);
    QCOMPARE((long)fd->getMin(), MINIMUM);

    QVERIFY(std::abs(fd->getMedian() - MEDIAN) < 0.01);

    // Without searching for stars, there are no stars found
    QCOMPARE(fd->getStarCenters().count(), 0);
    QCOMPARE(fd->getHFR(), -1.0);

    // Default algorithm is centroid, 80 stars with 1.495 as HFR
    fd->findStars().waitForFinished();
    QCOMPARE(fd->getDetectedStars(), NSTARS_CENTROID);
    QCOMPARE(fd->getStarCenters().count(), NSTARS_CENTROID);
    QVERIFY(std::abs(fd->getHFR() - HFR_CENTROID) < 0.01);

    // With the centroid algorithm, 80 stars with MEAN HFR 1.495
    fd->findStars(ALGORITHM_CENTROID).waitForFinished();
    QCOMPARE(fd->getDetectedStars(), NSTARS_CENTROID);
    QCOMPARE(fd->getStarCenters().count(), NSTARS_CENTROID);
    QVERIFY(std::abs(fd->getHFR() - HFR_CENTROID) < 0.01);

    // With the gradient algorithm, one single star found with HFR 1.801
    fd->findStars(ALGORITHM_GRADIENT).waitForFinished();
    QCOMPARE(fd->getDetectedStars(), 1);
    QCOMPARE(fd->getStarCenters().count(), 1);
    QVERIFY(std::abs(fd->getHFR() - HFR_GRADIENT) < 0.01);

    // The threshold algorithm depends on a global option - skip until we know how to fiddle with that
    //QCOMPARE(fd->findStars(ALGORITHM_THRESHOLD), -1);
    //QCOMPARE(fd->getDetectedStars(), 0);
    //QCOMPARE(fd->getStarCenters().count(), 0);
    //QCOMPARE(fd->getHFR(), -1.0);

    // With the SEP algorithm, 100 stars with MEAN HFR 2.08
    fd->findStars(ALGORITHM_SEP).waitForFinished();
    const int sepDetectedStars = fd->getDetectedStars();
    const int sepStarCenters = fd->getStarCenters().count();
    QVERIFY2(std::abs(sepDetectedStars - NSTARS_STELLARSOLVER) <= 2,
             qPrintable(QString("SEP detected stars %1 outside expected %2±2")
                        .arg(sepDetectedStars).arg(NSTARS_STELLARSOLVER)));
    QVERIFY2(std::abs(sepStarCenters - NSTARS_STELLARSOLVER) <= 2,
             qPrintable(QString("SEP star centers %1 outside expected %2±2")
                        .arg(sepStarCenters).arg(NSTARS_STELLARSOLVER)));
    QVERIFY(std::abs(fd->getHFR() - HFR_STELLARSOLVER) < 0.1);

    // Test the SEP algorithm with a tracking box, as used by the internal guider and subframe focus.
    fd->findStars(ALGORITHM_SEP, TRACKING_BOX).waitForFinished();
    auto centers = fd->getStarCenters();
    QCOMPARE(centers.count(), 1);
    // QWARN(QString("Center    %1,%2").arg(centers[0]->x).arg(centers[0]->y).toStdString().c_str());
    // QWARN(QString("TB Center %1,%2").arg(TRACKING_BOX.center().x()).arg(TRACKING_BOX.center().y()).toStdString().c_str());
    QVERIFY(std::abs(centers[0]->x - TRACKING_BOX.center().x()) <= 5);
    QVERIFY(std::abs(centers[0]->y - TRACKING_BOX.center().y()) <= 5);
#endif
}

void TestFitsData::testLoadCompressedFits_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QTest::addColumn<QString>("NAME");
    QTest::newRow("M47-1-COMPRESSED") << "m47_sim_stars.fits";
#endif
}

void TestFitsData::testLoadCompressedFits()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QFETCH(QString, NAME);

    if (!QFile::exists(NAME))
        QSKIP("Skipping compressed load test because of missing fixture");

    std::unique_ptr<FITSData> uncompressed(new FITSData(FITS_NORMAL));
    QVERIFY(uncompressed != nullptr);

    QFuture<bool> worker = uncompressed->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY2(worker.result(), qPrintable(uncompressed->getLastError()));

    QTemporaryDir compressedDir;
    QVERIFY(compressedDir.isValid());

    const QString sourceFits = QFileInfo(NAME).absoluteFilePath();
    const QString compressedFits = compressedDir.filePath(QString("%1.fits.fz").arg(QFileInfo(NAME).baseName()));

    fpstate fpvar;
    QCOMPARE(fp_init(&fpvar), 0);

    int isLossless = 0;
    QByteArray sourcePath = QFile::encodeName(sourceFits);
    QByteArray compressedPath = QFile::encodeName(compressedFits);
    QVERIFY2(fp_pack(sourcePath.data(), compressedPath.data(), fpvar, &isLossless) == 0,
             qPrintable(QString("Failed to create compressed FITS fixture from %1").arg(sourceFits)));
    QVERIFY(QFile::exists(compressedFits));

    std::unique_ptr<FITSData> compressed(new FITSData(FITS_NORMAL));
    QVERIFY(compressed != nullptr);

    worker = compressed->loadFromFile(compressedFits);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY2(worker.result(), qPrintable(compressed->getLastError()));

    QVERIFY(compressed->isCompressed());
    QCOMPARE(compressed->width(), uncompressed->width());
    QCOMPARE(compressed->height(), uncompressed->height());
    QCOMPARE(compressed->channels(), uncompressed->channels());
    QVERIFY(std::abs(compressed->getMean() - uncompressed->getMean()) < 0.01);
    QVERIFY(std::abs(compressed->getStdDev() - uncompressed->getStdDev()) < 0.01);
#endif
}

void TestFitsData::testHeaderWithSlashes()
{
    const QString fitsFile = "header_with_slashes.fits";
    if (!QFile::exists(fitsFile))
        QSKIP("Skipping test because of missing fixture header_with_slashes.fits");

    std::unique_ptr<FITSData> fd(new FITSData());
    QVERIFY(fd != nullptr);

    QFuture<bool> worker = fd->loadFromFile(fitsFile);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 5000);
    QVERIFY2(worker.result(), qPrintable(fd->getLastError()));

    QVariant slashVal;
    QVERIFY(fd->getRecordValue("SLASHVAL", slashVal));
    QCOMPARE(slashVal.toString(), QString("string w/ a slash"));

    QVariant slashCom;
    QVERIFY(fd->getRecordValue("SLASHCOM", slashCom));
    QCOMPARE(slashCom.toString(), QString("no slash here"));

    bool foundSlashVal = false;
    bool foundSlashCom = false;
    bool foundBothSlsh = false;
    for (const auto &rec : fd->getRecords())
    {
        if (rec.key == "SLASHVAL")
        {
            foundSlashVal = true;
            QCOMPARE(rec.value.toString(), QString("string w/ a slash"));
            QCOMPARE(rec.comment, QString("no slash here"));
        }
        else if (rec.key == "SLASHCOM")
        {
            foundSlashCom = true;
            QCOMPARE(rec.value.toString(), QString("no slash here"));
            QCOMPARE(rec.comment, QString("comment w/ a slash"));
        }
        else if (rec.key == "BOTHSLSH")
        {
            foundBothSlsh = true;
            QCOMPARE(rec.value.toString(), QString("val / with / slash"));
            QCOMPARE(rec.comment, QString("comm / with / slash"));
        }
    }
    QVERIFY(foundSlashVal);
    QVERIFY(foundSlashCom);
    QVERIFY(foundBothSlsh);
}

void TestFitsData::testCentroidAlgorithmBenchmark_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    initGenericDataFixture();
#endif
}

void TestFitsData::testCentroidAlgorithmBenchmark()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QFETCH(QString, NAME);

    if(!QFile::exists(NAME))
        QSKIP("Skipping load test because of missing fixture");

    std::unique_ptr<FITSData> d(new FITSData());
    QVERIFY(d != nullptr);

    QFuture<bool> worker = d->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY(worker.result());

    QBENCHMARK { d->findStars(ALGORITHM_CENTROID).waitForFinished(); }
#endif
}

void TestFitsData::testGradientAlgorithmBenchmark_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    initGenericDataFixture();
#endif
}

void TestFitsData::testGradientAlgorithmBenchmark()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QFETCH(QString, NAME);

    if(!QFile::exists(NAME))
        QSKIP("Skipping load test because of missing fixture");

    std::unique_ptr<FITSData> d(new FITSData());
    QVERIFY(d != nullptr);

    QFuture<bool> worker = d->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY(worker.result());

    QBENCHMARK { d->findStars(ALGORITHM_GRADIENT).waitForFinished(); }
#endif
}

void TestFitsData::testThresholdAlgorithmBenchmark_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    initGenericDataFixture();
#endif
}

void TestFitsData::testThresholdAlgorithmBenchmark()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QSKIP("Skipping benchmark of Threshold Algorithm, which requires fiddling with a global option");

    QFETCH(QString, NAME);

    if(!QFile::exists(NAME))
        QSKIP("Skipping load test because of missing fixture");

    std::unique_ptr<FITSData> d(new FITSData());
    QVERIFY(d != nullptr);

    QFuture<bool> worker = d->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY(worker.result());

    QBENCHMARK { d->findStars(ALGORITHM_THRESHOLD).waitForFinished(); }
#endif
}

void TestFitsData::testSEPAlgorithmBenchmark_data()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    initGenericDataFixture();
#endif
}

void TestFitsData::testSEPAlgorithmBenchmark()
{
#if QT_VERSION < 0x050900
    QSKIP("Skipping fixture-based test on old QT version.");
#else
    QFETCH(QString, NAME);

    if(!QFile::exists(NAME))
        QSKIP("Skipping load test because of missing fixture");

    std::unique_ptr<FITSData> d(new FITSData());
    QVERIFY(d != nullptr);

    QFuture<bool> worker = d->loadFromFile(NAME);
    QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 10000);
    QVERIFY(worker.result());

    QBENCHMARK { d->findStars(ALGORITHM_SEP).waitForFinished(); }
#endif
}

QString SolverLoop::status() const
{
    return QString("%1/%2 %3% %4 %5")
           .arg(upto()).arg(repetitions).arg(upto() * 100.0 / repetitions, 2, 'f', 0)
           .arg(solver.get() && solver->isRunning() ? " running" : "")
           .arg(done() ? " Done" : "");
}

SolverLoop::SolverLoop(const QVector<QString> &files, const QString &dir, bool isDetecting, int numReps)
{
    filenames = files;
    repetitions = numReps;
    directory = dir;
    detecting = isDetecting;

    // Preload the images.
    for (const QString &fname : files)
    {
        images.push_back(QSharedPointer<FITSData>(new FITSData));
        images.back().get()->loadFromFile(QString("%1/%2").arg(dir, fname)).waitForFinished();
    }
}

void SolverLoop::start()
{
    startDetect(numDetects % filenames.size());
}

bool SolverLoop::done() const
{
    return numDetects >= repetitions;
}

int SolverLoop::upto() const
{
    return numDetects;
}

void SolverLoop::timeout()
{
    qInfo() << QString("timed out on %1 %2 !!!!!!!!!!!!!!!!!!!!!").arg(currentIndex).arg(filenames[currentIndex]);
    if (detecting)
        watcher.cancel();
    else
        solver->abort();

    startDetect(currentIndex);
}

void SolverLoop::solverDone(bool timedOut, bool success, const FITSImage::Solution &solution,
                            double elapsedSeconds)
{
    disconnect(&timer, &QTimer::timeout, this, &SolverLoop::timeout);
    timer.stop();
    disconnect(solver.get(), &SolverUtils::done, this, &SolverLoop::solverDone);

    const auto &filename = filenames[currentIndex];
    if (timedOut)
        qInfo() << QString("#%1: %2 Solver timed out: %3s").arg(numDetects).arg(filename).arg(elapsedSeconds, 0, 'f', 1);
    else if (!success)
        qInfo() << QString("#%1: %2 Solver failed: %3s").arg(numDetects).arg(filename).arg(elapsedSeconds, 0, 'f', 1);
    else
    {
        const double ra = solution.ra;
        const double dec = solution.dec;
        const double scale = solution.pixscale;
        qInfo() << QString("#%1: %2 Solver returned RA %3 DEC %4 Scale %5: %6s").arg(numDetects).arg(filename)
                .arg(ra, 6, 'f', 3).arg(dec, 6, 'f', 3).arg(scale).arg(elapsedSeconds, 4, 'f', 1);
    }

    if (++numDetects < repetitions)
        startDetect(numDetects % filenames.size());
}

void SolverLoop::randomTimeout()
{
    disconnect(&watcher, &QFutureWatcher<bool>::finished, this, &SolverLoop::detectFinished);
    disconnect(&watcher, &QFutureWatcher<bool>::canceled, this, &SolverLoop::detectFinished);
    disconnect(&randomAbortTimer, &QTimer::timeout, this, &SolverLoop::randomTimeout);
    disconnect(&timer, &QTimer::timeout, this, &SolverLoop::timeout);
    timer.stop();
    randomAbortTimer.stop();
    qInfo() << QString("#%1: %2 random timeout was %3s (%4s)").arg(numDetects).arg(filenames[currentIndex])
            .arg(thisRandomTimeout, 3, 'f', 3).arg(dTimer.elapsed() / 1000.0, 3, 'f', 3);
    thisImage.reset();
    if (++numDetects < repetitions)
    {
        startDetect(numDetects % filenames.size());
    }
}

void SolverLoop::detectFinished()
{
    disconnect(&timer, &QTimer::timeout, this, &SolverLoop::timeout);
    timer.stop();
    randomAbortTimer.stop();
    disconnect(&watcher, &QFutureWatcher<bool>::finished, this, &SolverLoop::detectFinished);
    disconnect(&watcher, &QFutureWatcher<bool>::canceled, this, &SolverLoop::detectFinished);
    bool result = watcher.result();
    if (result)
    {
        qInfo() << QString("#%1: %2 HFR %3 (%4s)").arg(numDetects).arg(filenames[currentIndex])
                .arg(thisImage->getHFR(), 4, 'f', 2).arg(dTimer.elapsed() / 1000.0, 3, 'f', 3);
        if (++numDetects < repetitions)
        {
            startDetect(numDetects % filenames.size());
        }
    }
    else
    {
        QFAIL("Detect failed");
    }
}

void SolverLoop::startDetect(int index)
{
    connect(&timer, &QTimer::timeout, this, &SolverLoop::timeout, Qt::UniqueConnection);
    timer.setSingleShot(true);
    timer.start(timeoutSecs * 1000);

    currentIndex = index;
    if (detecting)
    {
        thisImage.reset(new FITSData(images[currentIndex]));
        // detecting stars
        connect(&watcher, &QFutureWatcher<bool>::finished, this, &SolverLoop::detectFinished);
        connect(&watcher, &QFutureWatcher<bool>::canceled, this, &SolverLoop::detectFinished);

        if (randomAbortSecs > 0)
        {
            randomAbortTimer.setSingleShot(true);
            connect(&randomAbortTimer, &QTimer::timeout, this, &SolverLoop::randomTimeout, Qt::UniqueConnection);
            thisRandomTimeout = rand.generateDouble() * randomAbortSecs;
            randomAbortTimer.start(thisRandomTimeout * 1000);

        }
        dTimer.start();
        future = thisImage->findStars(ALGORITHM_SEP);
        watcher.setFuture(future);
    }
    else
    {
        // plate solving
        auto profiles = Ekos::getDefaultAlignOptionsProfiles();
        auto parameters = profiles.at(Options::solveOptionsProfile());

        // Double search radius
        Options::setSolverType(0); // Internal solver
        parameters.search_radius = parameters.search_radius * 2;
        solver.reset(new SolverUtils(parameters, 20), &QObject::deleteLater);
        connect(solver.get(), &SolverUtils::done, this, &SolverLoop::solverDone, Qt::UniqueConnection);
        solver->useScale(false, 0, 0);
        solver->usePosition(false, 0, 0);
        solver->runSolver(images[currentIndex]);
    }
}

static bool ensureIndexFiles()
{
    if (Options::astrometryIndexFolderList().isEmpty())
    {
        const QStringList candidates =
        {
            QDir::homePath() + "/Library/Application Support/kstars/astrometry",
            QDir::homePath() + "/.local/share/kstars/astrometry",
        };
        for (const auto &d : candidates)
            if (QDir(d).exists())
            {
                Options::setAstrometryIndexFolderList(QStringList() << d);
                break;
            }
    }
    return !Options::astrometryIndexFolderList().isEmpty();
}

// Parallel solver stress test. Runs concurrent star detection and plate
// solving loops. A failure would typically be a segv or deadlock.
//
// Set KSTARS_SOLVER_STRESS_ITERATIONS to control intensity (default: 50).
// For heavy stress testing:
//   KSTARS_SOLVER_STRESS_ITERATIONS=10000 QTEST_FUNCTION_TIMEOUT=1000000000 \
//     testfitsdata testParallelSolvers -maxwarnings 1000000
void TestFitsData::runParallelSolvers(int multiAlgoOverride)
{
    Options::setAutoDebayer(false);

    const QString probe = QFINDTESTDATA("ngc4535-autofocus1.fits");
    if (probe.isEmpty())
        QSKIP("Skipping parallel solver test -- missing fixture files");
    const QString dir = QFileInfo(probe).absolutePath();

    const QVector<QString> detectFiles1 =
    {
        "ngc4535-autofocus1.fits",
        "ngc4535-autofocus2.fits",
        "ngc4535-autofocus3.fits",
        "m47_sim_stars.fits",
    };
    const QVector<QString> detectFiles2 =
    {
        "m47_sim_stars.fits",
        "ngc4535-autofocus3.fits",
        "ngc4535-autofocus1.fits",
    };
    const QVector<QString> solveFiles =
    {
        "ngc4535-autofocus1.fits",
        "ngc4535-autofocus2.fits",
        "ngc4535-autofocus3.fits",
    };

    if (!ensureIndexFiles())
        QSKIP("No astrometry index files found -- skipping parallel solver test");

    if (multiAlgoOverride >= 0)
        SolverUtils::setMultiAlgorithmOverride(multiAlgoOverride);

    bool ok = false;
    int numIterations = qEnvironmentVariableIntValue("KSTARS_SOLVER_STRESS_ITERATIONS", &ok);
    if (!ok || numIterations <= 0)
        numIterations = 50;

    SolverLoop loop1(detectFiles1, dir, true, numIterations);
    loop1.setRandomAbort(1);

    SolverLoop loop2(detectFiles2, dir, true, numIterations);
    loop2.setRandomAbort(1);

    SolverLoop loop3(detectFiles1, dir, true, numIterations / 15);
    loop3.setRandomAbort(3);

    SolverLoop loop4(solveFiles, dir, false, numIterations / 50);

    SolverLoop loop5(solveFiles, dir, false, numIterations / 50);

    loop1.start();
    loop2.start();
    loop3.start();
    loop4.start();
    loop5.start();

    int iteration = 0;
    while(!loop1.done()
            || !loop2.done()
            || !loop3.done()
            || !loop4.done()
            || !loop5.done())
    {
        QTest::qWait(10);
        if (iteration++ % 400 == 0)
            qInfo() << QString("%1 -- %2 -- %3 -- %4 -- %5")
                    .arg(loop1.status())
                    .arg(loop2.status())
                    .arg(loop3.status())
                    .arg(loop4.status())
                    .arg(loop5.status());
    }

    qInfo() << QString("%1 -- %2 -- %3 -- %4 -- %5")
            .arg(loop1.status())
            .arg(loop2.status())
            .arg(loop3.status())
            .arg(loop4.status())
            .arg(loop5.status());

    qInfo() << QString("Done!");

    if (multiAlgoOverride >= 0)
        SolverUtils::clearMultiAlgorithmOverride();
}

void TestFitsData::testParallelSolvers()
{
    runParallelSolvers(-1);
}

void TestFitsData::testParallelSolversMultiScales()
{
    runParallelSolvers(MULTI_SCALES);
}

void TestFitsData::testParallelSolversMultiDepths()
{
    runParallelSolvers(MULTI_DEPTHS);
}

// Exercises StackController end-to-end (start -> stackReady, redoPostProcess ->
// stackReady again, cancel) without instantiating any FITSViewer/FITSTab/FITSView widget,
// confirming the LiveStacker engine (FITSData/FITSStack) is reusable on its own as a
// headless orchestration layer for the batch post-processing pipeline.
void TestFitsData::testStackController()
{
    if (!QFile::exists("ngc4535-autofocus1.fits"))
        QSKIP("Skipping test because of missing fixture");

    // Both subs come from the same fixture file (just copied twice) rather than two
    // different ngc4535-autofocusN.fits files, since those were captured at different
    // binning/ROI and have mismatched dimensions — irrelevant to what's being tested here
    // (that the engine runs end-to-end with no FITSViewer/FITSTab/FITSView involved).
    QTemporaryDir stackDir;
    QVERIFY(stackDir.isValid());
    QVERIFY(QFile::copy("ngc4535-autofocus1.fits", stackDir.filePath("sub1.fits")));
    QVERIFY(QFile::copy("ngc4535-autofocus1.fits", stackDir.filePath("sub2.fits")));

    StackController controller;
    QSignalSpy readySpy(&controller, &StackController::stackReady);
    QVERIFY(readySpy.isValid());

    StackData params {};
    params.calcSNR = false;
    params.alignMethod = StackAlignMethod::NONE;
    params.numInMem = 10;
    params.downscale = StackDownscale::NONE;
    params.weighting = StackFrameWeighting::EQUAL;
    params.normalization = StackNormalization::NONE;
    params.stackingMethod = StackingMethod::MEAN;
    params.lowSigma = 2.0;
    params.highSigma = 3.0;
    params.iterations = 1;
    params.kappa = 1.0;
    params.alpha = 1.0;
    params.sigma = 1.0;
    params.postProcessing.postProcess = false;
    params.postProcessing.sharpenKernal = 3;
    params.postProcessing.sharpenSigma = 1.0;
    params.postProcessing.PSFSigma = 1.0;

    controller.start(QStringList { stackDir.path() }, params);

    QVERIFY(readySpy.wait(60000));
    QVERIFY(controller.imageData() != nullptr);
    QVERIFY(!controller.imageData()->isStackedImageEmpty());

    // Re-run post processing (no GUI widget reads these parameters back — they come
    // straight from the caller, unlike FITSTab::getPPSettings()).
    StackPPData pp = params.postProcessing;
    pp.postProcess = true;
    pp.sharpenAmt = 0.1;
    readySpy.clear();
    controller.redoPostProcess(pp);
    QVERIFY(readySpy.wait(60000));
    QVERIFY(!controller.imageData()->isStackedImageEmpty());

    // §2 crop, wired through StackController -> FITSData::cropStack(). alignMethod is
    // NONE here (see params above) so there's no WCS to adjust — this exercises the
    // integration wrapper's no-WCS path; CropOperation::apply()'s WCS math itself is
    // covered directly (with a real synthetic wcsprm) by testCropOperation().
    const int croppedWidth = controller.imageData()->getStackStatistics().width / 2;
    const int croppedHeight = controller.imageData()->getStackStatistics().height / 2;
    QString cropError;
    QVERIFY2(controller.crop(QRect(0, 0, croppedWidth, croppedHeight), cropError), qPrintable(cropError));
    QCOMPARE(static_cast<int>(controller.imageData()->getStackStatistics().width), croppedWidth);
    QCOMPARE(static_cast<int>(controller.imageData()->getStackStatistics().height), croppedHeight);
    QVERIFY(!controller.imageData()->isStackedImageEmpty());

    // Should be a safe no-op after the stack has already completed.
    controller.cancel();
}

void TestFitsData::testStackControllerSolverProfile_data()
{
    QTest::addColumn<int>("storedIndex");
    QTest::addColumn<int>("expectedIndex");

    const int count = Ekos::getDefaultAlignOptionsProfiles().size();
    QTest::newRow("first") << 0 << 0;
    QTest::newRow("last") << count - 1 << count - 1;
    QTest::newRow("past end") << count << 0;
    QTest::newRow("far past end") << 100 << 0;
}

// Options::solveOptionsProfile() indexes the Align module's profile list, which can hold more
// profiles than the defaults StackController solves with. An out-of-range index must fall back
// to the first default profile instead of indexing the list out of range.
void TestFitsData::testStackControllerSolverProfile()
{
    QFETCH(int, storedIndex);
    QFETCH(int, expectedIndex);

    const uint savedIndex = Options::solveOptionsProfile();
    Options::setSolveOptionsProfile(static_cast<uint>(storedIndex));
    const SSolver::Parameters parameters = StackController::solverParameters();
    Options::setSolveOptionsProfile(savedIndex);

    QCOMPARE(parameters.listName, Ekos::getDefaultAlignOptionsProfiles().at(expectedIndex).listName);
}

// Stacks a fixed set of files through StackController (batch mode) with SIGMA and returns
// the combined image. Eight flat frames at 1000, 1100 ... 1700 ADU, so every pixel's
// correct stack is their mean.
static bool stackFlatFrames(const QString &dir, int numInMem, cv::Mat &result, int &readyCount,
                            int &batches, int &firstBatch)
{
    for (int i = 0; i < 8; i++)
        KVERIFY_SUB(writeSyntheticFrame(QDir(dir).filePath(QString("sub%1.fits").arg(i)), 16, 16, 1000 + 100 * i));

    StackController controller;
    QSignalSpy readySpy(&controller, &StackController::stackReady);
    StackData params {};
    params.calcSNR = false;
    params.alignMethod = StackAlignMethod::NONE;
    params.numInMem = numInMem;
    params.stackingMethod = StackingMethod::SIGMA;
    params.lowSigma = 2.0;
    params.highSigma = 3.0;
    params.rejectTrailedSubs = false;
    params.postProcessing.postProcess = false;
    controller.start(QStringList { dir }, params);

    KVERIFY_SUB(readySpy.wait(60000));
    KVERIFY_SUB(!controller.imageData()->isStackingActive());
    readyCount = readySpy.count();
    batches = controller.imageData()->stackBatchCount();
    firstBatch = controller.imageData()->stackFirstBatchSize();
    result = controller.imageData()->stackedImageMat().clone();
    return !result.empty();
}

// A SIGMA stack run in small batches must give the same result as one big batch. With 3
// or fewer subs in the first batch there are no clip bounds, and that batch used to be
// dropped as soon as the next one was folded in. The pipeline also used to report the
// session ready after the first batch, with a partial stack.
void TestFitsData::testBatchStackSmallFirstBatch()
{
    QTemporaryDir fullDir, batchedDir;
    QVERIFY(fullDir.isValid() && batchedDir.isValid());

    cv::Mat full, batched;
    int readyCount = 0, batches = 0, firstBatch = 0;
    QVERIFY(stackFlatFrames(fullDir.path(), 8, full, readyCount, batches, firstBatch));
    QCOMPARE(batches, 1);

    QVERIFY(stackFlatFrames(batchedDir.path(), 2, batched, readyCount, batches, firstBatch));
    QCOMPARE(readyCount, 1);
    QCOMPARE(batches, 4);
    QCOMPARE(firstBatch, 2);

    const double fullMean = cv::mean(full)[0];
    const double batchedMean = cv::mean(batched)[0];
    QVERIFY2(std::abs(batchedMean - fullMean) <= fullMean * 1e-4,
             qPrintable(QString("full-batch mean %1, 2-sub batches mean %2").arg(fullMean).arg(batchedMean)));
}

// A finished batch session frees its stacking state but keeps the linear stack, so
// redo_postprocess still works; eviction frees everything, and an adopted image
// brings the session back.
void TestFitsData::testBatchStackEviction()
{
    QTemporaryDir stackDir;
    QVERIFY(stackDir.isValid());
    for (int i = 0; i < 6; i++)
        QVERIFY(writeSyntheticFrame(stackDir.filePath(QString("sub%1.fits").arg(i)), 16, 16, 1000 + 100 * i));

    StackController controller;
    QSignalSpy readySpy(&controller, &StackController::stackReady);
    StackData params {};
    params.calcSNR = false;
    params.alignMethod = StackAlignMethod::NONE;
    params.numInMem = 0;
    params.stackingMethod = StackingMethod::SIGMA;
    params.rejectTrailedSubs = false;
    params.postProcessing.postProcess = false;
    controller.start(QStringList { stackDir.path() }, params);
    QVERIFY(readySpy.wait(60000));

    const auto data = controller.imageData();
    const double frameBytes = 16.0 * 16.0 * sizeof(float);
    const cv::Mat stacked = data->stackedImageMat().clone();
    QVERIFY(!stacked.empty());
    // Result, its FITS buffer (a little more than a frame, with the header) and the linear stack
    QVERIFY(data->residentStackBytes() >= 3 * frameBytes);
    QVERIFY(data->residentStackBytes() < 3 * frameBytes + 64 * 1024);

    StackPPData pp = params.postProcessing;
    pp.postProcess = true;
    pp.sharpenAmt = 0.1;
    readySpy.clear();
    controller.redoPostProcess(pp);
    QVERIFY(readySpy.wait(60000));
    QVERIFY(!data->isStackedImageEmpty());

    data->evictStackedImage();
    QVERIFY(data->stackedImageMat().empty());
    QVERIFY(data->isStackedImageEmpty());
    QCOMPARE(data->residentStackBytes(), 0.0);

    QString error;
    QVERIFY2(controller.adopt(stacked, error), qPrintable(error));
    QCOMPARE(cv::norm(data->stackedImageMat(), stacked, cv::NORM_INF), 0.0);
}

// An image that was never stacked holds only empty matrices. cv::Mat::elemSize() asserts on an empty matrix in
// builds without NDEBUG, so counting its bytes must not call it: EkosLive counts them for every session.
void TestFitsData::testResidentStackBytesWithoutStack()
{
    FITSData data(FITS_NORMAL);
    QVERIFY(data.stackedImageMat().empty());
    QCOMPARE(data.residentStackBytes(), 0.0);
}

// Exercises MasterBuilder against synthetic calibration
// subs: a dark-combine that must reject a single extreme outlier pixel via sigma-clipping
// (needs a realistic N — single-pass mean/stddev sigma-clipping is subject to a
// "masking" effect against small N, so this uses N=12, well above the ~10+ subs
// astrophotography stacking tools generally recommend for rejection to be meaningful),
// a flat-combine that must correct for per-frame illumination drift via median
// normalization before combining, and buildAndSave()'s FITS output round-trip.
void TestFitsData::testMasterBuilder()
{
    QTemporaryDir darkDir;
    QVERIFY(darkDir.isValid());
    const int width = 16, height = 16;
    const uint16_t baseline = 1000;
    for (int i = 0; i < 12; i++)
    {
        const QString path = darkDir.filePath(QString("dark%1.fits").arg(i));
        // Frame 0 carries one wildly out-of-family pixel at (5,5); every other frame (and
        // every other pixel) is exactly at baseline.
        if (i == 0)
            QVERIFY(writeSyntheticFrame(path, width, height, baseline, 5, 5, 50000));
        else
            QVERIFY(writeSyntheticFrame(path, width, height, baseline));
    }

    cv::Mat darkMaster;
    QString error;
    QVERIFY2(MasterBuilder::build(darkDir.path(), MasterBuilder::Type::DARK, darkMaster, error),
             qPrintable(error));
    QCOMPARE(darkMaster.cols, width);
    QCOMPARE(darkMaster.rows, height);
    QCOMPARE(darkMaster.channels(), 1);

    // A normal pixel (no outlier anywhere) should combine to exactly baseline.
    QCOMPARE(darkMaster.at<float>(0, 0), static_cast<float>(baseline));
    // The outlier pixel should be pulled back close to baseline by sigma-clip rejection,
    // not dragged up toward the 50000 outlier value.
    const float outlierPixel = darkMaster.at<float>(5, 5);
    QVERIFY2(std::abs(outlierPixel - baseline) < 50.0f,
             qPrintable(QString("Outlier pixel combined to %1, expected close to baseline %2 — sigma-clip"
                       " rejection did not work").arg(outlierPixel).arg(baseline)));

    // Flat: three frames at different uniform illumination levels. Per-frame median
    // normalization should equalize them to ~1.0 before combining, so the combined flat
    // is uniformly ~1.0 despite the raw frames having no pixel value in common.
    QTemporaryDir flatDir;
    QVERIFY(flatDir.isValid());
    QVERIFY(writeSyntheticFrame(flatDir.filePath("flat0.fits"), width, height, 20000));
    QVERIFY(writeSyntheticFrame(flatDir.filePath("flat1.fits"), width, height, 25000));
    QVERIFY(writeSyntheticFrame(flatDir.filePath("flat2.fits"), width, height, 30000));

    cv::Mat flatMaster;
    QVERIFY2(MasterBuilder::build(flatDir.path(), MasterBuilder::Type::FLAT, flatMaster, error),
             qPrintable(error));
    QVERIFY2(std::abs(flatMaster.at<float>(8, 8) - 1.0f) < 0.01f,
             qPrintable(QString("Flat master pixel is %1, expected ~1.0 after median normalization")
                        .arg(flatMaster.at<float>(8, 8))));

    // Bias subtraction: build() must subtract the given master before normalizing, not
    // just normalize the raw (still bias-included) frame — a plain "does it normalize to
    // ~1.0" check wouldn't catch this, since flat normalization is self-scaling regardless
    // of the absolute level. Uses a two-level flat (background 1000, a bright region 2000)
    // with a uniform bias of 500 baked into the raw subs (1500/2500): bias-subtracted, the
    // bright/background ratio should come out as 2000/1000=2.0; uncorrected, it would be
    // 2500/1500=1.667 instead — the two are far enough apart to distinguish reliably.
    QTemporaryDir biasDir;
    QVERIFY(biasDir.isValid());
    for (int i = 0; i < 5; i++)
        QVERIFY(writeSyntheticFrame(biasDir.filePath(QString("bias%1.fits").arg(i)), width, height, 500));
    const QString masterBiasPath = biasDir.filePath("master_bias.fits");
    QVERIFY2(MasterBuilder::buildAndSave(biasDir.path(), MasterBuilder::Type::BIAS, masterBiasPath, error),
             qPrintable(error));

    QTemporaryDir biasedFlatDir;
    QVERIFY(biasedFlatDir.isValid());
    for (int i = 0; i < 3; i++)
    {
        QVERIFY(writeSyntheticFrame(biasedFlatDir.filePath(QString("flat%1.fits").arg(i)), width, height,
                                    1500, 0, 0, 2500, height, width / 2));
    }

    cv::Mat biasedFlatMaster;
    QVERIFY2(MasterBuilder::build(biasedFlatDir.path(), MasterBuilder::Type::FLAT, biasedFlatMaster, error,
                                  3.0, 3.0, masterBiasPath),
             qPrintable(error));
    const float bgAfter = biasedFlatMaster.at<float>(0, width - 1);
    const float brightAfter = biasedFlatMaster.at<float>(0, 0);
    QVERIFY2(std::abs(brightAfter / bgAfter - 2.0f) < 0.05f,
             qPrintable(QString("Bright/background ratio %1 after bias subtraction, expected ~2.0 (500 not "
                       "properly removed before normalization)").arg(brightAfter / bgAfter)));

    // buildAndSave() round-trip: the saved file must be a valid, loadable FITS file with
    // the right dimensions — this is what gets fed straight into StackData::masterDark/
    // masterFlat, unchanged, per §1's chosen calling convention.
    QTemporaryDir outDir;
    QVERIFY(outDir.isValid());
    const QString savedPath = outDir.filePath("master_dark.fits");
    QVERIFY2(MasterBuilder::buildAndSave(darkDir.path(), MasterBuilder::Type::DARK, savedPath, error),
             qPrintable(error));
    QVERIFY(QFile::exists(savedPath));

    FITSData reload(FITS_CALIBRATE);
    QFuture<bool> future = reload.loadFromFile(savedPath);
    future.waitForFinished();
    QVERIFY(future.result());
    QCOMPARE(static_cast<int>(reload.width()), width);
    QCOMPARE(static_cast<int>(reload.height()), height);
}

// Unit-tests CropOperation::apply()'s crop+WCS math directly, with a synthetic wcsprm
// built via plain wcslib calls — no plate solve, no live-stack session, no FITSData at
// all. This is the load-bearing correctness check: a crop must not change what sky
// coordinate any given pixel maps to.
void TestFitsData::testCropOperation()
{
    // 20x20 gradient image so cropped pixel values are independently verifiable (not
    // just dimensions).
    cv::Mat image(20, 20, CV_32FC1);
    for (int y = 0; y < 20; y++)
        for (int x = 0; x < 20; x++)
            image.at<float>(y, x) = static_cast<float>(y * 20 + x);

    struct wcsprm wcs;
    wcs.flag = -1;
    QCOMPARE(wcsini(1, 2, &wcs), 0);
    wcs.crval[0] = 83.633083;
    wcs.crval[1] = -5.391111;
    wcs.crpix[0] = 10.0;
    wcs.crpix[1] = 10.0;
    wcs.cdelt[0] = -0.001;
    wcs.cdelt[1] = 0.001;
    strncpy(wcs.ctype[0], "RA---TAN", 72);
    strncpy(wcs.ctype[1], "DEC--TAN", 72);
    QCOMPARE(wcsset(&wcs), 0);

    auto skyAt = [](struct wcsprm * w, double px, double py) -> QPointF
    {
        int stat[2];
        double imgcrd[2], phi, pixcrd[2], theta, world[2];
        pixcrd[0] = px;
        pixcrd[1] = py;
        wcsp2s(w, 1, 2, pixcrd, imgcrd, &phi, &theta, world, stat);
        return QPointF(world[0], world[1]);
    };

    // 1-indexed pixel coordinates, per FITS/WCS convention.
    const QPointF skyBefore = skyAt(&wcs, 15.0, 12.0);

    const QRect roi(5, 5, 10, 10);
    QString error;
    QVERIFY2(CropOperation::apply(image, roi, &wcs, error), qPrintable(error));

    QCOMPARE(image.cols, 10);
    QCOMPARE(image.rows, 10);
    // The 0-indexed pixel that was at (x=9,y=6) in the original 20x20 image is now at
    // (4,1) in the cropped 10x10 image — confirms the cv::Mat crop moved the right data,
    // not just resized.
    QCOMPARE(image.at<float>(1, 4), static_cast<float>(6 * 20 + 9));

    // The pixel that was at 1-indexed (15,12) is now at (15-5, 12-5) = (10,7). Its sky
    // coordinate must be unchanged by the crop.
    const QPointF skyAfter = skyAt(&wcs, 10.0, 7.0);
    QVERIFY2(std::abs(skyBefore.x() - skyAfter.x()) < 1e-9 && std::abs(skyBefore.y() - skyAfter.y()) < 1e-9,
             qPrintable(QString("Sky coord before crop (%1,%2) != after (%3,%4)")
                        .arg(skyBefore.x()).arg(skyBefore.y()).arg(skyAfter.x()).arg(skyAfter.y())));

    wcsfree(&wcs);
}

// Verifies AutoStretch::apply() against a synthetic
// image with a known, deliberately uniform background (so its MADN is exactly zero,
// isolating the targetBackground behavior from the shadowsClipping behavior) plus a
// bright "star" region — checks the background lands near targetBackground, the bright
// region lands near the top of [0,1], monotonicity is preserved, and everything stays
// within [0,1].
void TestFitsData::testAutoStretch()
{
    cv::Mat image(20, 20, CV_32FC1, cv::Scalar(1000.0f));
    // A small bright region, well below the assumed 65536 ADU ceiling so it stays in
    // the curve's normal (non-clipped) range.
    image(cv::Rect(5, 5, 3, 3)).setTo(50000.0f);

    QString error;
    const double targetBackground = 0.25;
    QVERIFY2(AutoStretch::apply(image, error, targetBackground, 2.8), qPrintable(error));

    double minVal, maxVal;
    cv::minMaxLoc(image, &minVal, &maxVal);
    QVERIFY2(minVal >= 0.0 && maxVal <= 1.0,
             qPrintable(QString("Stretched output out of [0,1]: min=%1 max=%2").arg(minVal).arg(maxVal)));

    const float background = image.at<float>(0, 0);
    const float star = image.at<float>(6, 6);

    QVERIFY2(std::abs(background - targetBackground) < 0.05,
             qPrintable(QString("Background stretched to %1, expected close to targetBackground %2")
                        .arg(background).arg(targetBackground)));
    QVERIFY2(star > background,
             qPrintable(QString("Star (%1) should be brighter than background (%2) after stretch")
                        .arg(star).arg(background)));
    QVERIFY2(star > 0.9f, qPrintable(QString("Star pixel only reached %1 after stretch, expected near 1.0").arg(star)));
}

// Verifies CurveOperation: an identity curve must leave
// pixels unchanged, a real curve must pass exactly through its control points and stay
// monotonic between them, and per-channel curves must act independently per channel.
void TestFitsData::testCurveOperation()
{
    // Identity: a 2-point curve (0,0)-(1,1) has matching boundary tangents (both equal
    // the single segment's own slope), so Hermite interpolation reduces to exact linear
    // interpolation — output must equal input.
    {
        cv::Mat image(4, 4, CV_32FC1);
        float v = 0.0f;
        for (int i = 0; i < 16; i++)
            image.at<float>(i / 4, i % 4) = (v = (i / 15.0f));

        cv::Mat original = image.clone();
        QString error;
        QVERIFY2(CurveOperation::apply(image, { QPointF(0, 0), QPointF(1, 1) }, error), qPrintable(error));

        for (int i = 0; i < 16; i++)
            QVERIFY(std::abs(image.at<float>(i / 4, i % 4) - original.at<float>(i / 4, i % 4)) < 1e-5f);
    }

    // A real curve: (0,0) -> (0.5,0.7) -> (1,1). Must pass exactly through (0.5,0.7),
    // and stay monotonically increasing between control points.
    {
        cv::Mat image(1, 3, CV_32FC1);
        image.at<float>(0, 0) = 0.25f;
        image.at<float>(0, 1) = 0.5f;
        image.at<float>(0, 2) = 0.75f;

        QString error;
        const QVector<QPointF> curve { QPointF(0, 0), QPointF(0.5, 0.7), QPointF(1, 1) };
        QVERIFY2(CurveOperation::apply(image, curve, error), qPrintable(error));

        QVERIFY2(std::abs(image.at<float>(0, 1) - 0.7f) < 1e-4f,
                 qPrintable(QString("Curve at its own control point x=0.5 gave %1, expected exactly 0.7")
                            .arg(image.at<float>(0, 1))));
        QVERIFY2(image.at<float>(0, 0) < image.at<float>(0, 1),
                 "Curve should be monotonically increasing between (0,0) and (0.5,0.7)");
        QVERIFY2(image.at<float>(0, 1) < image.at<float>(0, 2),
                 "Curve should be monotonically increasing between (0.5,0.7) and (1,1)");
    }

    // Error path: non-monotonic control points must be rejected.
    {
        cv::Mat image(1, 1, CV_32FC1, cv::Scalar(0.5f));
        QString error;
        QVERIFY(!CurveOperation::apply(image, { QPointF(0.5, 0), QPointF(0.2, 1) }, error));
        QVERIFY(!error.isEmpty());
    }

    // Per-channel: R gets identity, G gets a strong brightening curve, B gets a strong
    // darkening curve — same input value on all 3 channels must come out different.
    {
        cv::Mat image(1, 1, CV_32FC3, cv::Scalar(0.5f, 0.5f, 0.5f));
        QString error;
        const QVector<QVector<QPointF>> perChannel
        {
            { QPointF(0, 0), QPointF(1, 1) },       // R: identity
            { QPointF(0, 0), QPointF(0.5, 0.9), QPointF(1, 1) }, // G: brighten
            { QPointF(0, 0), QPointF(0.5, 0.1), QPointF(1, 1) }, // B: darken
        };
        QVERIFY2(CurveOperation::applyPerChannel(image, perChannel, error), qPrintable(error));

        const cv::Vec3f out = image.at<cv::Vec3f>(0, 0);
        QVERIFY2(std::abs(out[0] - 0.5f) < 1e-4f, "R (identity) should stay at 0.5");
        QVERIFY2(out[1] > 0.8f, qPrintable(QString("G (brighten) only reached %1, expected > 0.8").arg(out[1])));
        QVERIFY2(out[2] < 0.2f, qPrintable(QString("B (darken) only dropped to %1, expected < 0.2").arg(out[2])));

        // Wrong channel count must be rejected.
        QVERIFY(!CurveOperation::applyPerChannel(image, { { QPointF(0, 0), QPointF(1, 1) } }, error));
    }
}

// Verifies SaturationOperation: a mono image is a no-op,
// amt=0 desaturates a colored pixel to gray, amt>1 increases saturation, output always
// stays within valid HSV/RGB bounds, and out-of-range (un-stretched, raw-ADU-scale)
// input is rejected rather than silently producing garbage.
void TestFitsData::testSaturationOperation()
{
    // Mono: no-op.
    {
        cv::Mat mono(2, 2, CV_32FC1, cv::Scalar(0.5f));
        QString error;
        QVERIFY2(SaturationOperation::apply(mono, 2.0, error), qPrintable(error));
        QCOMPARE(mono.at<float>(0, 0), 0.5f);
    }

    // Out-of-range input (raw ADU scale, not stretched) must be rejected.
    {
        cv::Mat raw(2, 2, CV_32FC3, cv::Scalar(1000.0f, 1000.0f, 1000.0f));
        QString error;
        QVERIFY(!SaturationOperation::apply(raw, 1.0, error));
        QVERIFY(!error.isEmpty());
    }

    auto channelSpread = [](const cv::Vec3f & px) -> float
    {
        const float mx = std::max({px[0], px[1], px[2]});
        const float mn = std::min({px[0], px[1], px[2]});
        return mx - mn;
    };

    // A clearly-saturated reddish pixel.
    cv::Mat colorOriginal(1, 1, CV_32FC3, cv::Scalar(0.8f, 0.2f, 0.2f));
    const float originalSpread = channelSpread(colorOriginal.at<cv::Vec3f>(0, 0));
    QVERIFY(originalSpread > 0.1f);

    // amt=0 desaturates to gray (R==G==B).
    {
        cv::Mat image = colorOriginal.clone();
        QString error;
        QVERIFY2(SaturationOperation::apply(image, 0.0, error), qPrintable(error));
        QVERIFY2(channelSpread(image.at<cv::Vec3f>(0, 0)) < 0.01f,
                 qPrintable(QString("Expected near-gray after amt=0, spread=%1").arg(channelSpread(image.at<cv::Vec3f>(0,
                            0)))));
    }

    // amt>1 increases saturation (spread grows), staying within valid [0,1] bounds.
    {
        cv::Mat image = colorOriginal.clone();
        QString error;
        QVERIFY2(SaturationOperation::apply(image, 3.0, error), qPrintable(error));
        QVERIFY2(channelSpread(image.at<cv::Vec3f>(0, 0)) >= originalSpread,
                 "Saturation boost should not decrease channel spread");

        double minVal, maxVal;
        cv::minMaxLoc(image.reshape(1), &minVal, &maxVal);
        QVERIFY2(minVal >= -1e-4 && maxVal <= 1.0 + 1e-4,
                 qPrintable(QString("Saturated output out of bounds: min=%1 max=%2").arg(minVal).arg(maxVal)));
    }
}

// Verifies ContrastOperation (§5): amt=1 leaves the image unchanged, amt=0 flattens
// everything to the pivot (the image's own mean), amt>1 increases spread around that
// pivot, and output is clamped to [0,1].
void TestFitsData::testContrastOperation()
{
    cv::Mat original(1, 4, CV_32FC1);
    original.at<float>(0, 0) = 0.1f;
    original.at<float>(0, 1) = 0.3f;
    original.at<float>(0, 2) = 0.7f;
    original.at<float>(0, 3) = 0.9f;
    // Mean = 0.5, used as the pivot.

    {
        cv::Mat image = original.clone();
        QString error;
        QVERIFY2(ContrastOperation::apply(image, 1.0, error), qPrintable(error));
        for (int i = 0; i < 4; i++)
            QVERIFY(std::abs(image.at<float>(0, i) - original.at<float>(0, i)) < 1e-5f);
    }

    {
        cv::Mat image = original.clone();
        QString error;
        QVERIFY2(ContrastOperation::apply(image, 0.0, error), qPrintable(error));
        for (int i = 0; i < 4; i++)
            QVERIFY2(std::abs(image.at<float>(0, i) - 0.5f) < 1e-4f,
                     qPrintable(QString("amt=0 should flatten to the pivot 0.5, got %1").arg(image.at<float>(0, i))));
    }

    {
        cv::Mat image = original.clone();
        QString error;
        QVERIFY2(ContrastOperation::apply(image, 2.0, error), qPrintable(error));
        // Symmetric around the 0.5 pivot: values below the mean go lower, values above
        // go higher, spreading further apart than the original.
        QVERIFY(image.at<float>(0, 0) < original.at<float>(0, 0));
        QVERIFY(image.at<float>(0, 3) > original.at<float>(0, 3));
    }

    // Clamping: pushing far past the pivot must clamp to exactly [0,1], not overflow.
    {
        cv::Mat image = original.clone();
        QString error;
        QVERIFY2(ContrastOperation::apply(image, 10.0, error), qPrintable(error));
        QCOMPARE(image.at<float>(0, 0), 0.0f);
        QCOMPARE(image.at<float>(0, 3), 1.0f);
    }
}

// Verifies ChannelBlendOperation — the weighted narrowband-palette "pixel math" that
// lets e.g. a 2-filter (Ha/OIII) HOO blend be built from independently-stacked mono
// sessions, since the engine's own channel assignment only does 1:1, unweighted, and
// rejects exactly 2 input directories outright.
void TestFitsData::testChannelBlendOperation()
{
    cv::Mat ha(4, 4, CV_32FC1, cv::Scalar(1000.0f));
    cv::Mat oiii(4, 4, CV_32FC1, cv::Scalar(400.0f));

    QString error;

    // Plain passthrough (traditional unweighted 1:1 assignment) must reproduce the
    // input exactly.
    {
        cv::Mat out;
        QVERIFY2(ChannelBlendOperation::blendChannel({ {ha, 1.0} }, out, error), qPrintable(error));
        QCOMPARE(out.at<float>(0, 0), 1000.0f);
    }

    // HOO-style blend: red=Ha, green=0.7*OIII+0.3*Ha, blue=OIII. normalize:false — the
    // raw literal weighted sum (a uniform test image has no background level to match).
    {
        cv::Mat rgb;
        const struct wcsprm *refWcs = nullptr;
        QVERIFY2(ChannelBlendOperation::blendRGB(
        { {ha, 1.0} },
        { {oiii, 0.7}, {ha, 0.3} },
        { {oiii, 1.0} },
        rgb, refWcs, error, false), qPrintable(error));

        const cv::Vec3f px = rgb.at<cv::Vec3f>(0, 0);
        QCOMPARE(px[0], 1000.0f);
        QVERIFY2(std::abs(px[1] - (0.7f * 400.0f + 0.3f * 1000.0f)) < 1e-3f,
                 qPrintable(QString("Green blend is %1, expected %2").arg(px[1]).arg(0.7 * 400.0 + 0.3 * 1000.0)));
        QCOMPARE(px[2], 400.0f);
    }

    // Normalized blend: each input's own robust background is subtracted before the
    // weighted sum, so inputs sitting at different levels combine to a neutral background
    // instead of carrying their level ratio through as a colour cast.
    {
        cv::Mat haBg(8, 8, CV_32FC1, cv::Scalar(1000.0f));   // sky background 1000
        cv::Mat oiiiBg(8, 8, CV_32FC1, cv::Scalar(400.0f));  // sky background 400
        haBg(cv::Rect(3, 3, 2, 2)) = 5000.0f;                // a bright source, so the
        oiiiBg(cv::Rect(3, 3, 2, 2)) = 5000.0f;              // 25th-percentile estimate stays on the sky level

        cv::Mat rgb;
        const struct wcsprm *refWcs = nullptr;
        QVERIFY2(ChannelBlendOperation::blendRGB(
        { {haBg, 1.0} },
        { {oiiiBg, 1.0} },
        { {oiiiBg, 1.0} },
        rgb, refWcs, error, true), qPrintable(error));

        // A background pixel combines to neutral: each channel's own background was removed.
        const cv::Vec3f bgPx = rgb.at<cv::Vec3f>(0, 0);
        QCOMPARE(bgPx[0], 0.0f);
        QCOMPARE(bgPx[1], 0.0f);
        QCOMPARE(bgPx[2], 0.0f);
        // The source pixel stays positive in every channel (4000 / 4600 above background).
        const cv::Vec3f starPx = rgb.at<cv::Vec3f>(3, 3);
        QVERIFY(starPx[0] > 0.0f && starPx[1] > 0.0f && starPx[2] > 0.0f);
    }

    // Mismatched sizes must be rejected.
    {
        cv::Mat small(2, 2, CV_32FC1, cv::Scalar(1.0f));
        cv::Mat out;
        QVERIFY(!ChannelBlendOperation::blendChannel({ {ha, 1.0}, {small, 1.0} }, out, error));
        QVERIFY(!error.isEmpty());
    }

    // A 3-channel (already-combined) input must be rejected — this operates on
    // independently-stacked mono sessions, not already-merged RGB results.
    {
        cv::Mat rgbInput(4, 4, CV_32FC3, cv::Scalar(1.0f, 1.0f, 1.0f));
        cv::Mat out;
        QVERIFY(!ChannelBlendOperation::blendChannel({ {rgbInput, 1.0} }, out, error));
        QVERIFY(!error.isEmpty());
    }
}

void TestFitsData::testChannelBlendRegistration_data()
{
    QTest::addColumn<int>("naxis");

    QTest::newRow("mono WCS") << 2;
    // A WCS solved on a color image has a third axis
    QTest::newRow("color WCS") << 3;
}

// Verifies that blendRGB() registers a channel onto the reference grid through both WCS,
// whatever number of axes they have.
void TestFitsData::testChannelBlendRegistration()
{
    QFETCH(int, naxis);

    constexpr int width = 64, height = 48, shift = 5;
    struct WcsDeleter
    {
        void operator()(wcsprm *wcs) const
        {
            wcsfree(wcs);
            delete wcs;
        }
    };
    auto makeWcs = [naxis](double crpix1)
    {
        std::unique_ptr<wcsprm, WcsDeleter> wcs(new wcsprm);
        wcs->flag = -1;
        if (wcsini(1, naxis, wcs.get()) != 0)
            return decltype(wcs)();
        strncpy(wcs->ctype[0], "RA---TAN", 72);
        strncpy(wcs->ctype[1], "DEC--TAN", 72);
        wcs->crval[0] = 83.633083;
        wcs->crval[1] = -5.391111;
        wcs->crpix[0] = crpix1;
        wcs->crpix[1] = (height + 1) / 2.0;
        wcs->cdelt[0] = -0.001;
        wcs->cdelt[1] = 0.001;
        if (wcsset(wcs.get()) != 0)
            return decltype(wcs)();
        return wcs;
    };

    // The green channel was solved with the same sky shift pixels further right
    auto refWcs = makeWcs((width + 1) / 2.0);
    auto greenWcs = makeWcs((width + 1) / 2.0 + shift);
    QVERIFY(refWcs && greenWcs);

    cv::Mat red(height, width, CV_32FC1, cv::Scalar(0.0f));
    cv::Mat green(height, width, CV_32FC1, cv::Scalar(0.0f));
    red.at<float>(20, 20) = 1000.0f;
    green.at<float>(20, 20 + shift) = 1000.0f;

    ChannelBlendOperation::WeightedInput redInput{red, 1.0};
    redInput.wcs = refWcs.get();
    ChannelBlendOperation::WeightedInput greenInput{green, 1.0};
    greenInput.wcs = greenWcs.get();

    cv::Mat rgb;
    const struct wcsprm *outRefWcs = nullptr;
    QString error;
    QVERIFY2(ChannelBlendOperation::blendRGB({ redInput }, { greenInput }, { {red, 1.0} }, rgb, outRefWcs, error,
    false),
    qPrintable(error));
    QCOMPARE(outRefWcs, refWcs.get());

    // The green star now sits on the red one
    const cv::Vec3f star = rgb.at<cv::Vec3f>(20, 20);
    QVERIFY2(star[1] > 990.0f, qPrintable(QString("green %1").arg(star[1])));
    QVERIFY2(rgb.at<cv::Vec3f>(20, 20 + shift)[1] < 10.0f,
             qPrintable(QString("green %1").arg(rgb.at<cv::Vec3f>(20, 20 + shift)[1])));
}

void TestFitsData::testDetectStarTrailing()
{
    const int size = 200;

    // Round stars (filled circles) on a noisy background should measure low elongation.
    {
        cv::Mat img(size, size, CV_32FC1);
        cv::randn(img, cv::Scalar(100.0), cv::Scalar(5.0));
        const std::vector<cv::Point> centers { {30, 30}, {80, 40}, {150, 60}, {60, 120}, {170, 170}, {20, 160} };
        for (const auto &c : centers)
            cv::circle(img, c, 4, cv::Scalar(2000.0), -1);

        double medianElongation = -1.0;
        int numSources = 0;
        QVERIFY(FITSData::detectStarTrailing(img, medianElongation, numSources));
        QVERIFY2(numSources >= 5, qPrintable(QString("Expected >=5 sources, got %1").arg(numSources)));
        QVERIFY2(medianElongation < 0.3,
                 qPrintable(QString("Round stars measured elongation %1, expected < 0.3").arg(medianElongation)));
    }

    // Trailed stars (thin streaks) should measure high elongation.
    {
        cv::Mat img(size, size, CV_32FC1);
        cv::randn(img, cv::Scalar(100.0), cv::Scalar(5.0));
        const std::vector<cv::Point> starts { {10, 30}, {10, 40}, {10, 60}, {10, 120}, {10, 170}, {10, 160} };
        for (const auto &s : starts)
            cv::line(img, s, cv::Point(s.x + 40, s.y), cv::Scalar(2000.0), 3);

        double medianElongation = -1.0;
        int numSources = 0;
        QVERIFY(FITSData::detectStarTrailing(img, medianElongation, numSources));
        QVERIFY2(numSources >= 5, qPrintable(QString("Expected >=5 sources, got %1").arg(numSources)));
        QVERIFY2(medianElongation > 0.6,
                 qPrintable(QString("Trailed stars measured elongation %1, expected > 0.6").arg(medianElongation)));
    }

    // Too few sources to trust a median must report false, not a misleading value.
    {
        cv::Mat img(size, size, CV_32FC1);
        cv::randn(img, cv::Scalar(100.0), cv::Scalar(5.0));
        cv::circle(img, cv::Point(50, 50), 4, cv::Scalar(2000.0), -1);

        double medianElongation = -1.0;
        int numSources = 0;
        QVERIFY(!FITSData::detectStarTrailing(img, medianElongation, numSources));
    }

    // An empty image must be rejected outright.
    {
        cv::Mat empty;
        double medianElongation = -1.0;
        int numSources = 0;
        QVERIFY(!FITSData::detectStarTrailing(empty, medianElongation, numSources));
    }
}

void TestFitsData::testPreviewDebayerMode_data()
{
    QTest::addColumn<QString>("frameType");
    QTest::addColumn<double>("fullBytes");
    QTest::addColumn<double>("availableBytes");
    QTest::addColumn<int>("expected");

    const double GB = 1024.0 * 1024 * 1024;
    const double full = 0.7 * GB; // a 61 MP colour frame
    const int Full = static_cast<int>(PreviewDebayer::Full);
    const int Superpixel = static_cast<int>(PreviewDebayer::Superpixel);
    const int None = static_cast<int>(PreviewDebayer::None);

    QTest::newRow("INDI light, plenty of memory") << "Light" << full << 4 * GB << Full;
    QTest::newRow("INDI light, just enough") << "Light" << full << full + BayerUtils::PreviewDebayerReserveBytes << Full;
    QTest::newRow("INDI light, too little") << "Light" << full << full + BayerUtils::PreviewDebayerReserveBytes - 1 << None;
    QTest::newRow("INDI light, memory unknown") << "Light" << full << 0.0 << Full;
    QTest::newRow("unknown type, plenty") << "" << full << 4 * GB << Full;
    QTest::newRow("unknown type, too little") << "" << full << 0.5 * GB << None;
    QTest::newRow("INDI flat") << "Flat" << full << 4 * GB << Superpixel;
    QTest::newRow("INDI flat, little memory") << "Flat" << full << 0.5 * GB << Superpixel;
    QTest::newRow("INDI dark") << "Dark" << full << 4 * GB << None;
    QTest::newRow("INDI bias") << "Bias" << full << 4 * GB << None;
    QTest::newRow("IMAGETYP Flat Frame") << "Flat Frame" << full << 4 * GB << Superpixel;
    QTest::newRow("IMAGETYP Dark Flat") << "Dark Flat" << full << 4 * GB << None;
    QTest::newRow("IMAGETYP DARKFLAT") << "DARKFLAT" << full << 4 * GB << None;
    QTest::newRow("IMAGETYP Bias Frame, padded") << "  Bias Frame " << full << 4 * GB << None;
    QTest::newRow("IMAGETYP Light Frame") << "Light Frame" << full << 4 * GB << Full;
}

void TestFitsData::testPreviewDebayerMode()
{
    QFETCH(QString, frameType);
    QFETCH(double, fullBytes);
    QFETCH(double, availableBytes);
    QFETCH(int, expected);
    QCOMPARE(static_cast<int>(BayerUtils::previewDebayerMode(frameType, fullBytes, availableBytes)), expected);
}

void TestFitsData::testSuperpixelDebayer_data()
{
    QTest::addColumn<QString>("pattern");
    QTest::addColumn<int>("offsetY");
    for (const char *pattern :
            { "RGGB", "BGGR", "GRBG", "GBRG"
            })
        for (int offsetY :
                {
                    0, 1
                })
            QTest::newRow(qPrintable(QString("%1 offsetY %2").arg(pattern).arg(offsetY))) << QString(pattern) << offsetY;
}

void TestFitsData::testSuperpixelDebayer()
{
    QFETCH(QString, pattern);
    QFETCH(int, offsetY);

    // 7 x 9 mosaic (odd sizes: the trailing row and column are dropped), pattern starting at row offsetY.
    // Each photosite encodes its colour and its cell: red 10000 + cell, greens 20000 + cell and
    // 20002 + cell (mean 20001 + cell), blue 30000 + cell. Rows before offsetY hold 5.
    const int width = 7, height = 9;
    std::vector<uint16_t> mosaic(width * height, 5);
    for (int y = offsetY; y < height; y++)
        for (int x = 0; x < width; x++)
        {
            const int cell = ((y - offsetY) / 2) * (width / 2) + x / 2;
            const int index = ((y - offsetY) % 2) * 2 + (x % 2);
            const QChar colour = pattern.at(index);
            // the first green of the cell in reading order gets +0, the second +2
            const int greenRank = pattern.left(index).count('G');
            mosaic[y * width + x] = colour == 'R' ? 10000 + cell : (colour == 'B' ? 30000 + cell : 20000 + 2 * greenRank + cell);
        }

    int outWidth = 0, outHeight = 0;
    BayerUtils::superpixelSize(width, height, offsetY, outWidth, outHeight);
    QCOMPARE(outWidth, 3);
    QCOMPARE(outHeight, (height - offsetY) / 2);

    const int plane = outWidth * outHeight;
    std::vector<uint16_t> rgb(3 * plane, 0);
    BayerUtils::superpixelDebayer(mosaic.data(), width, height, BayerUtils::bayerPatternFromStr(pattern), offsetY, rgb.data());

    for (int cell = 0; cell < plane; cell++)
    {
        QCOMPARE(rgb[cell], static_cast<uint16_t>(10000 + cell));
        QCOMPARE(rgb[plane + cell], static_cast<uint16_t>(20001 + cell));
        QCOMPARE(rgb[2 * plane + cell], static_cast<uint16_t>(30000 + cell));
    }
}

void TestFitsData::testSuperpixelDebayer8bit()
{
    // 8-bit RGGB, greens 200 and 255 average to 228 (rounded), without overflowing
    const uint8_t mosaic[] = { 10, 200, 20, 200,
                               255, 60, 255, 70
                             };
    uint8_t rgb[6] = { 0 };
    BayerUtils::superpixelDebayer(mosaic, 4, 2, BayerPattern::RGGB, 0, rgb);
    QCOMPARE(rgb[0], uint8_t(10));
    QCOMPARE(rgb[1], uint8_t(20));
    QCOMPARE(rgb[2], uint8_t(228));
    QCOMPARE(rgb[3], uint8_t(228));
    QCOMPARE(rgb[4], uint8_t(60));
    QCOMPARE(rgb[5], uint8_t(70));
}

void TestFitsData::testCapturedFramePreview_data()
{
    QTest::addColumn<QString>("frameKey");
    QTest::addColumn<QString>("frameType");
    QTest::addColumn<bool>("fromBuffer");
    QTest::addColumn<int>("mode");
    QTest::addColumn<int>("channels");
    QTest::addColumn<int>("width");
    QTest::addColumn<bool>("superpixel");

    const int normal = FITS_NORMAL, calibrate = FITS_CALIBRATE, focus = FITS_FOCUS;
    // Captured frames (loaded from the camera's buffer)
    QTest::newRow("captured light") << "FRAME" << "Light" << true << normal << 3 << 64 << false;
    QTest::newRow("captured flat") << "FRAME" << "Flat" << true << normal << 3 << 32 << true;
    QTest::newRow("captured flat, calibrating") << "FRAME" << "Flat" << true << calibrate << 3 << 32 << true;
    QTest::newRow("captured dark") << "FRAME" << "Dark" << true << normal << 1 << 64 << false;
    QTest::newRow("captured bias") << "FRAME" << "Bias" << true << normal << 1 << 64 << false;
    QTest::newRow("captured, IMAGETYP Dark Flat") << "IMAGETYP" << "Dark Flat" << true << normal << 1 << 64 << false;
    QTest::newRow("captured, no frame type") << "FRAME" << "" << true << normal << 3 << 64 << false;
    // Unchanged: files opened from disk, and frames for other modules
    QTest::newRow("flat file") << "FRAME" << "Flat" << false << normal << 3 << 64 << false;
    QTest::newRow("dark file") << "FRAME" << "Dark" << false << normal << 3 << 64 << false;
    QTest::newRow("captured flat for focus") << "FRAME" << "Flat" << true << focus << 3 << 64 << false;
}

void TestFitsData::testCapturedFramePreview()
{
    QFETCH(QString, frameKey);
    QFETCH(QString, frameType);
    QFETCH(bool, fromBuffer);
    QFETCH(int, mode);
    QFETCH(int, channels);
    QFETCH(int, width);
    QFETCH(bool, superpixel);

    const bool autoDebayer = Options::autoDebayer();
    Options::setAutoDebayer(true);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("bayer.fits");
    QVERIFY(writeBayerFrame(path, 64, 48, "RGGB", 19000, 31000, 20000, frameType, frameKey.toLatin1().constData()));

    QSharedPointer<FITSData> data(new FITSData(static_cast<FITSMode>(mode)));
    if (fromBuffer)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray buffer = file.readAll();
        data->setExtension("fits");
        QVERIFY(data->loadFromBuffer(buffer));
    }
    else
    {
        QFuture<bool> future = data->loadFromFile(path);
        future.waitForFinished();
        QVERIFY(future.result());
    }
    Options::setAutoDebayer(autoDebayer);

    QCOMPARE(static_cast<int>(data->channels()), channels);
    QCOMPARE(static_cast<int>(data->width()), width);
    QCOMPARE(static_cast<int>(data->height()), width == 32 ? 24 : 48);
    QCOMPARE(data->isSuperpixelPreview(), superpixel);
    if (channels == 3)
    {
        // Whichever debayer ran, the colours are where they belong
        QVERIFY(std::abs(data->getMean(0) - 19000) < 1);
        QVERIFY(std::abs(data->getMean(1) - 31000) < 1);
        QVERIFY(std::abs(data->getMean(2) - 20000) < 1);
    }
}

void TestFitsData::testSuperpixelFlatKeepsADU()
{
    // Flat calibration compares getADU() against the target level: the superpixel preview of a captured
    // flat must give the same value as the full debayer it replaces.
    const bool autoDebayer = Options::autoDebayer();
    Options::setAutoDebayer(true);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("flat.fits");
    QVERIFY(writeBayerFrame(path, 64, 48, "GBRG", 18000, 30000, 22000, "Flat"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray buffer = file.readAll();
    QSharedPointer<FITSData> captured(new FITSData(FITS_CALIBRATE));
    captured->setExtension("fits");
    QVERIFY(captured->loadFromBuffer(buffer));

    QSharedPointer<FITSData> opened(new FITSData(FITS_NORMAL));
    QFuture<bool> future = opened->loadFromFile(path);
    future.waitForFinished();
    QVERIFY(future.result());
    Options::setAutoDebayer(autoDebayer);

    QVERIFY(captured->isSuperpixelPreview());
    QVERIFY(!opened->isSuperpixelPreview());
    QCOMPARE(static_cast<int>(opened->channels()), 3);
    QVERIFY2(std::abs(captured->getADU() - opened->getADU()) < 1.0,
             qPrintable(QString("superpixel ADU %1, full debayer ADU %2").arg(captured->getADU()).arg(opened->getADU())));
    QVERIFY(std::abs(captured->getADU() - (18000 + 30000 + 22000) / 3.0) < 1.0);
}

void TestFitsData::testMedian_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::addColumn<double>("tolerance");

    // Up to 500000 pixels per channel every pixel is used, so the median must be exact
    QTest::newRow("RGB 16 bit, each channel its own range") << "rgb" << 600 << 400 << 0.0;
    QTest::newRow("RGB 16 bit, odd pixel count") << "rgb" << 601 << 399 << 0.0;
    QTest::newRow("float 0..1") << "float" << 600 << 400 << 0.0;
    // Above it the median is estimated from evenly spaced samples
    QTest::newRow("RGB 16 bit, sampled") << "rgb" << 1500 << 1000 << 0.005;
    // Raw colour mosaic: half its photosites are green (2000), a quarter red (1000), a quarter blue (3000),
    // so its median is 2000. At this size (ASI294MC) the sample step was even, and only red and one green
    // photosite of each cell were sampled.
    QTest::newRow("raw RGGB mosaic 4144x2822") << "mosaic" << 4144 << 2822 << 0.0;
}

void TestFitsData::testMedian()
{
    QFETCH(QString, kind);
    QFETCH(int, width);
    QFETCH(int, height);
    QFETCH(double, tolerance);

    const bool auto3DCube = Options::auto3DCube();
    const bool autoDebayer = Options::autoDebayer();
    Options::setAuto3DCube(true);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("median.fits");
    const size_t plane = static_cast<size_t>(width) * height;
    std::mt19937 random(42);
    QVector<double> expected;
    double range = 1;

    if (kind == "rgb")
    {
        // Channel ranges do not overlap, so a median mixing channels is far off
        const int low[3] = { 100, 5000, 20000 }, high[3] = { 1100, 9000, 21000 };
        std::vector<uint16_t> pixels(3 * plane);
        for (int c = 0; c < 3; c++)
        {
            std::uniform_int_distribution<int> value(low[c], high[c] - 1);
            std::vector<double> channel(plane);
            for (size_t i = 0; i < plane; i++)
                channel[i] = pixels[c * plane + i] = value(random);
            expected << exactMedian(channel);
        }
        range = 1000;
        QVERIFY(writeImage(path, USHORT_IMG, TUSHORT, width, height, 3, pixels));
    }
    else if (kind == "float")
    {
        std::uniform_real_distribution<float> value(0.0f, 1.0f);
        std::vector<float> pixels(plane);
        std::vector<double> channel(plane);
        for (size_t i = 0; i < plane; i++)
            channel[i] = pixels[i] = value(random);
        expected << exactMedian(channel);
        QVERIFY(writeImage(path, FLOAT_IMG, TFLOAT, width, height, 1, pixels));
    }
    else
    {
        // No BAYERPAT, so it is loaded as the raw mono mosaic
        std::vector<uint16_t> pixels(plane);
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
                pixels[static_cast<size_t>(y) * width + x] = (x % 2 == 0 && y % 2 == 0) ? 1000 : ((x % 2 && y % 2) ? 3000 : 2000);
        expected << 2000;
        QVERIFY(writeImage(path, USHORT_IMG, TUSHORT, width, height, 1, pixels));
    }

    QSharedPointer<FITSData> data(new FITSData(FITS_NORMAL));
    QFuture<bool> future = data->loadFromFile(path);
    future.waitForFinished();
    Options::setAuto3DCube(auto3DCube);
    Options::setAutoDebayer(autoDebayer);
    QVERIFY(future.result());
    QCOMPARE(static_cast<int>(data->channels()), expected.size());

    // The reference uses the same definition as the robust statistics library (GSL median of sorted data)
    if (kind == "rgb" && tolerance == 0)
    {
        std::vector<double> check(plane);
        std::mt19937 again(7);
        std::uniform_int_distribution<int> value(0, 65535);
        for (auto &v : check)
            v = value(again);
        check.resize(plane % 2 ? plane : plane - 1); // odd and even counts
        QCOMPARE(exactMedian(check), Mathematics::RobustStatistics::ComputeLocation(
                     Mathematics::RobustStatistics::LOCATION_MEDIAN, check));
        check.pop_back();
        QCOMPARE(exactMedian(check), Mathematics::RobustStatistics::ComputeLocation(
                     Mathematics::RobustStatistics::LOCATION_MEDIAN, check));
    }

    for (int c = 0; c < expected.size(); c++)
        QVERIFY2(std::abs(data->getMedian(c) - expected[c]) <= tolerance * range,
                 qPrintable(QString("channel %1: median %2, expected %3").arg(c).arg(data->getMedian(c), 0, 'f', 6)
                            .arg(expected[c], 0, 'f', 6)));
}

void TestFitsData::testLoadCube_data()
{
    QTest::addColumn<QString>("format");
    QTest::addColumn<int>("planes");
    QTest::addColumn<int>("channels");

    for (const QString &format : QStringList{ "fits", "xisf" })
    {
        const QByteArray name = format.toUpper().toLatin1();
        QTest::newRow(name + " mono") << format << 1 << 1;
        QTest::newRow(name + " RGB") << format << 3 << 3;
        // The per-channel statistics hold 3 channels, a cube with more planes is loaded as mono
        QTest::newRow(name + " 4 planes") << format << 4 << 1;
        QTest::newRow(name + " 256 planes") << format << 256 << 1;
    }
}

void TestFitsData::testLoadCube()
{
    QFETCH(QString, format);
    QFETCH(int, planes);
    QFETCH(int, channels);

#ifndef HAVE_XISF
    if (format == "xisf")
        QSKIP("KStars is built without XISF support");
#endif

    const int width = 20, height = 16;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("cube." + format);
    std::vector<uint16_t> pixels = cubePixels(width, height, planes);
    if (format == "fits")
        QVERIFY(writeImage(path, USHORT_IMG, TUSHORT, width, height, planes, pixels));
#ifdef HAVE_XISF
    else
        QVERIFY(writeXISFImage(path, width, height, planes, pixels));
#endif

    const bool auto3DCube = Options::auto3DCube();
    Options::setAuto3DCube(true);
    QSharedPointer<FITSData> data(new FITSData(FITS_NORMAL));
    QFuture<bool> future = data->loadFromFile(path);
    future.waitForFinished();
    QVERIFY2(future.result(), qPrintable(data->getLastError()));
    QCOMPARE(static_cast<int>(data->channels()), channels);
    for (int c = 0; c < channels; c++)
    {
        QCOMPARE(data->getMin(c), 1000.0 * (c + 1));
        QCOMPARE(data->getMax(c), 1000.0 * (c + 1));
        QCOMPARE(data->getMedian(c), 1000.0 * (c + 1));
    }

    // Saving writes the channels in use, which load back the same
    const QString savedPath = dir.filePath("saved." + format);
    QVERIFY2(data->saveImage(savedPath), qPrintable(data->getLastError()));
    QSharedPointer<FITSData> saved(new FITSData(FITS_NORMAL));
    future = saved->loadFromFile(savedPath);
    future.waitForFinished();
    Options::setAuto3DCube(auto3DCube);
    QVERIFY2(future.result(), qPrintable(saved->getLastError()));
    QCOMPARE(static_cast<int>(saved->channels()), channels);
    for (int c = 0; c < channels; c++)
        QCOMPARE(saved->getMedian(c), 1000.0 * (c + 1));
}

void TestFitsData::testChannelMinMax_data()
{
    QTest::addColumn<bool>("isFloat");
    QTest::addColumn<QVector<double>>("lows");
    QTest::addColumn<QVector<double>>("highs");

    const bool types[] = { false, true };
    for (bool isFloat : types)
    {
        const QByteArray type = isFloat ? "float" : "16 bit";
        QTest::newRow(type + ", rising channels") << isFloat << QVector<double> { 1000, 2000, 3000 }
                << QVector<double> { 1100, 2100, 3100 };
        QTest::newRow(type + ", falling channels") << isFloat << QVector<double> { 3000, 2000, 1000 }
                << QVector<double> { 3100, 2100, 1100 };
        QTest::newRow(type + ", middle channel widest") << isFloat << QVector<double> { 2000, 500, 1000 }
                << QVector<double> { 2100, 5000, 1200 };
    }
    // The maximum starts below every value, not at the smallest positive float
    QTest::newRow("float, negative channels") << true << QVector<double> { -500, -300, -200 }
            << QVector<double> { -100, -50, -10 };
}

// Every channel of a colour image has its own minimum and maximum
void TestFitsData::testChannelMinMax()
{
    QFETCH(bool, isFloat);
    QFETCH(QVector<double>, lows);
    QFETCH(QVector<double>, highs);

    const int width = 40, height = 30;
    const size_t plane = static_cast<size_t>(width) * height;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("rgb.fits");

    // Each plane holds its low value except one pixel at its high value, away from the plane's edges
    std::vector<double> values(3 * plane);
    for (int c = 0; c < 3; c++)
    {
        std::fill(values.begin() + c * plane, values.begin() + (c + 1) * plane, lows[c]);
        values[c * plane + plane / 2 + c] = highs[c];
    }
    if (isFloat)
    {
        std::vector<float> pixels(values.begin(), values.end());
        QVERIFY(writeImage(path, FLOAT_IMG, TFLOAT, width, height, 3, pixels));
    }
    else
    {
        std::vector<uint16_t> pixels(values.begin(), values.end());
        QVERIFY(writeImage(path, USHORT_IMG, TUSHORT, width, height, 3, pixels));
    }

    const bool auto3DCube = Options::auto3DCube();
    Options::setAuto3DCube(true);
    QSharedPointer<FITSData> data(new FITSData(FITS_NORMAL));
    QFuture<bool> future = data->loadFromFile(path);
    future.waitForFinished();
    Options::setAuto3DCube(auto3DCube);
    QVERIFY2(future.result(), qPrintable(data->getLastError()));
    QCOMPARE(static_cast<int>(data->channels()), 3);
    for (int c = 0; c < 3; c++)
    {
        QCOMPARE(data->getMin(c), lows[c]);
        QCOMPARE(data->getMax(c), highs[c]);
    }
}

// Live stacking takes mono and RGB subs only: a FITS cube with another number of planes is skipped
void TestFitsData::testStackCubeSubs()
{
    QTemporaryDir stackDir;
    QVERIFY(stackDir.isValid());
    const int width = 16, height = 16;
    std::vector<uint16_t> cube = cubePixels(width, height, 4);
    for (int i = 0; i < 3; i++)
        QVERIFY(writeImage(stackDir.filePath(QString("cube%1.fits").arg(i)), USHORT_IMG, TUSHORT, width, height, 4, cube));

    StackController controller;
    QSignalSpy readySpy(&controller, &StackController::stackReady);
    QSignalSpy failedSpy(&controller, &StackController::stackFailed);
    StackData params {};
    params.calcSNR = false;
    params.alignMethod = StackAlignMethod::NONE;
    params.numInMem = 0;
    params.stackingMethod = StackingMethod::SIGMA;
    params.rejectTrailedSubs = false;
    params.postProcessing.postProcess = false;
    controller.start(QStringList { stackDir.path() }, params);
    QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() + failedSpy.count() > 0, 60000);
    QCOMPARE(failedSpy.count(), 1);
    QCOMPARE(readySpy.count(), 0);

    // A mono sub stacks with the cubes still in the folder
    QVERIFY(writeSyntheticFrame(stackDir.filePath("mono.fits"), width, height, 1234));
    StackController monoController;
    QSignalSpy monoReadySpy(&monoController, &StackController::stackReady);
    QSignalSpy monoFailedSpy(&monoController, &StackController::stackFailed);
    monoController.start(QStringList { stackDir.path() }, params);
    QTRY_VERIFY_WITH_TIMEOUT(monoReadySpy.count() + monoFailedSpy.count() > 0, 60000);
    QCOMPARE(monoFailedSpy.count(), 0);
    const cv::Mat stacked = monoController.imageData()->stackedImageMat();
    QCOMPARE(stacked.channels(), 1);
    QCOMPARE(cv::mean(stacked)[0], 1234.0);
}

QTEST_GUILESS_MAIN(TestFitsData)
