/*
    SPDX-FileCopyrightText: 2026 Salman Naheed <naheedsa@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

/*
 * Tests for the Align effective FOV conversions: focal length and pixel scale from a measured field of view,
 * and the effective focal length that Align restores from the stored effective FOV after a restart.
 */

#include "ekos/align/alignfov.h"

#include <QTest>

#include <cmath>

using namespace Ekos;

namespace
{
// Field of view in arcminutes, as Align::calculateFOV() calculates it from the focal length
double telescopeFOV(int widthPx, double pixelUm, double focalLength)
{
    return AlignFOV::ArcsecPerRadian * widthPx * pixelUm / 1000.0 / focalLength / 60.0;
}

double lensFOV(int widthPx, double pixelUm, double focalLength)
{
    return 2 * std::atan(widthPx * (pixelUm / 1000.0) / (2 * focalLength)) * 180.0 / M_PI * 60.0;
}
}

class TestAlignFOV : public QObject
{
        Q_OBJECT

    private slots:
        void testFocalLengthFromFOV_data();
        void testFocalLengthFromFOV();
        void testFocalLengthFromFOVInvalid();
        void testPixelScaleFromFOV_data();
        void testPixelScaleFromFOV();
        void testEffectiveFocalLength_data();
        void testEffectiveFocalLength();
        void testRestoreAfterRestart();
};

void TestAlignFOV::testFocalLengthFromFOV_data()
{
    QTest::addColumn<int>("widthPx");
    QTest::addColumn<double>("pixelUm");
    QTest::addColumn<double>("focalLength");
    QTest::addColumn<bool>("lens");

    QTest::newRow("refractor 903mm") << 1280 << 3.76 << 903.0 << false;
    QTest::newRow("C11 with 0.63x reducer") << 5184 << 4.3 << 1764.0 << false;
    QTest::newRow("short refractor 210mm") << 1280 << 2.4 << 210.0 << false;
    QTest::newRow("lens 50mm") << 6000 << 3.9 << 50.0 << true;
    QTest::newRow("lens 14mm wide field") << 6000 << 3.9 << 14.0 << true;
}

void TestAlignFOV::testFocalLengthFromFOV()
{
    QFETCH(int, widthPx);
    QFETCH(double, pixelUm);
    QFETCH(double, focalLength);
    QFETCH(bool, lens);

    // Converting the FOV that Align calculates for a focal length back must give the same focal length
    const double fov = lens ? lensFOV(widthPx, pixelUm, focalLength) : telescopeFOV(widthPx, pixelUm, focalLength);
    QVERIFY(std::abs(AlignFOV::focalLengthFromFOV(fov, widthPx, pixelUm, lens) - focalLength) < 1e-6);
}

void TestAlignFOV::testFocalLengthFromFOVInvalid()
{
    QCOMPARE(AlignFOV::focalLengthFromFOV(0, 1280, 3.76, false), -1.0);
    QCOMPARE(AlignFOV::focalLengthFromFOV(-18.3, 1280, 3.76, false), -1.0);
    QCOMPARE(AlignFOV::focalLengthFromFOV(18.3, 0, 3.76, false), -1.0);
    QCOMPARE(AlignFOV::focalLengthFromFOV(18.3, 1280, 0, true), -1.0);
}

void TestAlignFOV::testPixelScaleFromFOV_data()
{
    QTest::addColumn<double>("fovWidth");
    QTest::addColumn<int>("widthPx");
    QTest::addColumn<int>("binning");
    QTest::addColumn<double>("expected");

    QTest::newRow("bin 1") << 18.281869 << 1280 << 1 << 0.856963;
    QTest::newRow("bin 2") << 18.281869 << 1280 << 2 << 1.713925;
    QTest::newRow("bin 4") << 18.281869 << 1280 << 4 << 3.427850;
    QTest::newRow("no fov") << 0.0 << 1280 << 1 << -1.0;
    QTest::newRow("no width") << 18.3 << 0 << 1 << -1.0;
    QTest::newRow("no binning") << 18.3 << 1280 << 0 << -1.0;
}

void TestAlignFOV::testPixelScaleFromFOV()
{
    QFETCH(double, fovWidth);
    QFETCH(int, widthPx);
    QFETCH(int, binning);
    QFETCH(double, expected);

    QVERIFY(std::abs(AlignFOV::pixelScaleFromFOV(fovWidth, widthPx, binning) - expected) < 1e-5);
}

void TestAlignFOV::testEffectiveFocalLength_data()
{
    QTest::addColumn<double>("measured");
    QTest::addColumn<double>("focalLength");
    QTest::addColumn<double>("reducer");
    QTest::addColumn<double>("expected");

    QTest::newRow("longer than nominal") << 905.0 << 903.0 << 1.0 << 905.0;
    QTest::newRow("shorter than nominal") << 895.0 << 903.0 << 1.0 << 895.0;
    QTest::newRow("with reducer") << 1759.0 << 2800.0 << 0.63 << 1759.0 / 0.63;
    QTest::newRow("with barlow") << 1820.0 << 900.0 << 2.0 << 910.0;
    QTest::newRow("same as nominal") << 903.0 << 903.0 << 1.0 << -1.0;
    QTest::newRow("within tolerance") << 903.9 << 903.0 << 1.0 << -1.0;
    QTest::newRow("within tolerance with reducer") << 1764.5 << 2800.0 << 0.63 << -1.0;
    QTest::newRow("no measurement") << -1.0 << 903.0 << 1.0 << -1.0;
    QTest::newRow("no focal length") << 905.0 << -1.0 << 1.0 << -1.0;
    QTest::newRow("no reducer") << 905.0 << 903.0 << -1.0 << -1.0;
}

void TestAlignFOV::testEffectiveFocalLength()
{
    QFETCH(double, measured);
    QFETCH(double, focalLength);
    QFETCH(double, reducer);
    QFETCH(double, expected);

    QVERIFY(std::abs(AlignFOV::effectiveFocalLength(measured, focalLength, reducer) - expected) < 1e-9);
}

void TestAlignFOV::testRestoreAfterRestart()
{
    // Values from a reproduction with the CCD simulator: a 903 mm train, frames rendered at 906 mm. The first solve
    // measured an 18.281869' wide field, which Align stored as the effective FOV.
    const int widthPx = 1280;
    const double pixelUm = 3.76;
    const double focalLength = 903;
    const double storedFOVWidth = 18.281869;

    // After a restart, Align restores the effective focal length from the stored effective FOV
    const double measured = AlignFOV::focalLengthFromFOV(storedFOVWidth, widthPx, pixelUm, false);
    const double effective = AlignFOV::effectiveFocalLength(measured, focalLength, 1.0);
    QVERIFY(effective > 0);
    QVERIFY(std::abs(effective - 905.0) < 0.1);

    // The restored pixel scale is the measured one, not the nominal one. With the nominal pixel scale, the next solve
    // saw a difference below the 0.005"/px update threshold and never updated the effective focal length.
    const double nominalScale = telescopeFOV(widthPx, pixelUm, focalLength) * 60.0 / widthPx;
    const double restoredScale = AlignFOV::pixelScaleFromFOV(storedFOVWidth, widthPx, 1);
    QVERIFY(std::abs(restoredScale - nominalScale) > 0.001);
    QVERIFY(std::abs(restoredScale - 0.856963) < 1e-5);
}

QTEST_GUILESS_MAIN(TestAlignFOV)

#include "testalignfov.moc"
