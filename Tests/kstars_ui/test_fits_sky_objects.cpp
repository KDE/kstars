/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "config-kstars.h"

#include "kstars_ui_tests.h"

#include "Options.h"
#include "fitsviewer/fitscommon.h"
#include "fitsviewer/fitsdata.h"
#include "fitsviewer/fitsskyobject.h"
#include "skyobjects/skyobject.h"

#include <QTemporaryDir>
#include <QTest>

#include <fitsio.h>

#include <vector>

/**
 * @brief The sky objects the FITS Viewer finds in a plate-solved image.
 *
 * A color image has a third axis, so its WCS has three axes, and projecting objects into it wrote past the
 * two-element coordinate buffers of FITSData::findObjectsInImage() (Sentry KSTARS-WC) and findWCSBounds().
 */
class TestFITSSkyObjects : public QObject
{
        Q_OBJECT

    private slots:
        void testSkyObjects_data();
        void testSkyObjects();
};

namespace
{
// Betelgeuse, J2000
constexpr double RA = 88.792939;
constexpr double DEC = 7.407064;
constexpr long WIDTH = 400;
constexpr long HEIGHT = 300;

bool writeImage(const QString &path, int channels)
{
    fitsfile *fptr = nullptr;
    int status = 0;
    long naxes[3] = {WIDTH, HEIGHT, channels};
    long fpixel[3] = {1, 1, 1};
    std::vector<short> pixels(WIDTH * HEIGHT * channels, 100);
    double crval1 = RA, crval2 = DEC, crpix1 = (WIDTH + 1) / 2.0, crpix2 = (HEIGHT + 1) / 2.0;
    double cdelt1 = -0.002, cdelt2 = 0.002, equinox = 2000;
    char ctype1[] = "RA---TAN", ctype2[] = "DEC--TAN";

    fits_create_file(&fptr, QString("!%1").arg(path).toLocal8Bit().constData(), &status);
    fits_create_img(fptr, SHORT_IMG, channels == 1 ? 2 : 3, naxes, &status);
    fits_write_pix(fptr, TSHORT, fpixel, pixels.size(), pixels.data(), &status);
    fits_update_key(fptr, TSTRING, "CTYPE1", ctype1, nullptr, &status);
    fits_update_key(fptr, TSTRING, "CTYPE2", ctype2, nullptr, &status);
    fits_update_key(fptr, TDOUBLE, "CRVAL1", &crval1, nullptr, &status);
    fits_update_key(fptr, TDOUBLE, "CRVAL2", &crval2, nullptr, &status);
    fits_update_key(fptr, TDOUBLE, "CRPIX1", &crpix1, nullptr, &status);
    fits_update_key(fptr, TDOUBLE, "CRPIX2", &crpix2, nullptr, &status);
    fits_update_key(fptr, TDOUBLE, "CDELT1", &cdelt1, nullptr, &status);
    fits_update_key(fptr, TDOUBLE, "CDELT2", &cdelt2, nullptr, &status);
    fits_update_key(fptr, TDOUBLE, "EQUINOX", &equinox, nullptr, &status);
    fits_close_file(fptr, &status);
    return status == 0;
}
}

void TestFITSSkyObjects::testSkyObjects_data()
{
    QTest::addColumn<int>("channels");

    QTest::newRow("mono") << 1;
    QTest::newRow("color") << 3;
}

void TestFITSSkyObjects::testSkyObjects()
{
    QFETCH(int, channels);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("betelgeuse.fits");
    QVERIFY(writeImage(path, channels));

    FITSData data;
    QVERIFY(data.loadFromFile(path).result());
    QCOMPARE(data.channels(), channels);
    QVERIFY2(data.loadWCS(), qPrintable(data.getLastError()));

    // The image bounds surround its center and span its height
    double minRA, maxRA, minDec, maxDec;
    QVERIFY2(data.findWCSBounds(minRA, maxRA, minDec, maxDec), qPrintable(data.getLastError()));
    QVERIFY(minRA < RA && RA < maxRA);
    QVERIFY(minDec < DEC && DEC < maxDec);
    QVERIFY2(qAbs(maxDec - minDec - HEIGHT * 0.002) < 0.01, qPrintable(QString("%1 %2").arg(minDec).arg(maxDec)));

    Options::setFitsCatalog(CAT_SKYMAP);
    QVERIFY(data.searchObjects()); // Must NOT crash

    // Betelgeuse is found in the center of the image
    const auto &objects = data.getSkyObjects();
    auto betelgeuse = std::find_if(objects.cbegin(), objects.cend(), [](FITSSkyObject * object)
    {
        return object->skyObject()->name() == "Betelgeuse";
    });
    QVERIFY(betelgeuse != objects.cend());
    QVERIFY(qAbs((*betelgeuse)->x() - WIDTH / 2) <= 2);
    QVERIFY(qAbs((*betelgeuse)->y() - HEIGHT / 2) <= 2);
}

QTEST_KSTARS_MAIN(TestFITSSkyObjects)

#include "test_fits_sky_objects.moc"
