/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "config-kstars.h"

#include "../testhelpers.h"

#include "kstars.h"
#include "kstarsdata.h"
#include "Options.h"
#include "skymap.h"
#include "skycomponents/skymapcomposite.h"

#include <QApplication>
#include <QPointer>
#include <QTest>
#include <QTimer>

/**
 * @brief Closing the KStars window while KStars is still loading.
 *
 * Loading processes events to show its progress. A close request at that time deleted KStars and
 * its data while the constructor was still loading the sky, which then crashed (Sentry KSTARS-159,
 * KSTARS-XJ). A second launch of KStars showed the unfinished window, which made that close easy.
 *
 * This test creates its own KStars instance, so it does not use QTEST_KSTARS_MAIN and its wizards.
 */
class TestKStarsCloseWhileLoading : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testCloseWhileLoading();
};

void TestKStarsCloseWhileLoading::initTestCase()
{
    KTEST_BEGIN();

    // The UI tests use the resources of the application, not a user-customized file
    KStars::setResourceFile(":/kxmlgui5/kstars/kstarsui.rc");

    // The startup wizard is a modal dialog, which this test does not handle
    Options::setRunStartupWizard(false);
}

void TestKStarsCloseWhileLoading::cleanupTestCase()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    KTEST_END();
}

void TestKStarsCloseWhileLoading::testCloseWhileLoading()
{
    QVERIFY(KStars::Instance() == nullptr);

    bool requested = false;
    bool wasLoading = false;
    bool shownWhileLoading = true;

    // No event loop runs yet, so the first events processed are those KStars processes while loading.
    QTimer::singleShot(0, qApp, [&]()
    {
        KStars *ks = KStars::Instance();
        if (ks == nullptr)
            return;

        requested = true;
        wasLoading = ks->isLoading();

        // As a second launch of KStars does: this must not show the unfinished window.
        ks->openRequestedFiles(QList<QUrl>());
        shownWhileLoading = ks->isVisible();

        // As the user does, closing the window.
        ks->close();
    });

    KStars *ks = KStars::createInstance(true, false, QString());

    QVERIFY(requested);
    QVERIFY(wasLoading);
    QVERIFY(!shownWhileLoading);

    // KStars finished loading despite the close request
    QVERIFY(ks != nullptr);
    QCOMPARE(KStars::Instance(), ks);
    QVERIFY(!ks->isLoading());
    QVERIFY(ks->data() != nullptr);
    QVERIFY(ks->data()->skyComposite() != nullptr);
    QVERIFY(ks->map() != nullptr);

    // ...and closes now that it has.
    QPointer<KStars> instance(ks);
    QTRY_VERIFY_WITH_TIMEOUT(instance.isNull(), 30000);
    QVERIFY(KStars::Instance() == nullptr);
}

QTEST_MAIN(TestKStarsCloseWhileLoading)

#include "test_kstars_close_while_loading.moc"
