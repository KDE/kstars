/*
    SPDX-FileCopyrightText: 2020 Hy Murveit <hy@murveit.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../indi/indiproperty.h"
#include "ekos/guide/internalguide/guidestars.h"
#include "fitsviewer/fitsdata.h"
#include "config-kstars.h"

#include "../../testhelpers.h"

#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtTest/QTest>
#else
#include <QTest>
#endif

#include <QElapsedTimer>
#include <QObject>
#include <QRandomGenerator>

#include <fitsio.h>

#include <cmath>

// The high-level methods, selectGuideStar() and findGuideStar() are only tested
// with synthetic star fields (local star search tests below).

class TestGuideStars : public QObject
{
        Q_OBJECT

    public:
        /** @short Constructor */
        TestGuideStars();

        /** @short Destructor */
        ~TestGuideStars() override = default;

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void basicTest();
        void calibrationTest();
        void testCalibrationOptics_data();
        void testCalibrationOptics();
        void testCalibrationOpticsOldFormats_data();
        void testCalibrationOpticsOldFormats();
        void testFindGuideStar();

        void testLocalSearchWindows();
        void testLocalSearchMatchesFullFrame();
        void testLocalSearchFallsBackToFullFrame();
        void testLocalSearchRules();

    private:
        // A serialized calibration made with the given camera and optics
        static QString savedCalibration(const Calibration::Optics &o);
};

#include "testguidestars.moc"
#include "Options.h"

TestGuideStars::TestGuideStars() : QObject()
{
}

void TestGuideStars::initTestCase()
{
    KTEST_BEGIN();
}

void TestGuideStars::cleanupTestCase()
{
    KTEST_END();
}

Edge makeEdge(float x, float y);

namespace
{
// A star in a synthetic guide frame.
struct TestStar
{
    double x;
    double y;
    double peak;
};

constexpr int FrameWidth = 1280;
constexpr int FrameHeight = 960;

// Random, well separated stars, away from the image edges.
QList<TestStar> makeStarList(int count, quint32 seed)
{
    QRandomGenerator rng(seed);
    QList<TestStar> stars;
    constexpr int border = 90;
    constexpr double minSeparation = 30;
    int attempts = 0;
    while (stars.size() < count && attempts++ < 10000)
    {
        const double x = border + rng.bounded(FrameWidth - 2 * border) + rng.generateDouble();
        const double y = border + rng.bounded(FrameHeight - 2 * border) + rng.generateDouble();
        bool tooClose = false;
        for (const auto &star : stars)
        {
            if (std::hypot(star.x - x, star.y - y) < minSeparation)
            {
                tooClose = true;
                break;
            }
        }
        if (!tooClose)
            stars.append({x, y, 2000.0 + rng.bounded(28000)});
    }
    return stars;
}

// Renders a 16-bit guide frame with Gaussian stars, shifted by dx,dy, on a flat noisy sky.
QSharedPointer<FITSData> makeGuideFrame(const QList<TestStar> &stars, double dx, double dy, quint32 noiseSeed)
{
    constexpr double sky = 1000, noise = 15, sigma = 1.6;
    QVector<double> image(FrameWidth * FrameHeight);
    QRandomGenerator rng(noiseSeed);
    for (auto &pixel : image)
    {
        // Box-Muller
        const double u1 = std::max(rng.generateDouble(), 1e-12);
        const double u2 = rng.generateDouble();
        pixel = sky + noise * std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * M_PI * u2);
    }
    for (const auto &star : stars)
    {
        const double cx = star.x + dx, cy = star.y + dy;
        for (int y = std::max(0, int(cy) - 10); y <= std::min(FrameHeight - 1, int(cy) + 10); ++y)
            for (int x = std::max(0, int(cx) - 10); x <= std::min(FrameWidth - 1, int(cx) + 10); ++x)
                image[y * FrameWidth + x] += star.peak * std::exp(-((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (2 * sigma * sigma));
    }
    QVector<quint16> pixels(image.size());
    for (int i = 0; i < image.size(); ++i)
        pixels[i] = static_cast<quint16>(qBound(0.0, image[i], 65535.0));

    fitsfile *fptr = nullptr;
    void *fitsBuffer = nullptr;
    size_t fitsSize = 0;
    int status = 0;
    long naxes[2] = { FrameWidth, FrameHeight };
    fits_create_memfile(&fptr, &fitsBuffer, &fitsSize, 2880, realloc, &status);
    fits_create_img(fptr, USHORT_IMG, 2, naxes, &status);
    fits_write_img(fptr, TUSHORT, 1, pixels.size(), pixels.data(), &status);
    fits_flush_file(fptr, &status);
    fits_close_file(fptr, &status);
    if (status != 0)
    {
        free(fitsBuffer);
        return {};
    }
    QByteArray buffer(static_cast<const char *>(fitsBuffer), static_cast<int>(fitsSize));
    free(fitsBuffer);

    QSharedPointer<FITSData> data(new FITSData(FITS_GUIDE));
    data->setExtension("fits");
    if (!data->loadFromBuffer(buffer))
        return {};
    return data;
}

Calibration makeCalibration()
{
    dms ra, dec;
    ra.setFromString("120:30:40");
    dec.setFromString("10:20:30");
    Calibration cal;
    cal.setParameters(3e-3, 3e-3, 750.0, 1, 1, ISD::Mount::PIER_EAST, ra, dec);
    return cal;
}

void setMultiStarOptions()
{
    Options::setGuideOptionsProfile(0);
    Options::setMinDetectionsSEPMultistar(5);
    Options::setMaxMultistarReferenceStars(10);
    Options::setGuideMaxHFR(4.5);
    Options::setAlwaysInventGuideStar(true);
}
}  // namespace

void TestGuideStars::testLocalSearchWindows()
{
    setMultiStarOptions();
    GuideStars gs;
    QList<Edge> refs;
    refs << makeEdge(100, 100)    // guide star
         << makeEdge(140, 110)    // its window overlaps the guide star's window
         << makeEdge(500, 300)
         << makeEdge(10, 10)      // near the corner: window gets clipped
         << makeEdge(-50, 300)    // outside the image: no window
         << makeEdge(900, 700);
    gs.setupStarCorrespondence(refs, 0);

    // No position from a successful correspondence yet: no windows.
    QVERIFY(gs.localSearchWindows(1000, 800).isEmpty());

    // The stars moved by (3, -2) pixels since the references were taken.
    gs.m_LastGuideStarX = 103;
    gs.m_LastGuideStarY = 98;
    gs.m_HaveLastGuideStarPosition = true;
    const QList<QRect> windows = gs.localSearchWindows(1000, 800);

    QCOMPARE(windows.size(), 4);
    const QRect image(0, 0, 1000, 800);
    for (int i = 0; i < windows.size(); ++i)
    {
        QVERIFY(image.contains(windows[i]));
        for (int j = i + 1; j < windows.size(); ++j)
            QVERIFY(!windows[i].intersects(windows[j]));
    }
    // Every expected star position that is inside the image is covered by a window.
    for (const QPoint &expected :
            {
                QPoint(103, 98), QPoint(143, 108), QPoint(503, 298), QPoint(13, 8), QPoint(903, 698)
            })
    {
        bool covered = false;
        for (const auto &window : windows)
            covered |= window.contains(expected);
        QVERIFY2(covered, qPrintable(QString("(%1,%2) not covered").arg(expected.x()).arg(expected.y())));
    }
}

void TestGuideStars::testLocalSearchMatchesFullFrame()
{
#ifndef HAVE_STELLARSOLVER
    QSKIP("Needs StellarSolver for star detection.");
#endif
    setMultiStarOptions();
    const auto stars = makeStarList(40, 1234);
    auto frame0 = makeGuideFrame(stars, 0, 0, 1);
    QVERIFY(frame0);

    QSharedPointer<GuideView> view;
    GuideStars fullGS, localGS;
    for (GuideStars *gs :
            {
                &fullGS, &localGS
            })
    {
        gs->setCalibration(makeCalibration());
        QVERIFY(gs->selectGuideStar(frame0).x() >= 0);
        // First guiding frame: always a full-frame search.
        gs->setLocalSearchAllowed(true);
        QVERIFY(gs->findGuideStar(frame0, QRect(), view, true).x >= 0);
        QVERIFY(!gs->lastSearchWasLocal());
    }
    localGS.setLocalSearchEnabled(true);
    const auto target = fullGS.starCorrespondence.reference(fullGS.starCorrespondence.guideStar());

    const QList<QPointF> shifts = {{0.4, -0.3}, {1.7, 0.9}, {-2.6, 3.1}, {4.2, -4.8}, {-6.5, -1.2}, {2.2, 7.4}};
    qint64 fullNs = 0, localNs = 0;
    quint32 seed = 10;
    for (const auto &shift : shifts)
    {
        auto frame = makeGuideFrame(stars, shift.x(), shift.y(), seed++);
        QVERIFY(frame);

        QElapsedTimer timer;
        timer.start();
        const auto full = fullGS.findGuideStar(frame, QRect(), view, false);
        fullNs += timer.nsecsElapsed();
        timer.restart();
        const auto local = localGS.findGuideStar(frame, QRect(), view, false);
        localNs += timer.nsecsElapsed();

        QVERIFY(full.x >= 0 && full.y >= 0);
        QVERIFY(!fullGS.lastSearchWasLocal());
        QVERIFY(localGS.lastSearchWasLocal());
        QVERIFY2(std::abs(full.x - local.x) < 0.05 && std::abs(full.y - local.y) < 0.05,
                 qPrintable(QString("full %1,%2 local %3,%4").arg(full.x).arg(full.y).arg(local.x).arg(local.y)));

        // The drift that guiding uses must match as well.
        double fullRA = 0, fullDEC = 0, localRA = 0, localDEC = 0;
        QVERIFY(fullGS.getDrift(1.0, target.x, target.y, &fullRA, &fullDEC));
        QVERIFY(localGS.getDrift(1.0, target.x, target.y, &localRA, &localDEC));
        QVERIFY2(std::abs(fullRA - localRA) < 0.05 && std::abs(fullDEC - localDEC) < 0.05,
                 qPrintable(QString("drift full %1,%2 local %3,%4").arg(fullRA).arg(fullDEC).arg(localRA).arg(localDEC)));

        // SNR feeds lost-star decisions: it must not jump when switching between the searches.
        QVERIFY(fullGS.getGuideStarSNR() > 0);
        QVERIFY2(std::abs(fullGS.getGuideStarSNR() - localGS.getGuideStarSNR()) < 0.1 * fullGS.getGuideStarSNR(),
                 qPrintable(QString("SNR full %1 local %2").arg(fullGS.getGuideStarSNR()).arg(localGS.getGuideStarSNR())));
    }
    qInfo() << QString("Star search per frame (%1x%2): full frame %3 ms, local %4 ms")
            .arg(FrameWidth).arg(FrameHeight)
            .arg(fullNs / 1e6 / shifts.size(), 0, 'f', 1).arg(localNs / 1e6 / shifts.size(), 0, 'f', 1);
}

void TestGuideStars::testLocalSearchFallsBackToFullFrame()
{
#ifndef HAVE_STELLARSOLVER
    QSKIP("Needs StellarSolver for star detection.");
#endif
    setMultiStarOptions();
    const auto stars = makeStarList(40, 4321);
    auto frame0 = makeGuideFrame(stars, 0, 0, 1);
    QVERIFY(frame0);

    QSharedPointer<GuideView> view;
    GuideStars fullGS, localGS;
    for (GuideStars *gs :
            {
                &fullGS, &localGS
            })
    {
        gs->setCalibration(makeCalibration());
        QVERIFY(gs->selectGuideStar(frame0).x() >= 0);
        gs->setLocalSearchAllowed(true);
        QVERIFY(gs->findGuideStar(frame0, QRect(), view, true).x >= 0);
    }
    localGS.setLocalSearchEnabled(true);

    // The stars jumped far beyond the search windows (e.g. a gust or a bump):
    // the same call must fall back to the full frame and still find the guide star.
    auto jumped = makeGuideFrame(stars, 55.0, -48.0, 2);
    const auto full = fullGS.findGuideStar(jumped, QRect(), view, false);
    const auto local = localGS.findGuideStar(jumped, QRect(), view, false);
    QVERIFY(full.x >= 0);
    QVERIFY(!localGS.lastSearchWasLocal());
    QVERIFY(std::abs(full.x - local.x) < 0.01 && std::abs(full.y - local.y) < 0.01);

    // From the new position, the local search works again.
    auto next = makeGuideFrame(stars, 55.6, -47.5, 3);
    const auto full2 = fullGS.findGuideStar(next, QRect(), view, false);
    const auto local2 = localGS.findGuideStar(next, QRect(), view, false);
    QVERIFY(localGS.lastSearchWasLocal());
    QVERIFY(std::abs(full2.x - local2.x) < 0.05 && std::abs(full2.y - local2.y) < 0.05);

    // A frame without stars (e.g. clouds): nothing is found, nothing is invented.
    QList<TestStar> noStars;
    auto empty = makeGuideFrame(noStars, 0, 0, 4);
    const auto lost = localGS.findGuideStar(empty, QRect(), view, false);
    QVERIFY(lost.x < 0);
    QVERIFY(!localGS.lastSearchWasLocal());
    // After a lost star the next frame searches the full frame again.
    auto back = makeGuideFrame(stars, 55.8, -47.2, 5);
    QVERIFY(localGS.findGuideStar(back, QRect(), view, false).x >= 0);
    QVERIFY(!localGS.lastSearchWasLocal());
}

void TestGuideStars::testLocalSearchRules()
{
#ifndef HAVE_STELLARSOLVER
    QSKIP("Needs StellarSolver for star detection.");
#endif
    setMultiStarOptions();
    const auto stars = makeStarList(40, 99);
    auto frame0 = makeGuideFrame(stars, 0, 0, 1);
    auto frame1 = makeGuideFrame(stars, 0.8, -0.6, 2);
    QVERIFY(frame0 && frame1);

    QSharedPointer<GuideView> view;
    GuideStars gs;
    gs.setCalibration(makeCalibration());
    QVERIFY(gs.selectGuideStar(frame0).x() >= 0);
    gs.setLocalSearchEnabled(true);

    // Not allowed (calibration, dithering, settling): full frame.
    gs.setLocalSearchAllowed(false);
    QCOMPARE(QString(gs.localSearchBlocker(false)), QString("not a guiding frame"));
    QVERIFY(gs.findGuideStar(frame0, QRect(), view, false).x >= 0);
    QVERIFY(!gs.lastSearchWasLocal());
    QVERIFY(gs.findGuideStar(frame1, QRect(), view, false).x >= 0);
    QVERIFY(!gs.lastSearchWasLocal());

    // Allowed, but the first guiding frame: full frame.
    gs.setLocalSearchAllowed(true);
    QCOMPARE(QString(gs.localSearchBlocker(true)), QString("first frame"));
    QVERIFY(gs.findGuideStar(frame1, QRect(), view, true).x >= 0);
    QVERIFY(!gs.lastSearchWasLocal());

    // Normal guiding frames: local.
    QVERIFY(gs.localSearchBlocker(false) == nullptr);
    QVERIFY(gs.findGuideStar(frame0, QRect(), view, false).x >= 0);
    QVERIFY(gs.lastSearchWasLocal());

    // Switched off (Subframe unchecked): full frame right away. Back on: local again.
    gs.setLocalSearchEnabled(false);
    QCOMPARE(QString(gs.localSearchBlocker(false)), QString("disabled"));
    QVERIFY(gs.findGuideStar(frame1, QRect(), view, false).x >= 0);
    QVERIFY(!gs.lastSearchWasLocal());
    gs.setLocalSearchEnabled(true);
    QVERIFY(gs.findGuideStar(frame0, QRect(), view, false).x >= 0);
    QVERIFY(gs.lastSearchWasLocal());

    // Periodic safety net: after LocalSearchFullFrameInterval local searches, one full-frame search.
    int localCount = 1;
    bool sawFull = false;
    for (int i = 0; i < GuideStars::LocalSearchFullFrameInterval + 1; ++i)
    {
        const QString reason(gs.localSearchBlocker(false));
        QVERIFY(gs.findGuideStar(i % 2 ? frame0 : frame1, QRect(), view, false).x >= 0);
        if (gs.lastSearchWasLocal())
            localCount++;
        else
        {
            QCOMPARE(reason, QString("periodic full-frame search"));
            sawFull = true;
            break;
        }
    }
    QVERIFY(sawFull);
    QCOMPARE(localCount, GuideStars::LocalSearchFullFrameInterval);
    QVERIFY(gs.findGuideStar(frame1, QRect(), view, false).x >= 0);
    QVERIFY(gs.lastSearchWasLocal());

    // New reference stars (star reselected after a lost star, a new job, ...): full frame first.
    QVERIFY(gs.selectGuideStar(frame0).x() >= 0);
    QCOMPARE(QString(gs.localSearchBlocker(false)), QString("no guide star position yet"));
    QVERIFY(gs.findGuideStar(frame1, QRect(), view, false).x >= 0);
    QVERIFY(!gs.lastSearchWasLocal());
    QVERIFY(gs.findGuideStar(frame0, QRect(), view, false).x >= 0);
    QVERIFY(gs.lastSearchWasLocal());

    // A call without an image (guide frame not shown) must not keep the previous local result.
    QVERIFY(gs.findGuideStar(QSharedPointer<FITSData>(), QRect(), view, false).x < 0);
    QVERIFY(!gs.lastSearchWasLocal());
}

Edge makeEdge(float x, float y)
{
    Edge e;
    e.x = x;
    e.y = y;
    e.HFR = 2.0;
    e.numPixels = 20;
    e.sum = 2000;
    return e;
}

#define CompareFloat(d1,d2) QVERIFY(std::abs((d1) - (d2)) < .001)

void TestGuideStars::basicTest()
{
    Options::setMinDetectionsSEPMultistar(5);
    Options::setMaxMultistarReferenceStars(10);
    GuideStars g;

    // Test setCalibration() and calibration in general.

    // angle in degrees, pixel size in mm, focal length in mm.
    const int binning = 1;
    double angle = 0.0;
    const double pixel_size = 3e-3, focal_length = 750.0;
    dms ra, dec;
    ra.setFromString("120:30:40");
    dec.setFromString("10:20:30");
    ISD::Mount::PierSide side = ISD::Mount::PIER_EAST;

    Calibration cal;
    cal.setParameters(pixel_size, pixel_size, focal_length, binning, binning, side, ra, dec);
    cal.setAngle(angle);
    g.setCalibration(cal);

    // arcseconds = 3600*180/pi * (pix*ccd_pix_sz) / focal_len
    // Then needs to be rotated by the angle. Start with angle = 0;
    double arcsecondsPerPixel = (3600.0 * 180.0 / M_PI) * binning * pixel_size / focal_length;

    double x1 = 10, y1 = 50;
    GuiderUtils::Vector p(x1, y1, 0);
    GuiderUtils::Vector as = cal.convertToArcseconds(p);
    CompareFloat(as.x, arcsecondsPerPixel * x1);
    CompareFloat(as.y, arcsecondsPerPixel * y1);

    // Test computeStarDrift(), computing the distance between two stars in arcseconds
    // using standard sensor coordinate system (x right and y down, 0 upper left, e.g left hand system)
    // and full circle angle. Note: SetAngle() creates rotation matrix with reversed sign!
    double dx = 2.5, dy = 0.7;
    Edge refStar = makeEdge(x1, y1);
    Edge star = makeEdge(x1 + dx, y1 + dy);
    double dRa, dDec;
    g.computeStarDrift(star, refStar, &dRa, &dDec);
    // +dx <-> RA increase, +dy <-> DEC increase
    CompareFloat(dRa, dx * arcsecondsPerPixel);
    CompareFloat(dDec, dy * arcsecondsPerPixel);

    // Change the angle CW to 90, 180 and 270 degrees
    angle = 90.0;
    cal.setAngle(angle);
    g.setCalibration(cal);
    g.computeStarDrift(star, refStar, &dRa, &dDec);
    // +dx <-> DEC decrease, +dy <-> RA increase
    CompareFloat(-dDec, dx * arcsecondsPerPixel);
    CompareFloat(dRa, dy * arcsecondsPerPixel);

    angle = 180.0;
    cal.setAngle(angle);
    g.setCalibration(cal);
    g.computeStarDrift(star, refStar, &dRa, &dDec);
    // +dx <-> RA decrease, +dy <-> DEC decrease
    CompareFloat(-dRa, dx * arcsecondsPerPixel);
    CompareFloat(-dDec, dy * arcsecondsPerPixel);

    angle = 270.0;
    cal.setAngle(angle);
    g.setCalibration(cal);
    g.computeStarDrift(star, refStar, &dRa, &dDec);
    // +dx <-> DEC increase, +dy <-> RA decrease
    CompareFloat(dDec, dx * arcsecondsPerPixel);
    CompareFloat(-dRa, dy * arcsecondsPerPixel);

    // Use angle 0 so changes in x are changes in RA, and y in DEC.
    angle = 0.0;
    cal.setAngle(angle);
    g.setCalibration(cal);

    // Select the guide star.

    // Setup with 5 reference stars--a guide star and 4 others.
    double gstarX = 100, gstarY = 70;
    double gstar1X = 75, gstar1Y = 150;
    double gstar2X = 200, gstar2Y = 500;
    QList<Edge> stars;
    stars.append(makeEdge(gstarX, gstarY));
    stars.append(makeEdge(gstar1X, gstar1Y));
    stars.append(makeEdge(gstar2X, gstar2Y));
    stars.append(makeEdge(250, 800));
    stars.append(makeEdge(300, 800));
    QList<double> scores = { 40, 200, 70, 0, 0};
    QList<double> distances = { 100, 100, 100, 100, 100 };
    QVector3D gstar0 = g.selectGuideStar(stars, scores, 1000, 1000, distances);
    // It should select the highest scoring star (1), as it has the best score
    // and it isn't near an edge (near x,y = 0 or near x,y = 1000).
    CompareFloat(gstar0.x(), gstar1X);
    CompareFloat(gstar0.y(), gstar1Y);

    // If the guide star (#1) position is moved close to the border,
    // the next best star (#2) should be chosen.
    gstar1X = 10;
    stars[1].x = gstar1X;
    QVector3D gstar = g.selectGuideStar(stars, scores, 1000, 1000, distances);
    CompareFloat(gstar.x(), gstar2X);
    CompareFloat(gstar.y(), gstar2Y);

    // Now say that that star 2 has a close neighbor, it should go the #0
    distances[2] = 5;
    gstar = g.selectGuideStar(stars, scores, 1000, 1000, distances);
    CompareFloat(gstar.x(), gstarX);
    CompareFloat(gstar.y(), gstarY);

    // We have a guide star at (100,70) and other stars at
    // (10, 150), (200,500), (250, 800), (300, 800).
    // Normally the detected stars and the mapping from stars to the reference stars
    // is done inside findGuideStar(). To test the internals, we set these directly.
    g.setDetectedStars(stars);
    QVector<int> map = {0, 1, 2, 3, 4};
    g.setStarMap(map);

    // This is needed so SNR calculations can work. Parameters aren't important
    // as long as the star SNR wind up above 8dB.
    SkyBackground bg(10, 10, 1000);
    g.setSkyBackground(bg);

    bool success = g.getDrift(1, 100, 70, &dRa, &dDec);
    QVERIFY(success);
    // drift should be 0.
    CompareFloat(dRa, 0);
    CompareFloat(dDec, 0);

    // Move the reticle 1 pixel in x should increase RA
    // and 0 in DEC.
    success = g.getDrift(1, 99, 70, &dRa, &dDec);
    QVERIFY(success);
    CompareFloat(dRa, arcsecondsPerPixel);
    CompareFloat(dDec, 0);

    // Similarly 2 pixels upward in y should increase DEC.
    success = g.getDrift(1, 100, 68, &dRa, &dDec);
    QVERIFY(success);
    CompareFloat(dRa, 0);
    CompareFloat(dDec, 2 * arcsecondsPerPixel);

    // Finally, since the drift is the median drift of the guide stars,
    // we move half up and half down and the middle will control the drift.
    // We only consider drifts within 2a-s of the guidestar (star 0) so
    // these drifts are bunched together.
    stars[0].x += 1;
    stars[0].y += 1;
    stars[1].x += 1;
    stars[1].y += 1;
    stars[2].x += 0.5;   // this controls the x-drift
    stars[2].y += 0.75;  // this controls the y-drift
    stars[3].x -= -.25;
    stars[3].y -= -.25;
    stars[4].x -= -.25;
    stars[4].y -= -.25;
    g.setDetectedStars(stars);
    success = g.getDrift(1, 100, 70, &dRa, &dDec);
    QVERIFY(success);
    CompareFloat(dRa, 0.5 * arcsecondsPerPixel);
    CompareFloat(dDec, 0.75 * arcsecondsPerPixel);

    // We don't accept multi-star drifts where the reference stars are too far (> 2 a-s)
    // from the guide-star drift. Here we move the guide star so it's different than
    // the rest, and it should control the drift.
    stars[0].x = 105;
    stars[0].y = 76;
    g.setDetectedStars(stars);
    success = g.getDrift(1, 100, 70, &dRa, &dDec);
    QVERIFY(success);
    CompareFloat(dRa, 5 * arcsecondsPerPixel);
    CompareFloat(dDec, 6 * arcsecondsPerPixel);

    // This should fail if either there aren't enough reference stars (< 2)

    // Test findMinDistance.
    double xx0 = 10, xx1 = 12, xx2 = 20;
    double yy0 = 7, yy1 = 13, yy2 = 4;
    Edge e0 = makeEdge(xx0, yy0);
    Edge e1 = makeEdge(xx1, yy1);
    Edge e2 = makeEdge(xx2, yy2);
    double d01 = hypot(xx0 - xx1, yy0 - yy1);
    double d02 = hypot(xx0 - xx2, yy0 - yy2);
    double d12 = hypot(xx1 - xx2, yy1 - yy2);
    QList<Edge *> edges;
    edges.append(&e0);
    edges.append(&e1);
    edges.append(&e2);
    CompareFloat(g.findMinDistance(0, edges), std::min(d01, d02));
    CompareFloat(g.findMinDistance(1, edges), std::min(d01, d12));
    CompareFloat(g.findMinDistance(2, edges), std::min(d02, d12));
}

// Takes the radians value input and converts to an angle in degrees 0 <= degrees < 360.
double toDegrees(double radians)
{
    double degrees = 360.0 * radians / (2.0 * M_PI);
    while (degrees < 0) degrees += 360.0;
    while (degrees >= 360.0) degrees -= 360.0;
    return degrees;
}

// This tests the Calibration class' API.
void TestGuideStars::calibrationTest()
{
    const int binning = 1;
    double angle = 0.0;
    const double pixel_size = 3e-3, focal_length = 750.0;
    Calibration cal;
    dms ra, dec;
    ra.setFromString("120:30:40");
    dec.setFromString("10:20:30");
    ISD::Mount::PierSide side = ISD::Mount::PIER_EAST;

    cal.setParameters(pixel_size, pixel_size, focal_length, binning, binning, side, ra, dec);

    // arcseconds = 3600*180/pi * (pix*ccd_pix_sz) / focal_len
    // Then needs to be rotated by the angle. Start with angle = 0;
    double arcsecondsPerPixel = (3600.0 * 180.0 / M_PI) * binning * pixel_size / focal_length;

    CompareFloat(angle, cal.getAngle());
    CompareFloat(focal_length, cal.getFocalLength());

    for (int i = -10; i <= 10; ++i)
    {
        GuiderUtils::Vector input(i, 2 * i, 0);
        GuiderUtils::Vector as = cal.convertToArcseconds(input);
        GuiderUtils::Vector px = cal.convertToPixels(input);
        CompareFloat(as.x, i * arcsecondsPerPixel);
        CompareFloat(as.y, 2 * i * arcsecondsPerPixel);
        CompareFloat(px.x, i / arcsecondsPerPixel);
        CompareFloat(px.y, 2 * i / arcsecondsPerPixel);
        double x, y;
        cal.convertToPixels(input.x, input.y, &x, &y);
        CompareFloat(x, i / arcsecondsPerPixel);
        CompareFloat(y, 2 * i / arcsecondsPerPixel);
    }

    CompareFloat(arcsecondsPerPixel, cal.xArcsecondsPerPixel());
    CompareFloat(arcsecondsPerPixel, cal.yArcsecondsPerPixel());
    CompareFloat(1.0 / arcsecondsPerPixel, cal.xPixelsPerArcsecond());
    CompareFloat(1.0 / arcsecondsPerPixel, cal.yPixelsPerArcsecond());


    // These are not yet estimated inside Calibrate() so for now, just set them.
    //double raRate = 5.5, decRate = 3.3;
    double raMillisecondsPerPixel = 5.5;
    double raMillisecondsPerArcsecond = raMillisecondsPerPixel / arcsecondsPerPixel;
    double decMillisecondsPerPixel = 5.5;
    double decMillisecondsPerArcsecond = decMillisecondsPerPixel / arcsecondsPerPixel;

    cal.setRaPulseMsPerArcsecond(raMillisecondsPerArcsecond);
    cal.setDecPulseMsPerArcsecond(decMillisecondsPerArcsecond);

    CompareFloat(raMillisecondsPerArcsecond, cal.raPulseMillisecondsPerArcsecond());
    CompareFloat(decMillisecondsPerArcsecond, cal.decPulseMillisecondsPerArcsecond());

    /////////////////////////////////////////////////////////////////////
    // Check that conversions are right if binning is changed on the fly.
    /////////////////////////////////////////////////////////////////////
    const double bFactor = 3.0;
    cal.setBinningUsed(bFactor * binning, bFactor * binning);
    // In the loop below, the conversions to pixels will be smaller by bFactor (since we have
    // larger pixels with the binning), and the conversions to arc-seconds will increase by a factor
    // of bFactor, because each binned pixel is more arc-seconds than before.
    for (int i = -10; i <= 10; ++i)
    {
        GuiderUtils::Vector input(i, 2 * i, 0);
        GuiderUtils::Vector as = cal.convertToArcseconds(input);
        GuiderUtils::Vector px = cal.convertToPixels(input);
        CompareFloat(as.x, bFactor * i * arcsecondsPerPixel);
        CompareFloat(as.y, bFactor * 2 * i * arcsecondsPerPixel);
        CompareFloat(px.x, i / (bFactor * arcsecondsPerPixel));
        CompareFloat(px.y, 2 * i / (bFactor * arcsecondsPerPixel));
        double x, y;
        cal.convertToPixels(input.x, input.y, &x, &y);
        CompareFloat(x, i / (bFactor * arcsecondsPerPixel));
        CompareFloat(y, 2 * i / (bFactor * arcsecondsPerPixel));
    }

    CompareFloat(raMillisecondsPerArcsecond, cal.raPulseMillisecondsPerArcsecond());
    CompareFloat(decMillisecondsPerArcsecond, cal.decPulseMillisecondsPerArcsecond());

    CompareFloat(arcsecondsPerPixel * bFactor, cal.xArcsecondsPerPixel());
    CompareFloat(arcsecondsPerPixel * bFactor, cal.yArcsecondsPerPixel());
    CompareFloat(1.0 / (bFactor * arcsecondsPerPixel), cal.xPixelsPerArcsecond());
    CompareFloat(1.0 / (bFactor * arcsecondsPerPixel), cal.yPixelsPerArcsecond());
    cal.setBinningUsed(binning, binning);
    /////////////////////////////////////////////////////////////////////

    GuiderUtils::Vector px(1.0, 0.0, 0.0);
    cal.setAngle(0);
    GuiderUtils::Vector raDec = cal.rotateToRaDec(px);
    CompareFloat(px.x, raDec.x);
    CompareFloat(px.y, raDec.y);
    double rdx, rdy;
    cal.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(px.x, rdx);
    CompareFloat(px.y, rdy);

    cal.setAngle(90);
    raDec = cal.rotateToRaDec(px);
    CompareFloat(px.y, raDec.x);
    CompareFloat(-px.x, raDec.y);
    cal.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(px.y, rdx);
    CompareFloat(-px.x, rdy);

    cal.setAngle(180);
    raDec = cal.rotateToRaDec(px);
    CompareFloat(-px.x, raDec.x);
    CompareFloat(-px.y, raDec.y);
    cal.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(-px.x, rdx);
    CompareFloat(-px.y, rdy);

    cal.setAngle(270);
    raDec = cal.rotateToRaDec(px);
    CompareFloat(-px.y, raDec.x);
    CompareFloat(px.x, raDec.y);
    cal.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(-px.y, rdx);
    CompareFloat(px.x, rdy);

    // Test saving and restoring the calibration.

    // This should set the angle to 90° and keep raRate.
    // (RA-Dec is CCW system with 0° at x-axis!)
    cal.calculate1D(0, 10, raMillisecondsPerPixel * 10);
    angle = 90;
    int binX = 2, binY = 3;
    double pixSzW = .005, pixSzH = .006;
    cal.setParameters(pixSzW, pixSzH, focal_length, binX, binY, side, ra, dec);
    QString encodedCal = cal.serialize();
    Calibration cal2;
    QVERIFY(cal2.getFocalLength() != focal_length);
    QVERIFY(cal2.ccd_pixel_width != pixSzW);
    QVERIFY(cal2.ccd_pixel_height != pixSzH);
    QVERIFY(cal2.getAngle() != angle);
    QVERIFY(cal2.subBinX != binX);
    QVERIFY(cal2.subBinY != binY);
    QVERIFY(cal2.raPulseMillisecondsPerArcsecond() != raMillisecondsPerArcsecond);
    QVERIFY(cal2.decPulseMillisecondsPerArcsecond() != decMillisecondsPerArcsecond);
    QVERIFY(cal2.calibrationPierSide != side);
    QVERIFY(!(cal2.calibrationRA == ra));
    QVERIFY(!(cal2.calibrationDEC == dec));
    // swap defaults to false, and we haven't done anything to change it.
    QVERIFY(cal2.declinationSwapEnabled() == false);

    QVERIFY(!cal2.restore(""));
    QVERIFY(cal2.restore(encodedCal));
    cal2.setBinningUsed(binX, binY);
    QCOMPARE(cal2.getFocalLength(), focal_length);
    QCOMPARE(cal2.ccd_pixel_width, pixSzW);
    QCOMPARE(cal2.ccd_pixel_height, pixSzH);
    QCOMPARE(cal2.getAngle(), angle);
    QCOMPARE(cal2.subBinX, binX);
    QCOMPARE(cal2.subBinY, binY);
    CompareFloat(cal2.raPulseMillisecondsPerArcsecond(), raMillisecondsPerArcsecond);
    CompareFloat(cal2.decPulseMillisecondsPerArcsecond(), decMillisecondsPerArcsecond);
    QCOMPARE(cal2.calibrationPierSide, side);
    QVERIFY(cal2.calibrationRA == ra);
    QVERIFY(cal2.calibrationDEC == dec);
    // Swap still should be false.
    QVERIFY(cal2.declinationSwapEnabled() == false);
    bool swap;

    // This is an options checkbox that the user modifies depending on his/her mount.
    bool reverseDecOnPierChange = false;

    // Test restoring with a pier side.
    // This is same as above, as the encoded pier side was east.
    QVERIFY(cal2.restore(encodedCal, ISD::Mount::PIER_EAST, reverseDecOnPierChange, binning, binning));
    QCOMPARE(cal2.getAngle(), angle);
    QCOMPARE(cal2.declinationSwapEnabled(), false);
    // This tests that the rotation matrix got adjusted with the angle.
    cal2.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(px.y, rdx);
    CompareFloat(px.x, -rdy);

    // If we are now west, the angle should have changed by +180 degrees and dec-swap should invert.
    QVERIFY(cal2.restore(encodedCal, ISD::Mount::PIER_WEST, reverseDecOnPierChange, binning, binning));
    QCOMPARE(cal2.getAngle(), angle + 180.0);
    QCOMPARE(cal2.declinationSwapEnabled(), true);
    cal2.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(px.y, rdx);
    CompareFloat(px.x, rdy);

    // Set the user option to reverse DEC on pier-side change.
    reverseDecOnPierChange = true;
    QVERIFY(cal2.restore(encodedCal, ISD::Mount::PIER_WEST, reverseDecOnPierChange, binning, binning));
    QCOMPARE(cal2.getAngle(), angle + 180.0);
    QCOMPARE(cal2.declinationSwapEnabled(), false);
    cal2.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(px.y, rdx); // same as above because px(1,0,0)!! Perhaps we should use another test vector?
    CompareFloat(px.x, rdy);
    reverseDecOnPierChange = false;

    // If we go back east, the angle and decSwap should revert to their original values.
    QVERIFY(cal2.restore(encodedCal, ISD::Mount::PIER_EAST, reverseDecOnPierChange, binning, binning));
    QCOMPARE(cal2.getAngle(), angle);
    QCOMPARE(cal2.declinationSwapEnabled(), false);
    cal2.rotateToRaDec(px.x, px.y, &rdx, &rdy);
    CompareFloat(px.y, rdx);
    CompareFloat(px.x, -rdy);

    // Should not restore if the pier is unknown.
    QVERIFY(!cal2.restore(encodedCal, ISD::Mount::PIER_UNKNOWN, reverseDecOnPierChange, binning, binning));

    // Calculate the rotation.
    // Compute the angle the coordinates passed in make with the x-axis.
    // "toDegrees()" changes PAs of atan2() to full circle angle.
    double x = 5.0, y = -7.0;
    QCOMPARE(Calibration::calculateRotation(x, y), toDegrees(atan2(y, x)));
    x = -8.3, y = -2.4;
    QCOMPARE(Calibration::calculateRotation(x, y), toDegrees(atan2(y, x)));
    x = -10.3, y = 8.2;
    QCOMPARE(Calibration::calculateRotation(x, y), toDegrees(atan2(y, x)));
    x = 1.7, y = 8.2;
    QCOMPARE(Calibration::calculateRotation(x, y), toDegrees(atan2(y, x)));
    x = 0, y = -8.0;
    QCOMPARE(Calibration::calculateRotation(x, y), toDegrees(atan2(y, x)));
    x = 10, y = 0;
    QCOMPARE(Calibration::calculateRotation(x, y), toDegrees(atan2(y, x)));
    // Short vectors (size less than 1.0) should return -1.
    x = .10, y = .20;
    QCOMPARE(Calibration::calculateRotation(x, y), -1.0);

    // Similar to above, a 1-D calibration.
    // Distance was 5.0 pixels, took 10 seconds of pulse

    // Set the pixels square for the below tests, since angles are in arc-seconds
    // and not pixel coordinates (this way both are equivalent).
    binX = 1.0;
    binY = 1.0;
    pixSzH = .005;
    pixSzW = .005;

    x = 3.0, y = -4.0;
    int pulseLength = 10000;
    side = ISD::Mount::PIER_WEST;
    cal.setParameters(pixSzW, pixSzH, focal_length, binX, binY, side, ra, dec);
    cal.calculate1D(x, y, pulseLength);
    CompareFloat(cal.getAngle(), toDegrees(atan2(y, x)));
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), pulseLength / std::hypot(x, y));

    // 2-D calibrations take coordinates and pulse lengths for both axes.

    // Made sure the ra and dec vectors were orthogonal and dec was 90-degrees greater
    // than ra (ignoring that y-flip).
    double ra_x = -16.0, ra_y = 16.0, dec_x = -12.0, dec_y = -12.0;
    double ra_factor = 750.0;
    int ra_pulse = std::hypot(ra_x, ra_y) * ra_factor;
    // Correct for rounding, since pulse is an integer.
    ra_factor = ra_pulse / std::hypot(ra_x, ra_y);
    double dec_factor = 300.0;
    int dec_pulse = std::hypot(dec_x, dec_y) * dec_factor;
    dec_factor = dec_pulse / std::hypot(dec_x, dec_y);
    cal.calculate2D(ra_x, ra_y, dec_x, dec_y, &swap, ra_pulse, dec_pulse);
    QCOMPARE(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), ra_factor);
    QCOMPARE(cal.decPulseMillisecondsPerArcsecond() * cal.yArcsecondsPerPixel(), dec_factor);
    QCOMPARE(cal.getAngle(), toDegrees(atan2(ra_y, ra_x)));
    QCOMPARE(swap, false);

    // Note: SetAngle() creates rotation matrix with reversed sign:
    // Hence even if calculate2D() above creates a calibration rotation of +135° in right hand system,
    // rotateToRaDec() rotates (1,0) by -135° to (-size1side,-size1side) in right hand system.
    const double size1side = sqrt(2.0) / 2.0;
    cal.rotateToRaDec(1.0, 0.0, &rdx, &rdy);
    CompareFloat(rdx, -size1side);
    CompareFloat(rdy, -size1side);
    // Similarly, (0,-1) rotated by -135° would rotate toward (-size1side,size1side)
    cal.rotateToRaDec(0.0, -1.0, &rdx, &rdy);
    CompareFloat(rdx, -size1side);
    CompareFloat(rdy, size1side);

    // If we restored this on the EAST side
    QVERIFY(cal.restore(cal.serialize(), ISD::Mount::PIER_EAST, reverseDecOnPierChange, binning, binning));
    // ...RA moves should be inverted
    cal.rotateToRaDec(1.0, 0.0, &rdx, &rdy);
    CompareFloat(rdx, size1side);
    CompareFloat(rdy, size1side);
    // ...and DEC moves should also invert.
    cal.rotateToRaDec(0.0, -1.0, &rdx, &rdy);
    CompareFloat(rdx, size1side);
    CompareFloat(rdy, -size1side);

    // If we then move back to the WEST side, we should get the original results.
    QVERIFY(cal.restore(cal.serialize(), ISD::Mount::PIER_WEST, reverseDecOnPierChange, binning, binning));
    cal.rotateToRaDec(1.0, 0.0, &rdx, &rdy);
    CompareFloat(rdx, -size1side);
    CompareFloat(rdy, -size1side);
    cal.rotateToRaDec(0.0, -1.0, &rdx, &rdy);
    CompareFloat(rdx, -size1side);
    CompareFloat(rdy, size1side);

    // Test adjusting the RA rate according to DEC.

    dms calDec;
    calDec.setD(0, 0, 0);
    cal.setParameters(pixel_size, pixel_size, focal_length, binning, binning, side, ra, calDec);
    encodedCal = cal.serialize();
    double raPulseRate = cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel();
    dms currDec;
    currDec.setD(0, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), raPulseRate);
    currDec.setD(70, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(),
                 raPulseRate / std::cos(70.0 * M_PI / 180.0));
    currDec.setD(-45, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(),
                 raPulseRate / std::cos(45.0 * M_PI / 180.0));
    currDec.setD(20, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(),
                 raPulseRate / std::cos(20.0 * M_PI / 180.0));
    // Set the rate back to its original value.
    currDec.setD(0, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), raPulseRate);

    // Change the calibration DEC.
    // A null calibration DEC should result in no-change to the ra pulse rate.
    dms nullDEC;
    cal.setParameters(pixel_size, pixel_size, focal_length, binning, binning, side, ra, nullDEC);
    encodedCal = cal.serialize();
    raPulseRate = cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel();
    currDec.setD(20, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), raPulseRate);
    // Both 20 should result in no change.
    calDec.setD(20, 0, 0);
    cal.setParameters(pixel_size, pixel_size, focal_length, binning, binning, side, ra, calDec);
    encodedCal = cal.serialize();
    currDec.setD(20, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), raPulseRate);
    // Cal 20 and current 45 should change the rate accordingly.
    currDec.setD(45, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(),
                 raPulseRate * std::cos(20.0 * M_PI / 180.0) / std::cos(45.0 * M_PI / 180.0));
    // Changing cal dec to > 60-degrees or < -60 degrees results in no rate change.
    calDec.setD(65, 0, 0);
    cal.setParameters(pixel_size, pixel_size, focal_length, binning, binning, side, ra, calDec);
    encodedCal = cal.serialize();
    raPulseRate = cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel();
    currDec.setD(20, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), raPulseRate);
    calDec.setD(-70, 0, 0);
    cal.setParameters(pixel_size, pixel_size, focal_length, binning, binning, side, ra, calDec);
    encodedCal = cal.serialize();
    raPulseRate = cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel();
    currDec.setD(20, 0, 0);
    cal.restore(encodedCal, side, reverseDecOnPierChange, binning, binning, &currDec);
    CompareFloat(cal.raPulseMillisecondsPerArcsecond() * cal.xArcsecondsPerPixel(), raPulseRate);
}

void TestGuideStars::testFindGuideStar()
{
    // Helpful for development/debugging.
    // The fits files needed below are too large to include at this point.
#if 0
    Options::setAlwaysInventGuideStar(false);
    Options::setMaxMultistarReferenceStars(50);
    Options::setMinDetectionsSEPMultistar(2);
    Options::setGuideOptionsProfile(0);
    Options::setGuideMaxHFR(5.5);

    QSharedPointer<GuideView> view;  // Not set

    // The x,y coordinates of a set of reference stars taken from a guider run.
    QList<double> xs = { 2048.52, 3980.48, 4546.17, 2554.72, 399.831, 312.933, 3965.32, 3981.4, 1414.81, 1460.85, 59.3435, 1365.59,
                         1320.91, 1853.8, 1402.75, 1233.19, 1521.91, 1476.17, 1200.38, 1871.45, 1142.82, 1556.88, 1301.77, 1411.87,
                         1296.59, 1417.35, 1217.52, 1610.88, 1721.06, 1245.83, 1254.56, 3083.38, 1333.77, 258.988, 1552.37, 1257.76,
                         1447.29, 1425.92, 2399.24, 1440.08, 1247.51, 1587.41, 1191.43, 1270.65, 1225.95, 782.994, 1250.56,
                         1540.07, 2246.5, 1283.3
                       };
    QList<double> ys = { 1344.35, 1612.64, 2100.24, 3349.58, 1334.91, 737.765, 1860.82, 210.059, 2090.72, 1847.37, 927.152, 1868.9,
                         2135.84, 1975.16, 2121.04, 2097.39, 2097.34, 2111.59, 2081.62, 2737.78, 2041.4, 2193.32, 1983.86, 2161.06,
                         2133.74, 1944.36, 2113.3, 2291.96, 1982.19, 2148.68, 2018.46, 1362.44, 2247.04, 3369.18, 2179.43, 2116.58,
                         1953.96, 2099.11, 1289.22, 3302.04, 2080.56, 2058.46, 2176.74, 2438.52, 2048.3, 1973.86, 1998.22, 2219.29,
                         2669.61, 2279.58
                       };

    // Setup the reference stars.
    QList<Edge> refs;
    for (int i = 0; i < xs.size(); ++i)
    {
        Edge e;
        e.x = xs[i];
        e.y = ys[i];
        refs.push_back(e);
    }

    // Setup the rest of GuideStars.
    Calibration cal;
    // Restored calibration--flipped angles. Angle 113.811, swap T ms/as: 102.31 69.3976. Encoding: Cal v1.0,bx=2,by=2,pw=0.0038,ph=0.0038,fl=2030,ang=293.811,angR=294.501,angD=203.121,ramspas=72.0329,decmspas=69.3976,swap=0,ra= 194:36:15,dec=00:00:27,side=1,when=2023-06-01 21:53:02,calEnd"
    QString serializedCal("Cal v1.0,bx=2,by=2,pw=0.0038,ph=0.0038,fl=2030,ang=293.811,angR=294.501,angD=203.121,ramspas=72.0329,decmspas=69.3976,swap=0,ra= 194:36:15,dec=00:00:27,side=1,when=2023-06-01 21:53:02,calEnd");
    dms currentDEC(12, 16);
    cal.restore(serializedCal, ISD::Mount::PierSide::PIER_WEST, false, 1, 1, &currentDEC);
    GuideStars guideStars;
    guideStars.setCalibration(cal);
    guideStars.setupStarCorrespondence(refs, 2);

    // Find the guide star for a set of guide fits files.
    QStringList files({"guide_frame_23-50-36.fits",
                       "guide_frame_23-50-44.fits",
                       "guide_frame_23-50-52.fits",
                       "guide_frame_23-51-01.fits",
                       "guide_frame_23-51-09.fits",
                       "guide_frame_23-51-19.fits",
                       "guide_frame_23-51-27.fits",
                       "guide_frame_23-51-35.fits",
                       "guide_frame_23-51-43.fits",
                       "guide_frame_23-51-51.fits",
                       "guide_frame_23-51-59.fits",
                       "guide_frame_23-52-07.fits",
                       "guide_frame_23-52-22.fits",
                       "guide_frame_23-52-31.fits",
                       "guide_frame_23-52-39.fits",
                       "guide_frame_23-52-47.fits",
                       "guide_frame_23-52-55.fits",
                       "guide_frame_23-53-03.fits",
                       "guide_frame_23-53-12.fits",
                       "guide_frame_23-53-20.fits",
                       "guide_frame_23-53-29.fits"});

    for (const auto &file : files)
    {
        // Load the test fits file.
        const QString FITS_FILENAME(QString("./2024-08-10/%1").arg(file));
        fprintf(stderr, "Loading %s\n", FITS_FILENAME.toLatin1().data());
        QSharedPointer<FITSData> fits(new FITSData(FITS_NORMAL));
        QVERIFY(fits != nullptr);
        QFuture<bool> worker = fits->loadFromFile(FITS_FILENAME);
        QTRY_VERIFY_WITH_TIMEOUT(worker.isFinished(), 60000);
        QVERIFY(worker.result());

        auto v = guideStars.findGuideStar(fits, QRect(), view, false);
        fprintf(stderr, "findGuideStar returned %.2f,%.2f\n", v.x, v.y);
        fprintf(stderr, "------------------------------------------------\n");
    }
#endif
}

namespace
{
// A calibration as made with jctk's guide setup: ToupTek G3M678M at 1920 x 1080, binned 2x2, 240 mm
Calibration::Optics savedOptics()
{
    Calibration::Optics o;
    o.camera        = "ToupTek G3M678M";
    o.chipWidth     = 1920;
    o.chipHeight    = 1080;
    o.pixelWidthMm  = 0.0029;
    o.pixelHeightMm = 0.0029;
    o.focalLengthMm = 240;
    return o;
}

}  // namespace

QString TestGuideStars::savedCalibration(const Calibration::Optics &o)
{
    Calibration cal;
    cal.setParameters(o.pixelWidthMm, o.pixelHeightMm, o.focalLengthMm, 2, 2, ISD::Mount::PIER_EAST,
                      dms(120.0), dms(30.0));
    cal.setCamera(o.camera, o.chipWidth, o.chipHeight);
    cal.calculate1D(0, 10, 1000);
    return cal.serialize();
}

void TestGuideStars::testCalibrationOptics_data()
{
    QTest::addColumn<QString>("camera");
    QTest::addColumn<int>("chipWidth");
    QTest::addColumn<int>("chipHeight");
    QTest::addColumn<double>("pixelMm");
    QTest::addColumn<double>("focalMm");
    QTest::addColumn<int>("binning");
    QTest::addColumn<bool>("restored");
    QTest::addColumn<QString>("reason");

    const QString camera = savedOptics().camera;
    QTest::newRow("same optics") << camera << 1920 << 1080 << 0.0029 << 240.0 << 2 << true << "";
    // Binning is converted by the calibration, not a reason to calibrate again
    QTest::newRow("other binning") << camera << 1920 << 1080 << 0.0029 << 240.0 << 1 << true << "";
    QTest::newRow("focal length within 1%") << camera << 1920 << 1080 << 0.0029 << 241.5 << 2 << true << "";
    // A resolution switch (ToupTek CCD_RESOLUTION) keeps the pixel size the driver reports
    QTest::newRow("resolution switch") << camera << 3840 << 2160 << 0.0029 << 240.0 << 2 << false << "camera size";
    QTest::newRow("pixel size") << camera << 1920 << 1080 << 0.0058 << 240.0 << 2 << false << "pixel size";
    QTest::newRow("focal length") << camera << 1920 << 1080 << 0.0029 << 480.0 << 2 << false << "focal length";
    QTest::newRow("reducer 0.8x") << camera << 1920 << 1080 << 0.0029 << 192.0 << 2 << false << "focal length";
    QTest::newRow("other camera") << "ZWO CCD ASI220MM Mini" << 1920 << 1080 << 0.0029 << 240.0 << 2 << false << "camera";
    // Not known yet on the current side: not compared
    QTest::newRow("current camera unknown") << "" << 0 << 0 << 0.0029 << 240.0 << 2 << true << "";
}

// A saved calibration is only reused with the camera and optics it was made with.
void TestGuideStars::testCalibrationOptics()
{
    QFETCH(QString, camera);
    QFETCH(int, chipWidth);
    QFETCH(int, chipHeight);
    QFETCH(double, pixelMm);
    QFETCH(double, focalMm);
    QFETCH(int, binning);
    QFETCH(bool, restored);
    QFETCH(QString, reason);

    const QString encoding = savedCalibration(savedOptics());
    QVERIFY2(encoding.startsWith("Cal v1.2,"), qPrintable(encoding));

    Calibration::Optics current;
    current.camera        = camera;
    current.chipWidth     = chipWidth;
    current.chipHeight    = chipHeight;
    current.pixelWidthMm  = pixelMm;
    current.pixelHeightMm = pixelMm;
    current.focalLengthMm = focalMm;

    Calibration cal;
    QString mismatch;
    QCOMPARE(cal.restore(encoding, ISD::Mount::PIER_EAST, false, binning, binning, nullptr, &current, &mismatch), restored);
    QCOMPARE(cal.isInitialized(), restored);
    if (restored)
    {
        QVERIFY2(mismatch.isEmpty(), qPrintable(mismatch));
        QCOMPARE(cal.optics().camera, savedOptics().camera);
        QCOMPARE(cal.optics().chipWidth, 1920);
        QCOMPARE(cal.optics().chipHeight, 1080);
    }
    else
        QVERIFY2(mismatch.contains(reason), qPrintable(mismatch));

    // The early check of a saved calibration that isn't in use gives the same answer
    QCOMPARE(Calibration::savedOpticsMismatch(encoding, current), mismatch);

    // Without the current optics nothing is compared, as before
    Calibration plain;
    QVERIFY(plain.restore(encoding, ISD::Mount::PIER_EAST, false, binning, binning));
}

void TestGuideStars::testCalibrationOpticsOldFormats_data()
{
    QTest::addColumn<QString>("encoding");
    QTest::addColumn<double>("pixelMm");
    QTest::addColumn<int>("chipWidth");
    QTest::addColumn<bool>("restored");
    QTest::addColumn<bool>("readable");

    const QString v10 = "Cal v1.0,bx=2,by=2,pw=0.0038,ph=0.0038,fl=2030,ang=293.811,angR=294.501,angD=203.121,"
                        "ramspas=72.0329,decmspas=69.3976,swap=0,ra= 194:36:15,dec=00:00:27,side=1,"
                        "when=2023-06-01 21:53:02,calEnd";
    const QString v11 = QString(v10).replace("Cal v1.0", "Cal v1.1");
    // Old calibrations have no camera: only pixel size and focal length are compared
    QTest::newRow("v1.0 same pixel size") << v10 << 0.0038 << 3840 << true << true;
    QTest::newRow("v1.1 same pixel size") << v11 << 0.0038 << 3840 << true << true;
    QTest::newRow("v1.1 other pixel size") << v11 << 0.0029 << 1920 << false << true;
    // A v1.1 entry with the v1.2 fields, or a v1.2 header without them, is not valid
    QTest::newRow("v1.1 with camera fields") << QString(v11).replace("calEnd", "cam=X,cw=1,ch=1,calEnd") << 0.0038
            << 3840 << false << false;
    QTest::newRow("v1.2 without camera fields") << QString(v11).replace("Cal v1.1", "Cal v1.2") << 0.0038 << 3840
            << false << false;
    // Nothing saved, or a string of another format (e.g. another KStars version)
    QTest::newRow("empty") << QString() << 0.0038 << 3840 << false << false;
    QTest::newRow("unknown format") << "Cal v9.9,calEnd" << 0.0038 << 3840 << false << false;
}

void TestGuideStars::testCalibrationOpticsOldFormats()
{
    QFETCH(QString, encoding);
    QFETCH(double, pixelMm);
    QFETCH(int, chipWidth);
    QFETCH(bool, restored);
    QFETCH(bool, readable);

    Calibration::Optics current;
    current.camera        = "ToupTek G3M678M";
    current.chipWidth     = chipWidth;
    current.chipHeight    = chipWidth / 2;
    current.pixelWidthMm  = pixelMm;
    current.pixelHeightMm = pixelMm;
    current.focalLengthMm = 2030;

    Calibration cal;
    QCOMPARE(cal.restore(encoding, ISD::Mount::PIER_WEST, false, 1, 1, nullptr, &current), restored);
    if (restored)
        QVERIFY(cal.optics().camera.isEmpty());

    // The early check only reports a difference for a calibration it can read; one it can't read is not
    // reused either (restore fails), but there are no optics to name
    const QString savedMismatch = Calibration::savedOpticsMismatch(encoding, current);
    QCOMPARE(savedMismatch.isEmpty(), restored || !readable);
    if (!restored && readable)
        QVERIFY2(savedMismatch.contains("pixel size"), qPrintable(savedMismatch));

    // A camera name with a comma survives the save/restore round trip
    auto o = savedOptics();
    o.camera = "Cam, with comma";
    Calibration roundTrip;
    QVERIFY(roundTrip.restore(savedCalibration(o), ISD::Mount::PIER_EAST, false, 2, 2));
    QCOMPARE(roundTrip.optics().camera, o.camera);
}

QTEST_GUILESS_MAIN(TestGuideStars)
