/*
    SPDX-FileCopyrightText: 2026 KStars Contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "Options.h"
#include "skycomponents/catalogscomponent.h"
#include "skyobjects/catalogobject.h"
#include "skyobjects/skyobject.h"
#include "skyqpainter.h"

#include <QColor>
#include <QImage>
#include <QPen>
#include <QTest>
#include <cmath>

/**
 * @brief Tests SkyQPainter symbol rendering and label offsets for RADIO_SOURCE and MULT_STAR (Bug 385327).
 */
class TestCatalogObject : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testRadioSourceLabelOffset();
        void testRadioSourceAndMultStarSymbols();
        void testExtendedRadioSymbolAndVisibility();

    private:
        static QImage renderSymbol(SkyObject::TYPE type, float size, int canvasSize = 64);
        static int countForegroundPixels(const QImage &img, const QColor &bg);
};

void TestCatalogObject::initTestCase()
{
    KTEST_BEGIN();
}

void TestCatalogObject::cleanupTestCase()
{
    KTEST_END();
}

QImage TestCatalogObject::renderSymbol(SkyObject::TYPE type, float size, int canvasSize)
{
    QImage img(canvasSize, canvasSize, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::black);

    const double center = 0.5 * canvasSize;
    SkyQPainter painter(&img);
    painter.QPainter::begin(&img);
    painter.setPen(QPen(Qt::white, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawDeepSkySymbol(QPointF(center, center), static_cast<int>(type), size, 1.0f, 0.0f);
    painter.QPainter::end();

    return img;
}

int TestCatalogObject::countForegroundPixels(const QImage &img, const QColor &bg)
{
    int count = 0;
    const QRgb bgRgb = bg.rgba();
    for (int y = 0; y < img.height(); ++y)
    {
        for (int x = 0; x < img.width(); ++x)
        {
            if (img.pixel(x, y) != bgRgb)
                ++count;
        }
    }
    return count;
}

void TestCatalogObject::testRadioSourceLabelOffset()
{
    Options::setZoomFactor(2000.0);

    const CatalogObject pointStar(CatalogObject::oid{}, SkyObject::CATALOG_STAR, dms{ 10.0 }, dms{ 20.0 },
                                  8.0f, QStringLiteral("CatStar"));
    const CatalogObject pointRadio(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 10.0 }, dms{ 20.0 },
                                   NaN::f, QStringLiteral("PSR Test"), QString(), QString(), -1,
                                   0.0f, 0.0f, 0.0, 42.5f);

    QVERIFY(pointStar.labelOffset() > 4.0);
    QVERIFY(pointRadio.labelOffset() > 4.0);

    // 3CRR extended sources provide LAS (major_axis) without minor_axis (b = 0).
    // e() draws a full circular diameter of 45', so labelOffset() must not halve the radius.
    const CatalogObject extended3c31(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 16.854 }, dms{ 32.4126 },
                                     NaN::f, QStringLiteral("3C 31"), QString(), QStringLiteral("3C31"),
                                     -1, 45.0f, 0.0f, 0.0, 18.3f);
    const double fullPixelDiameter = 45.0 * dms::PI * Options::zoomFactor() / 10800.0;
    QVERIFY(extended3c31.labelOffset() >= 0.5 * fullPixelDiameter);
    QVERIFY(pointRadio.labelOffset() >= 8.0);
}

void TestCatalogObject::testRadioSourceAndMultStarSymbols()
{
    Options::setZoomFactor(20000.0);
    const QImage unknownZoomed   = renderSymbol(SkyObject::TYPE_UNKNOWN, 20.0f);
    const QImage radioZoomed     = renderSymbol(SkyObject::RADIO_SOURCE, 20.0f);
    const QImage pnZoomed        = renderSymbol(SkyObject::PLANETARY_NEBULA, 20.0f);
    const QImage clusterZoomed   = renderSymbol(SkyObject::GALAXY_CLUSTER, 20.0f);
    const QImage multZoomed      = renderSymbol(SkyObject::MULT_STAR, 20.0f);

    QVERIFY(radioZoomed != unknownZoomed);
    QVERIFY(radioZoomed != pnZoomed);
    QVERIFY(radioZoomed != clusterZoomed);
    QVERIFY(multZoomed != unknownZoomed);
    QVERIFY(countForegroundPixels(radioZoomed, Qt::black) > 10);
    QVERIFY(countForegroundPixels(multZoomed, Qt::black) > 10);

    // At default zoom (size ~ 0.58 px for a=0), radio sources must draw a visible symbol rather than 0-1 pixels.
    Options::setZoomFactor(2000.0);
    const QImage radioDefaultZoom = renderSymbol(SkyObject::RADIO_SOURCE, 0.58f);
    QVERIFY(countForegroundPixels(radioDefaultZoom, Qt::black) >= 4);
}

void TestCatalogObject::testExtendedRadioSymbolAndVisibility()
{
    // 1. Large extended radio source (200 px diameter => 100 px radius): Option B draws a dash-dot
    //    perimeter with paired side wave arcs (rx + 5.5, rx + 11) and keeps the top/bottom/diagonal clear.
    const QImage largeRadio = renderSymbol(SkyObject::RADIO_SOURCE, 200.0f, 300);
    const QRgb bgRgb = QColor(Qt::black).rgba();
    auto hasPixelsAround = [&](int cx, int cy, int halfBox)
    {
        for (int dy = -halfBox; dy <= halfBox; ++dy)
        {
            for (int dx = -halfBox; dx <= halfBox; ++dx)
            {
                if (largeRadio.pixel(cx + dx, cy + dy) != bgRgb)
                    return true;
            }
        }
        return false;
    };

    // Paired outer wave arcs on right/left flanks (100 + 5.5 = 105.5 and 100 + 11 = 111 px)
    QVERIFY(hasPixelsAround(150 + 106, 150, 2));
    QVERIFY(hasPixelsAround(150 + 111, 150, 2));
    QVERIFY(hasPixelsAround(150 - 106, 150, 2));
    QVERIFY(hasPixelsAround(150 - 111, 150, 2));
    // No outer arcs or protruding ticks above/below or outside the diagonal corners
    QVERIFY(!hasPixelsAround(150, 150 - 108, 2));
    QVERIFY(!hasPixelsAround(150 + 82, 150 + 82, 2));
    // Dash-dot perimeter must include both drawn dashes and background gaps along the upper arc
    int perimeterArcHits = 0;
    for (int dx = -30; dx <= 30; ++dx)
    {
        const int py = 150 - static_cast<int>(std::lround(std::sqrt(100.0 * 100.0 - dx * dx)));
        if (hasPixelsAround(150 + dx, py, 1))
            ++perimeterArcHits;
    }
    QVERIFY(perimeterArcHits > 15 && perimeterArcHits < 61);

    // Clear central interior so optical host galaxies remain unobscured
    for (int y = 140; y <= 160; ++y)
    {
        for (int x = 140; x <= 160; ++x)
            QCOMPARE(largeRadio.pixel(x, y), bgRgb);
    }

    // 2. Compact 3CRR radio sources (e.g. 3C 48: LAS=0.4", Flux=60 Jy, NaN mag) must not be culled
    //    by the optical 22 mag/arcsec^2 surface-brightness filter, while PGC-like galaxies remain culled.
    const CatalogObject compact3c48(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 24.422 }, dms{ 33.1598 },
                                    NaN::f, QStringLiteral("3C 48"), QString(), QStringLiteral("3C48"),
                                    -1, 0.4f / 60.0f, 0.0f, 0.0, 60.0f);
    const CatalogObject pgcGalaxy(CatalogObject::oid{}, SkyObject::GALAXY, dms{ 24.422 }, dms{ 33.1598 },
                                  NaN::f, QStringLiteral("PGC Compact"));

    const double wideZoom  = 1000.0;
    const double deepZoom  = 20000.0;
    const double wideScale = dms::PI * wideZoom / 10800.0;
    const double deepScale = dms::PI * deepZoom / 10800.0;

    QVERIFY(CatalogsComponent::shouldDrawUnknownMagObject(compact3c48, wideScale, 1.0, wideZoom));
    QVERIFY(CatalogsComponent::shouldDrawUnknownMagObject(compact3c48, deepScale, 16.0, deepZoom));
    QVERIFY(!CatalogsComponent::shouldDrawUnknownMagObject(pgcGalaxy, wideScale, 1.0, wideZoom));
}

QTEST_MAIN(TestCatalogObject)

#include "test_catalogobject.moc"
