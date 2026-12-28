/*  Artificial Horizon UI test
    SPDX-FileCopyrightText: 2021 Hy Murveit <hy@murveit.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "test_artificial_horizon.h"

#if defined(HAVE_INDI)

#include <QPointer>
#include <QStandardItemModel>

#include "artificialhorizoncomponent.h"
#include "kstars_ui_tests.h"
#include "horizonmanager.h"
#include "kstarsdata.h"
#include "ksuserdb.h"
#include "linelist.h"
#include "Options.h"
#include "skycomponents/skymapcomposite.h"
#include "skymap.h"
#include "starhopperdialog.h"
#include "test_ekos.h"

TestArtificialHorizon::TestArtificialHorizon(QObject *parent) : QObject(parent)
{
}

void TestArtificialHorizon::initTestCase()
{
    // HACK: Reset clock to initial conditions
    KHACK_RESET_EKOS_TIME();
}

void TestArtificialHorizon::cleanupTestCase()
{
}

void TestArtificialHorizon::init()
{

}

void TestArtificialHorizon::cleanup()
{

}

void TestArtificialHorizon::testArtificialHorizon_data()
{

}

namespace
{

// Click on the sky map. The coordinates are relative to a 600 x 600 area in the center of the sky map: at a low
// zoom level, the sky map ignores clicks beyond the sky horizon, which may include fixed positions near the corner.
void skyClick(SkyMap *sky, int x, int y)
{
    const QPoint center = sky->viewport()->rect().center();
    QTest::mouseClick(sky->viewport(), Qt::LeftButton, Qt::NoModifier, center + QPoint(x - 300, y - 300), 100);
}

// Returns the QModelIndex for the nth point in the mth region
QModelIndex pointIndex(QStandardItemModel *model, int region, int point)
{
    QModelIndex badIndex;
    if (model == nullptr)
        return badIndex;
    auto reg = model->item(region, 0);
    if (reg == nullptr)
        return badIndex;
    auto child = reg->child(point, 1);
    if (child == nullptr)
        return badIndex;
    return child->index();
}

// Returns the QModelIndex for the nth region .
QModelIndex regionIndex(QStandardItemModel *model, int region)
{
    QModelIndex badIndex;
    if (model == nullptr)
        return badIndex;
    QModelIndex idx = model->index(region, 0);
    return idx;
}

// Simulates a left mouse clock on the given view.
// The click is centered vertically, and offset by leftOffset from the left size of the view.
bool clickView(QAbstractItemView *view, const QModelIndex &idx, int leftOffset)
{
    if (!idx.isValid())
        return false;
    QPoint itemPtCenter = view->visualRect(idx).center();
    if (itemPtCenter.isNull())
        return false;
    QPoint itemPtLeft = itemPtCenter;
    itemPtLeft.setX(view->visualRect(idx).left() + leftOffset);
    QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, itemPtLeft);
    return true;
}

// Simulates a click on the enable checkbox for the region view.
bool clickEnableRegion(QAbstractItemView *view, int region)
{
    QStandardItemModel *model = static_cast<QStandardItemModel*>(view->model());
    const QModelIndex index = regionIndex(model, region);
    if (!index.isValid()) return false;
    // The checkbox is on the far left, so left offset is 5.
    return clickView(view, index, 5);
}

// Simulates a click on the nth region, in the region view.
bool clickSelectRegion(QAbstractItemView *view, int region)
{
    QStandardItemModel *model = static_cast<QStandardItemModel*>(view->model());
    const QModelIndex index = regionIndex(model, region);
    if (!index.isValid()) return false;
    // Clicks near the middle of the box (left offset of 50).
    return clickView(view, index, 50);
}

// Simulates a click on the nth point, in the point list view.
bool clickSelectPoint(QAbstractItemView *view, int region, int point)
{
    QStandardItemModel *model = static_cast<QStandardItemModel*>(view->model());
    const QModelIndex index = pointIndex(model, region, point);
    // Clicks near the middle of he box (left offset of 50).
    return clickView(view, index, 50);
}

// Returns how many regions of the artificial horizon have the given name.
int countRegions(const ArtificialHorizon &horizon, const QString &name)
{
    int count = 0;
    for (const auto *entity : *horizon.horizonList())
        if (entity->region() == name)
            count++;
    return count;
}

// Returns the region of the artificial horizon with the given name, or nullptr.
const ArtificialHorizonEntity *regionByName(const ArtificialHorizon &horizon, const QString &name)
{
    for (const auto *entity : *horizon.horizonList())
        if (entity->region() == name)
            return entity;
    return nullptr;
}

// Returns the sorted names of the regions of the artificial horizon.
QStringList regionNames(const ArtificialHorizon &horizon)
{
    QStringList names;
    for (const auto *entity : *horizon.horizonList())
        names.append(entity->region());
    names.sort();
    return names;
}

// Returns the sorted names of the regions stored in the user database.
QStringList storedRegionNames()
{
    QList<ArtificialHorizonEntity *> list;
    KStarsData::Instance()->userdb()->GetAllHorizons(list);
    QStringList names;
    for (const auto *entity : list)
        names.append(entity->region());
    qDeleteAll(list);
    names.sort();
    return names;
}

// Returns the sorted names of the regions listed in the horizon manager.
QStringList modelRegionNames(QStandardItemModel *model)
{
    QStringList names;
    for (int i = 0; i < model->rowCount(); ++i)
        names.append(model->item(i, 0)->data(Qt::DisplayRole).toString());
    names.sort();
    return names;
}

#if 0
// Debugging printout. Prints the list of az/alt points in a region.
bool printAzAlt(QStandardItemModel *model, int region)
{
    if (model->rowCount() <= region)
        return false;

    const auto reg = model->item(region);
    const int numPoints = reg->rowCount();
    for (int i = 0; i < numPoints; ++i)
    {
        QStandardItem *azItem  = reg->child(i, 1);
        QStandardItem *altItem = reg->child(i, 2);

        const dms az  = dms::fromString(azItem->data(Qt::DisplayRole).toString(), true);
        const dms alt = dms::fromString(altItem->data(Qt::DisplayRole).toString(), true);

        fprintf(stderr, "az %f alt %f\n", az.Degrees(), alt.Degrees());
    }
    return true;
}
#endif

}  // namespace

// Returns the nth region.
QStandardItem *TestArtificialHorizon::getRegion(int region)
{
    return m_Model->item(region);
}


// Creates a list of SkyPoints corresponding to the points in the nth region.
QList<SkyPoint> TestArtificialHorizon::getRegionPoints(int region)
{
    const auto reg = getRegion(region);
    const int numPoints = reg->rowCount();
    QList<SkyPoint> pts;
    for (int i = 0; i < numPoints; ++i)
    {
        QStandardItem *azItem  = reg->child(i, 1);
        QStandardItem *altItem = reg->child(i, 2);
        const dms az  = dms::fromString(azItem->data(Qt::DisplayRole).toString(), true);
        const dms alt = dms::fromString(altItem->data(Qt::DisplayRole).toString(), true);
        SkyPoint p;
        p.setAz(az);
        p.setAlt(alt);
        pts.append(p);
    }
    return pts;
}

// Returns true if the SkyList contains the same az/alt points as the region.
bool TestArtificialHorizon::compareLivePreview(int region, SkyList *previewPoints)
{
    if (m_Model->rowCount() <= region)
        return false;
    QList<SkyPoint> regionPoints = getRegionPoints(region);
    if (previewPoints->size() != regionPoints.size())
        return false;
    for (int i = 0; i < regionPoints.size(); ++i)
    {
        if (previewPoints->at(i)->az().Degrees() != regionPoints[i].az().Degrees() ||
                previewPoints->at(i)->alt().Degrees() != regionPoints[i].alt().Degrees())
            return false;
    }
    return true;
}

// Checks for a testing bug where all az/alt points were repeated.
bool TestArtificialHorizon::checkForRepeatedAzAlt(int region)
{
    if (m_Model->rowCount() <= region)
        return false;
    const auto reg = getRegion(region);
    const int numPoints = reg->rowCount();
    double azKeep = 0, altKeep = 0;
    for (int i = 0; i < numPoints; ++i)
    {
        QStandardItem *azItem  = reg->child(i, 1);
        QStandardItem *altItem = reg->child(i, 2);

        const dms az  = dms::fromString(azItem->data(Qt::DisplayRole).toString(), true);
        const dms alt = dms::fromString(altItem->data(Qt::DisplayRole).toString(), true);

        if (i == 0)
        {
            azKeep = az.Degrees();
            altKeep = alt.Degrees();
        }
        else
        {
            if (az.Degrees() == azKeep || altKeep == alt.Degrees())
            {
                fprintf(stderr, "Repeated point in Region %d pt %d: %f %f\n", region, i, az.Degrees(), alt.Degrees());
                return false;
            }
        }
    }
    return true;
}

void TestArtificialHorizon::testArtificialHorizon()
{
    // Open the Artificial Horizon menu and instantiate the interface.
    KStars::Instance()->slotHorizonManager();
    SkyMap *skymap = KStars::Instance()->map();

    ArtificialHorizonComponent *horizonComponent = KStarsData::Instance()->skyComposite()->artificialHorizon();

    // Region buttons
    KTRY_AH_GADGET(QPushButton, addRegionB);
    KTRY_AH_GADGET(QPushButton, removeRegionB);
    KTRY_AH_GADGET(QPushButton, toggleCeilingB);
    KTRY_AH_GADGET(QPushButton, saveB);
    // Points buttons
    KTRY_AH_GADGET(QPushButton, addPointB);
    KTRY_AH_GADGET(QPushButton, removePointB);
    KTRY_AH_GADGET(QPushButton, clearPointsB);
    KTRY_AH_GADGET(QPushButton, selectPointsB);
    // Views
    KTRY_AH_GADGET(QTableView, pointsList);
    KTRY_AH_GADGET(QListView, regionsList);

    // This is the underlying data structure for the entire UI.
    m_Model = static_cast<QStandardItemModel*>(regionsList->model());

    // There shouldn't be any regions at the start.
    QVERIFY(regionsList->model()->rowCount() == 0);

    // There should be a live preview.
    QVERIFY(!horizonComponent->livePreview.get());

    // Add a region.
    KTRY_AH_CLICK(addRegionB);

    // There should now be  one region, it has no points, is checked, and named "Region 1".
    QVERIFY(regionsList->currentIndex().row() == 0);
    QVERIFY(getRegion(0)->rowCount() == 0);
    QVERIFY(getRegion(0)->checkState() == Qt::Checked);
    QVERIFY(m_Model->index(0, 0).data( Qt::DisplayRole ).toString() == QString("Region 1"));

    // Check we can toggle on and off "enable" with a mouse click.
    QVERIFY(clickEnableRegion(regionsList, 0));
    QVERIFY(getRegion(0)->checkState() == Qt::Unchecked);
    QVERIFY(clickEnableRegion(regionsList, 0));
    QVERIFY(getRegion(0)->checkState() == Qt::Checked);

    // Mouse-click entry of points shouldn't be enabled yet.
    QVERIFY(!selectPointsB->isChecked());

    // Enable mouse-click entry of points
    KTRY_AH_CLICK(selectPointsB);
    QVERIFY(selectPointsB->isChecked());

    // Add 5 points to the region by clicking on the skymap.
    skyClick(skymap, 200, 200);
    skyClick(skymap, 250, 250);
    skyClick(skymap, 300, 300);
    skyClick(skymap, 350, 350);
    skyClick(skymap, 400, 400);

    // Make sure there are 5 points now for region 0.
    QCOMPARE(getRegion(0)->rowCount(), 5);
    QVERIFY(checkForRepeatedAzAlt(0));

    // Turn this region into a ceiling, check it was noted, and turn that off.
    QVERIFY(!getRegion(0)->data(Qt::UserRole).toBool());
    KTRY_AH_CLICK(toggleCeilingB);
    QVERIFY(getRegion(0)->data(Qt::UserRole).toBool());
    KTRY_AH_CLICK(toggleCeilingB);

    // Add a 2nd region. This also turns of mouse-entry of points.
    KTRY_AH_CLICK(addRegionB);
    QVERIFY(!selectPointsB->isChecked());

    // The new region shouldn't have any points, but the first should still have 5.
    QCOMPARE(getRegion(0)->rowCount(), 5);
    QVERIFY(0 == getRegion(1)->rowCount());

    // Add 2 points to the 2nd region.
    KTRY_AH_CLICK(selectPointsB);
    skyClick(skymap, 400, 400);
    skyClick(skymap, 450, 450);
    QCOMPARE(getRegion(0)->rowCount(), 5);
    QVERIFY(2 == getRegion(1)->rowCount());
    QVERIFY(checkForRepeatedAzAlt(0));
    QVERIFY(checkForRepeatedAzAlt(1));

    // Make sure the live preview reflects the points in the 2nd region.
    QVERIFY(horizonComponent->livePreview.get());
    QVERIFY(compareLivePreview(1, horizonComponent->livePreview->points()));

    // The 2nd region should still be the active one.
    QVERIFY(1 == regionsList->currentIndex().row());

    // Select the first region, and make sure it becomes active.
    QVERIFY(clickSelectRegion(regionsList, 0));
    QVERIFY(0 == regionsList->currentIndex().row());

    // Keep these points for later comparison.
    QList<SkyPoint> pointsA = getRegionPoints(0);

    // Click on the skymap to add a new point to the first region.
    skyClick(skymap, 450, 450);
    // The 1st region should now have one more point.
    QVERIFY(6 == getRegion(0)->rowCount());
    QVERIFY(2 == getRegion(1)->rowCount());

    // The point should have been appended to the end of the 1st region.
    QList<SkyPoint> pointsB = getRegionPoints(0);
    QVERIFY(pointsA.size() + 1 == pointsB.size());
    for (int i = 0; i < pointsA.size(); i++)
        QVERIFY(pointsA[i] == pointsB[i]);

    QVERIFY(checkForRepeatedAzAlt(0));
    QVERIFY(checkForRepeatedAzAlt(1));

    // Make sure the live preview now reflects the points in the 1st region.
    QVERIFY(horizonComponent->livePreview.get());
    QVERIFY(compareLivePreview(0, horizonComponent->livePreview->points()));

    // Select the 3rd point in the 1st region
    QVERIFY(clickSelectPoint(pointsList, 0, 2));
    QVERIFY(2 == pointsList->currentIndex().row());

    // Copy the points for later comparison.
    pointsA = getRegionPoints(0);

    // Insert a point after the (just selected) 3rd point by clicking on the SkyMap.
    skyClick(skymap, 375, 330);
    QVERIFY(7 == getRegion(0)->rowCount());
    QVERIFY(2 == getRegion(1)->rowCount());

    // The new point should have been place in the middle.
    pointsB = getRegionPoints(0);
    QVERIFY(pointsA.size() + 1 == pointsB.size());
    for (int i = 0; i < 3; i++)
        QVERIFY(pointsA[i] == pointsB[i]);
    for (int i = 3; i < pointsA.size(); i++)
        QVERIFY(pointsA[i] == pointsB[i + 1]);

    QVERIFY(checkForRepeatedAzAlt(0));
    QVERIFY(checkForRepeatedAzAlt(1));

    // Select the 5th point in the 1st region and delete it.
    QVERIFY(clickSelectPoint(pointsList, 0, 4));
    QVERIFY(4 == pointsList->currentIndex().row());
    KTRY_AH_CLICK(removePointB);

    // There should now be one less point in the 1st region.
    QVERIFY(6 == getRegion(0)->rowCount());
    QVERIFY(2 == getRegion(1)->rowCount());

    QVERIFY(checkForRepeatedAzAlt(0));
    QVERIFY(checkForRepeatedAzAlt(1));

    // Clear all the points in the (currently selected) 1st region.
    KTRY_AH_CLICK(clearPointsB);
    QVERIFY(0 == getRegion(0)->rowCount());
    QVERIFY(2 == getRegion(1)->rowCount());

    // Remove the original 1st region. The 2nd region becomes the 1st one.
    pointsA = getRegionPoints(1);
    KTRY_AH_CLICK(removeRegionB);
    QVERIFY(2 == getRegion(0)->rowCount());
    pointsB = getRegionPoints(0);

    // FIXME disabled during migration to Qt6
    //QVERIFY(pointsA == pointsB);

    QVERIFY(checkForRepeatedAzAlt(0));

    // Apply, then close the Artificial Horizon menu.

    // Equivalent to clicking the apply button.
    KStars::Instance()->m_HorizonManager->slotSaveChanges();
    // same as clicking X to close the window.
    KStars::Instance()->m_HorizonManager->close();

    // Should no longer have a live preview.
    QVERIFY(!horizonComponent->livePreview.get());

    // Re-open the menu.
    KStars::Instance()->slotHorizonManager();

    // The 2-point region should still be there.
    QVERIFY(regionsList->model()->rowCount() == 1);
    QVERIFY(2 == getRegion(0)->rowCount());

    // There should be a live preview again.
    QVERIFY(horizonComponent->livePreview.get());
    QVERIFY(compareLivePreview(0, horizonComponent->livePreview->points()));

    // This section tests to make sure that, when a region is enabled,
    // the horizon component's isVisible() method reflects the values
    // of the region. Will test using the 2 points of the saved region above.

    // Get the approximate azimuth and altitude at the midpoint of the 2-point region.
    pointsA = getRegionPoints(0);
    QVERIFY(2 == pointsA.size());
    const double az = (pointsA[0].az().Degrees() + pointsA[1].az().Degrees()) / 2.0;
    const double alt = (pointsA[0].alt().Degrees() + pointsA[1].alt().Degrees()) / 2.0;

    // Make sure the region is enabled.
    const auto state = getRegion(0)->checkState();
    if (state != Qt::Checked)
    {
        QVERIFY(clickEnableRegion(regionsList, 0));
        QVERIFY(getRegion(0)->checkState() == Qt::Checked);
    }

    // Same as clicking the apply button.
    KStars::Instance()->m_HorizonManager->slotSaveChanges();

    // Verify that isVisible() roughly reflects the region's limit.
    QVERIFY(horizonComponent->getHorizon().isVisible(az, alt + 5));
    QVERIFY(!horizonComponent->getHorizon().isVisible(az, alt - 5));

    // Turn the line into a ceiling line. The visibility should be reversed.
    KTRY_AH_CLICK(toggleCeilingB);
    KStars::Instance()->m_HorizonManager->slotSaveChanges();
    QVERIFY(!horizonComponent->getHorizon().isVisible(az, alt + 5));
    QVERIFY(horizonComponent->getHorizon().isVisible(az, alt - 5));
    // and turn ceiling off for that line, and the original visibility returns.
    KTRY_AH_CLICK(toggleCeilingB);
    KStars::Instance()->m_HorizonManager->slotSaveChanges();
    QVERIFY(horizonComponent->getHorizon().isVisible(az, alt + 5));
    QVERIFY(!horizonComponent->getHorizon().isVisible(az, alt - 5));

    // Now Disable the constraint.
    QVERIFY(clickEnableRegion(regionsList, 0));
    QVERIFY(getRegion(0)->checkState() == Qt::Unchecked);
    // Same as clicking the apply button.
    KStars::Instance()->m_HorizonManager->slotSaveChanges();
    // The constraint should be at -90 when not enabled.
    QVERIFY(horizonComponent->getHorizon().isVisible(az, -89));

    // Finally enable the region again, click apply, and exit the module.
    // The constraint should still be there, even with the menu closed.
    QVERIFY(clickEnableRegion(regionsList, 0));
    QVERIFY(getRegion(0)->checkState() == Qt::Checked);
    KStars::Instance()->m_HorizonManager->slotSaveChanges();
    KStars::Instance()->m_HorizonManager->close();
    QVERIFY(horizonComponent->getHorizon().isVisible(az, alt + 5));
    QVERIFY(!horizonComponent->getHorizon().isVisible(az, alt - 5));
}

void TestArtificialHorizon::testRenameRegion()
{
    KStars::Instance()->slotHorizonManager();
    SkyMap *skymap = KStars::Instance()->map();
    HorizonManager *manager = KStars::Instance()->m_HorizonManager;
    const ArtificialHorizon &horizon = KStarsData::Instance()->skyComposite()->artificialHorizon()->getHorizon();

    KTRY_AH_GADGET(QPushButton, addRegionB);
    KTRY_AH_GADGET(QPushButton, removeRegionB);
    KTRY_AH_GADGET(QPushButton, clearPointsB);
    KTRY_AH_GADGET(QPushButton, selectPointsB);
    KTRY_AH_GADGET(QListView, regionsList);
    m_Model = static_cast<QStandardItemModel*>(regionsList->model());

    // Regions left by the previous test function stay in the list, add two of our own after them.
    const int first = m_Model->rowCount();
    const int second = first + 1;
    for (int r = 0; r < 2; ++r)
    {
        KTRY_AH_CLICK(addRegionB);
        KTRY_AH_CLICK(selectPointsB);
        QVERIFY(selectPointsB->isChecked());
        skyClick(skymap, 150 + 100 * r, 300);
        skyClick(skymap, 200 + 100 * r, 250);
        skyClick(skymap, 250 + 100 * r, 300);
        QCOMPARE(getRegion(first + r)->rowCount(), 3);
    }
    getRegion(first)->setText("Trees");
    getRegion(second)->setText("House");
    manager->slotSaveChanges();
    QCOMPARE(regionNames(horizon), modelRegionNames(m_Model));
    QCOMPARE(storedRegionNames(), modelRegionNames(m_Model));
    const QList<SkyPoint> treesPoints = getRegionPoints(first);

    // Rename a region and apply: the stored region gets the new name, no copy remains under the old one.
    getRegion(first)->setText("Trees 2");
    manager->slotSaveChanges();
    QCOMPARE(countRegions(horizon, "Trees"), 0);
    QCOMPARE(countRegions(horizon, "Trees 2"), 1);
    QCOMPARE(regionNames(horizon), modelRegionNames(m_Model));
    QCOMPARE(storedRegionNames(), modelRegionNames(m_Model));
    QCOMPARE(regionByName(horizon, "Trees 2")->list()->points()->size(), treesPoints.size());

    // Applying again changes nothing.
    manager->slotSaveChanges();
    QCOMPARE(regionNames(horizon), modelRegionNames(m_Model));
    QCOMPARE(storedRegionNames(), modelRegionNames(m_Model));

    // Swap the names of the two regions: each name stays once and moves with its points.
    getRegion(first)->setText("House");
    getRegion(second)->setText("Trees 2");
    manager->slotSaveChanges();
    QCOMPARE(countRegions(horizon, "House"), 1);
    QCOMPARE(countRegions(horizon, "Trees 2"), 1);
    QCOMPARE(regionNames(horizon), modelRegionNames(m_Model));
    QCOMPARE(storedRegionNames(), modelRegionNames(m_Model));
    const SkyList *housePoints = regionByName(horizon, "House")->list()->points();
    QCOMPARE(housePoints->size(), treesPoints.size());
    QCOMPARE(housePoints->first()->az().Degrees(), treesPoints.first().az().Degrees());
    QCOMPARE(housePoints->first()->alt().Degrees(), treesPoints.first().alt().Degrees());

    // Rename a region without applying, then remove it: the stored region is removed.
    getRegion(first)->setText("Shed");
    QVERIFY(clickSelectRegion(regionsList, first));
    QCOMPARE(regionsList->currentIndex().row(), first);
    KTRY_AH_CLICK(removeRegionB);
    QCOMPARE(countRegions(horizon, "House"), 0);
    QCOMPARE(countRegions(horizon, "Shed"), 0);
    manager->slotSaveChanges();
    QCOMPARE(regionNames(horizon), modelRegionNames(m_Model));
    QCOMPARE(storedRegionNames(), modelRegionNames(m_Model));

    // Remove the other region too, leaving the regions of the previous test function.
    QCOMPARE(getRegion(first)->data(Qt::DisplayRole).toString(), QString("Trees 2"));
    QVERIFY(clickSelectRegion(regionsList, first));
    QCOMPARE(regionsList->currentIndex().row(), first);
    KTRY_AH_CLICK(removeRegionB);
    QCOMPARE(countRegions(horizon, "Trees 2"), 0);
    manager->slotSaveChanges();
    QCOMPARE(m_Model->rowCount(), first);
    QCOMPARE(regionNames(horizon), modelRegionNames(m_Model));
    QCOMPARE(storedRegionNames(), modelRegionNames(m_Model));
    manager->close();
}

void TestArtificialHorizon::testRemovePointFromEmptyRegion()
{
    KStars::Instance()->slotHorizonManager();
    SkyMap *skymap = KStars::Instance()->map();
    HorizonManager *manager = KStars::Instance()->m_HorizonManager;
    ArtificialHorizonComponent *horizonComponent = KStarsData::Instance()->skyComposite()->artificialHorizon();

    KTRY_AH_GADGET(QPushButton, addRegionB);
    KTRY_AH_GADGET(QPushButton, removeRegionB);
    KTRY_AH_GADGET(QPushButton, removePointB);
    KTRY_AH_GADGET(QPushButton, selectPointsB);
    KTRY_AH_GADGET(QTableView, pointsList);
    KTRY_AH_GADGET(QListView, regionsList);
    m_Model = static_cast<QStandardItemModel*>(regionsList->model());

    // A new region has no points and no current point, but an (empty) live preview.
    const int region = m_Model->rowCount();
    KTRY_AH_CLICK(addRegionB);
    QCOMPARE(regionsList->currentIndex().row(), region);
    QCOMPARE(getRegion(region)->rowCount(), 0);
    QVERIFY(!pointsList->currentIndex().isValid());
    QVERIFY(horizonComponent->livePreview.get());

    // Removing a point does nothing.
    KTRY_AH_CLICK(removePointB);
    QCOMPARE(getRegion(region)->rowCount(), 0);
    QCOMPARE(regionsList->currentIndex().row(), region);

    // Add a point, remove it, then remove once more.
    KTRY_AH_CLICK(selectPointsB);
    QVERIFY(selectPointsB->isChecked());
    skyClick(skymap, 300, 300);
    QCOMPARE(getRegion(region)->rowCount(), 1);
    KTRY_AH_CLICK(removePointB);
    QCOMPARE(getRegion(region)->rowCount(), 0);
    KTRY_AH_CLICK(removePointB);
    QCOMPARE(getRegion(region)->rowCount(), 0);

    // Leave the regions of the previous test functions.
    KTRY_AH_CLICK(removeRegionB);
    QCOMPARE(m_Model->rowCount(), region);
    manager->slotSaveChanges();
    manager->close();
}

void TestArtificialHorizon::testCloseAfterSkyMapDeleted()
{
    KStars * const ks = KStars::Instance();
    QVERIFY(ks != nullptr);

    // Open the horizon manager
    if (ks->m_HorizonManager == nullptr || !ks->m_HorizonManager->isVisible())
        ks->slotHorizonManager();
    QTRY_VERIFY_WITH_TIMEOUT(ks->m_HorizonManager != nullptr && ks->m_HorizonManager->isVisible(), 1000);

    // An open star-hop dialog is a child of the sky map, so it is destroyed while the sky map
    // itself is being deleted, after SkyMap::Instance() has been cleared (Sentry KSTARS-HT)
    QPointer<StarHopperDialog> starHopper = new StarHopperDialog(ks->map());
    starHopper->show();

    // Closing the main window deletes the sky map in slotAboutToQuit(), while the horizon manager
    // remains open until the application closes it. Call the slot directly rather than closing the
    // main window, which would also delete the KStars instance used by the test harness.
    ks->slotAboutToQuit();
    QVERIFY(ks->map() == nullptr);
    QVERIFY(SkyMap::Instance() == nullptr);
    QVERIFY(starHopper.isNull());

    // The horizon manager forces a sky map update when closed
    QVERIFY(ks->m_HorizonManager->close());
    QVERIFY(!ks->m_HorizonManager->isVisible());

    // Setting the time over D-Bus updates the sky map and sky objects too
    ks->slotSetTimeToNow();
}

void TestArtificialHorizon::testClearAppliedRegion()
{
    KStars::Instance()->slotHorizonManager();
    SkyMap *skymap = KStars::Instance()->map();
    HorizonManager *manager = KStars::Instance()->m_HorizonManager;
    ArtificialHorizonComponent *horizonComponent = KStarsData::Instance()->skyComposite()->artificialHorizon();

    KTRY_AH_GADGET(QPushButton, addRegionB);
    KTRY_AH_GADGET(QPushButton, removeRegionB);
    KTRY_AH_GADGET(QPushButton, clearPointsB);
    KTRY_AH_GADGET(QPushButton, selectPointsB);
    KTRY_AH_GADGET(QListView, regionsList);
    m_Model = static_cast<QStandardItemModel*>(regionsList->model());
    QCOMPARE(m_Model->rowCount(), 0);

    // The regions are only drawn along with the ground, or while there is a live preview.
    const bool showGround = Options::showGround();
    Options::setShowGround(true);

    KTRY_AH_CLICK(addRegionB);
    KTRY_AH_CLICK(selectPointsB);
    skyClick(skymap, 200, 300);
    skyClick(skymap, 250, 250);
    skyClick(skymap, 300, 300);
    QCOMPARE(getRegion(0)->rowCount(), 3);
    manager->slotSaveChanges();

    const auto &regions = *horizonComponent->getHorizon().horizonList();
    QCOMPARE(regions.size(), 1);
    QVERIFY(regions[0]->enabled());
    QCOMPARE(regions[0]->list()->points()->size(), 3);

    // The region remains, without points. Redraw and save it in this state.
    KTRY_AH_CLICK(clearPointsB);
    QCOMPARE(getRegion(0)->rowCount(), 0);
    QCOMPARE(regions.size(), 1);
    QVERIFY(regions[0]->list() == nullptr);
    skymap->forceUpdateNow();
    horizonComponent->save();

    // The region can get new points.
    KTRY_AH_CLICK(selectPointsB);
    skyClick(skymap, 250, 300);
    skyClick(skymap, 300, 250);
    QCOMPARE(getRegion(0)->rowCount(), 2);
    manager->slotSaveChanges();
    QCOMPARE(regions.size(), 1);
    QCOMPARE(regions[0]->list()->points()->size(), 2);

    // Leave no regions behind for the next test function.
    KTRY_AH_CLICK(removeRegionB);
    QCOMPARE(m_Model->rowCount(), 0);
    manager->slotSaveChanges();
    QVERIFY(regions.isEmpty());
    manager->close();
    Options::setShowGround(showGround);
}

QTEST_KSTARS_MAIN(TestArtificialHorizon)

#endif // HAVE_INDI
