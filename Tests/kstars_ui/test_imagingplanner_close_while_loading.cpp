/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "config-kstars.h"

#include "../testhelpers.h"

#include "kstars.h"
#include "kstarsdata.h"
#include "Options.h"
#include "tools/imagingplanner.h"

#include <QApplication>
#include <QFile>
#include <QPointer>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QTimer>

/**
 * @brief Closing KStars while the Imaging Planner loads its catalog.
 *
 * The planner processes events while it reads its catalog. Closing KStars at that time deleted KStarsData and with
 * it the planner, which then went on loading into the deleted object (Sentry KSTARS-157).
 *
 * This test creates its own KStars instance and closes it, so it does not use QTEST_KSTARS_MAIN and its wizards.
 */
class TestImagingPlannerCloseWhileLoading : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testCloseWhileLoading();
};

void TestImagingPlannerCloseWhileLoading::initTestCase()
{
    KTEST_BEGIN();

    // The UI tests use the resources of the application, not a user-customized file
    KStars::setResourceFile(":/kxmlgui5/kstars/kstarsui.rc");

    // The startup wizard is a modal dialog, which this test does not handle
    Options::setRunStartupWizard(false);
}

void TestImagingPlannerCloseWhileLoading::cleanupTestCase()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    KTEST_END();
}

void TestImagingPlannerCloseWhileLoading::testCloseWhileLoading()
{
#ifdef HAVE_INDI
    // A catalog long enough to still be loading when KStars closes
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString catalog = dir.filePath("all.csv");
    {
        QFile file(catalog);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        QTextStream out(&file);
        for (int i = 1; i <= 5000; i++)
            out << "NGC " << i << "\n";
    }
    Options::setImagingPlannerCatalogPath(catalog);

    KStars *ks = KStars::createInstance(true, false, QString());
    QVERIFY(ks != nullptr);
    QVERIFY(!ks->isLoading());
    QPointer<KStars> instance(ks);

    QPointer<ImagingPlanner> planner(ks->data()->imagingPlanner());
    QVERIFY(!planner.isNull());

    // The planner is disabled while it loads its catalog. Close KStars then, as the user does.
    bool closed = false;
    QTimer closer;
    closer.setInterval(1);
    connect(&closer, &QTimer::timeout, this, [&]()
    {
        if (!closed && !instance.isNull() && !planner.isNull() && planner->isVisible() && !planner->isEnabled())
        {
            closed = true;
            closer.stop();
            instance->close();
        }
    });
    closer.start();

    // The planner loads its catalog when it is first shown
    planner->show();

    QTRY_VERIFY_WITH_TIMEOUT(closed, 60000);

    // KStars closed with the planner, and nothing crashed
    QTRY_VERIFY_WITH_TIMEOUT(instance.isNull(), 30000);
    QVERIFY(planner.isNull());
    QVERIFY(KStars::Instance() == nullptr);
#else
    QSKIP("The Imaging Planner needs INDI.");
#endif
}

QTEST_MAIN(TestImagingPlannerCloseWhileLoading)

#include "test_imagingplanner_close_while_loading.moc"
