/*
    SPDX-FileCopyrightText: 2026 KStars Contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "Options.h"
#include "skyobjects/catalogobject.h"
#include "skyobjects/skyobject.h"
#include "skyqpainter.h"

#include <QColor>
#include <QImage>
#include <QPen>
#include <QTest>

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

    private:
        static QImage renderSymbol(SkyObject::TYPE type, float size);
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

QImage TestCatalogObject::renderSymbol(SkyObject::TYPE type, float size)
{
    QImage img(64, 64, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::black);

    SkyQPainter painter(&img);
    painter.QPainter::begin(&img);
    painter.setPen(QPen(Qt::white, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawDeepSkySymbol(QPointF(32.0, 32.0), static_cast<int>(type), size, 1.0f, 0.0f);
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
}

void TestCatalogObject::testRadioSourceAndMultStarSymbols()
{
    Options::setZoomFactor(20000.0);
    const QImage unknownZoomed = renderSymbol(SkyObject::TYPE_UNKNOWN, 20.0f);
    const QImage radioZoomed   = renderSymbol(SkyObject::RADIO_SOURCE, 20.0f);
    const QImage multZoomed    = renderSymbol(SkyObject::MULT_STAR, 20.0f);

    QVERIFY(radioZoomed != unknownZoomed);
    QVERIFY(multZoomed != unknownZoomed);
    QVERIFY(countForegroundPixels(radioZoomed, Qt::black) > 10);
    QVERIFY(countForegroundPixels(multZoomed, Qt::black) > 10);

    // At default zoom (size ~ 0.58 px for a=0), radio sources must draw a visible symbol rather than 0-1 pixels.
    Options::setZoomFactor(2000.0);
    const QImage radioDefaultZoom = renderSymbol(SkyObject::RADIO_SOURCE, 0.58f);
    QVERIFY(countForegroundPixels(radioDefaultZoom, Qt::black) >= 4);
}

QTEST_MAIN(TestCatalogObject)

#include "test_catalogobject.moc"
