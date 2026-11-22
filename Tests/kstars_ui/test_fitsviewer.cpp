/*
    KStars UI tests for the FITS Viewer
    SPDX-FileCopyrightText: 2026 Andreas R. <temp@ruthner.net>
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "test_fitsviewer.h"

#if defined(HAVE_INDI)

#include "kstars_ui_tests.h"
#include "kstars.h"
#include "Options.h"
#include "fitsviewer/fitstab.h"
#include "fitsviewer/fitsview.h"
#include "fitsviewer/fitsviewer.h"

#include <KActionCollection>

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QSplitter>
#include <QTabWidget>
#include <QTimer>
#include <QToolBox>

#include <fitsio.h>

#include <functional>
#include <vector>

namespace
{
// Small enough to fit the view at 100 %
constexpr long IMAGE_WIDTH = 400;
constexpr long IMAGE_HEIGHT = 300;

// Runs an action while rejecting any dialog it opens. Returns true if a dialog was shown. If dialogParent is
// given, it receives the parent of the (last) dialog. beforeReject runs while the dialog is still open.
bool triggerRejectingDialogs(QAction *action, QPointer<QWidget> *dialogParent = nullptr,
                             const std::function<void(QDialog *)> &beforeReject = {})
{
    bool dialogShown = false;
    QTimer closer;
    closer.setInterval(100);
    QObject::connect(&closer, &QTimer::timeout, [&dialogShown, dialogParent, &beforeReject]()
    {
        if (auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
        {
            dialogShown = true;
            if (dialogParent)
                *dialogParent = dialog->parentWidget();
            if (beforeReject)
                beforeReject(dialog);
            dialog->reject();
        }
    });
    closer.start();
    action->trigger();
    closer.stop();
    return dialogShown;
}
}

TestFITSViewer::TestFITSViewer(QObject *parent) : QObject(parent)
{
}

void TestFITSViewer::initTestCase()
{
    // The tests look at the QFileDialog itself (its parent, its folder). A platform theme with native dialogs, e.g.
    // Plasma's, shows a dialog of its own instead, without the viewer as its parent widget.
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);

    // No star detection on every image: the test images have no stars
    Options::setAutoHFR(false);

    m_Viewer = KStars::Instance()->createFITSViewer(true);
    QVERIFY(m_Viewer);
    m_Viewer->resize(1000, 800);
}

void TestFITSViewer::cleanupTestCase()
{
    if (m_Viewer)
        m_Viewer->close();
    m_Viewer.clear();
}

void TestFITSViewer::init()
{
    // Below the test HOME (not in the temporary directory, whose files the viewer treats as Ekos previews)
    m_Dir.reset(new QTemporaryDir(QDir::homePath() + "/blink-XXXXXX"));
    QVERIFY(m_Dir->isValid());
    QVERIFY(writeImage("img_1.fits", 1));
    QVERIFY(writeImage("img_2.fits", 2));
    QVERIFY(writeImage("img_10.fits", 10));
    QVERIFY(writeImage("sub/img_3.fits", 3));

    m_Viewer->blinkDirectory(m_Dir->path());
    QVERIFY(waitForTitle("1/4 img_1.fits"));
}

void TestFITSViewer::cleanup()
{
    for (int count = m_Viewer->tabs().size(); count > 0; --count)
        m_Viewer->closeTab(0);
    m_Dir.reset();
}

bool TestFITSViewer::writeImage(const QString &relativePath, int seed, bool recent)
{
    const QString path = imagePath(relativePath);
    QDir().mkpath(QFileInfo(path).absolutePath());

    std::vector<uint16_t> pixels(IMAGE_WIDTH * IMAGE_HEIGHT);
    for (long y = 0; y < IMAGE_HEIGHT; ++y)
        for (long x = 0; x < IMAGE_WIDTH; ++x)
            pixels[y * IMAGE_WIDTH + x] = static_cast<uint16_t>(1000 + (x * 7 + y * 3 + seed * 997) % 20000);

    // Written under another name and renamed, so a scan never sees a half-written image
    const QString partial = path + ".part";
    fitsfile *fptr = nullptr;
    int status = 0;
    long naxes[2] = { IMAGE_WIDTH, IMAGE_HEIGHT };
    fits_create_file(&fptr, partial.toLocal8Bit().constData(), &status);
    fits_create_img(fptr, USHORT_IMG, 2, naxes, &status);
    fits_write_img(fptr, TUSHORT, 1, IMAGE_WIDTH * IMAGE_HEIGHT, pixels.data(), &status);
    fits_close_file(fptr, &status);
    if (status != 0)
        return false;

    if (!recent)
    {
        // An image saved a while ago: not one that may still be being written
        QFile file(partial);
        if (!file.open(QIODevice::ReadWrite)
                || !file.setFileTime(QDateTime::currentDateTime().addSecs(-60), QFileDevice::FileModificationTime))
            return false;
        file.close();
    }
    return QFile::rename(partial, path);
}

QString TestFITSViewer::imagePath(const QString &relativePath) const
{
    return QDir(m_Dir->path()).absoluteFilePath(relativePath);
}

QTabWidget *TestFITSViewer::tabWidget() const
{
    return qobject_cast<QTabWidget *>(m_Viewer->centralWidget());
}

QPointer<FITSTab> TestFITSViewer::blinkTab() const
{
    QTabWidget *tabs = tabWidget();
    if (tabs == nullptr || tabs->currentIndex() < 0 || tabs->currentIndex() >= m_Viewer->tabs().size())
        return nullptr;
    return m_Viewer->tabs().at(tabs->currentIndex());
}

QSharedPointer<FITSView> TestFITSViewer::view() const
{
    QPointer<FITSTab> tab = blinkTab();
    return tab ? tab->getView() : QSharedPointer<FITSView>();
}

QString TestFITSViewer::currentTitle() const
{
    QTabWidget *tabs = tabWidget();
    if (tabs == nullptr || tabs->currentIndex() < 0)
        return QString();
    // KDE may add accelerator markers to tab titles
    return tabs->tabText(tabs->currentIndex()).remove('&');
}

QAction *TestFITSViewer::viewerAction(const QString &name) const
{
    return m_Viewer->actionCollection()->action(name);
}

bool TestFITSViewer::waitForTitle(const QString &title, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs)
    {
        if (currentTitle() == title)
            return true;
        QTest::qWait(50);
    }
    qWarning() << "Tab title is" << currentTitle() << "instead of" << title;
    return false;
}

void TestFITSViewer::testFileDialogsBelongToViewer()
{
    // The viewer's own Open Image and Open/Blink Directory dialogs belong to the viewer window, so focus returns to
    // the viewer when they close (it went to the KStars window and the viewer ended up behind it)
    QPointer<QWidget> parent;
    QVERIFY(triggerRejectingDialogs(viewerAction("file_open"), &parent));
    QCOMPARE(parent.data(), static_cast<QWidget *>(m_Viewer.get()));
    parent.clear();
    QVERIFY(triggerRejectingDialogs(viewerAction("blink"), &parent));
    QCOMPARE(parent.data(), static_cast<QWidget *>(m_Viewer.get()));
    // The viewer with its blink tab stays open
    QCOMPARE(m_Viewer->tabs().size(), 1);

    // From the KStars window: each opens a new viewer. Cancelled, that viewer doesn't stay behind empty.
    KStars *ks = KStars::Instance();
    const int viewers = ks->getFITSViewers().size();
    for (const QString &name :
            {
                QStringLiteral("open_file"), QStringLiteral("blink_directory")
            })
    {
        parent.clear();
        QVERIFY(triggerRejectingDialogs(ks->actionCollection()->action(name), &parent));
        QVERIFY2(parent && qobject_cast<FITSViewer *>(parent.data()) != nullptr && parent.data() != m_Viewer.get(),
                 qPrintable(name + ": the dialog doesn't belong to the new viewer"));
        QTRY_COMPARE_WITH_TIMEOUT(ks->getFITSViewers().size(), viewers, 5000);
    }

    // Something else closes the new viewer while its dialog is open (EkosLive closes all viewers when the profile
    // is stopped): it isn't closed a second time afterwards (that removed it twice from the list of viewers)
    parent.clear();
    int terminated = 0;
    QVERIFY(triggerRejectingDialogs(ks->actionCollection()->action("open_file"), &parent, [&terminated](QDialog * dialog)
    {
        if (auto viewer = qobject_cast<FITSViewer *>(dialog->parentWidget()))
        {
            QObject::connect(viewer, &FITSViewer::terminated, viewer, [&terminated]()
            {
                ++terminated;
            });
            viewer->close();
        }
    }));
    QCOMPARE(terminated, 1);
    QTRY_COMPARE_WITH_TIMEOUT(ks->getFITSViewers().size(), viewers, 5000);
    QVERIFY(ks->getFITSViewers().contains(m_Viewer));
}

void TestFITSViewer::testSidePanelsToggle()
{
    QSharedPointer<FITSView> fitsView = view();
    QVERIFY(fitsView);
    auto splitter = qobject_cast<QSplitter *>(fitsView->parentWidget());
    QVERIFY(splitter != nullptr);
    auto toolBox = blinkTab()->findChild<QToolBox *>();
    QVERIFY(toolBox != nullptr);
    auto toolBoxOpen = [splitter]()
    {
        return splitter->sizes().value(0) > 0;
    };
    auto shownPage = [toolBox]()
    {
        return toolBox->itemText(toolBox->currentIndex()).remove('&');
    };
    QVERIFY(!toolBoxOpen());

    // File > FITS Header opens the tool box on the header, a second click closes it
    viewerAction("fits_header")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(toolBoxOpen(), 5000);
    QCOMPARE(shownPage(), QString("FITS Header"));
    viewerAction("fits_header")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!toolBoxOpen(), 5000);

    // Another page while the tool box is open: it switches the page and stays open
    viewerAction("fits_header")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(toolBoxOpen(), 5000);
    viewerAction("image_stats")->trigger();
    QCOMPARE(shownPage(), QString("Statistics"));
    QVERIFY(toolBoxOpen());
    viewerAction("image_stats")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!toolBoxOpen(), 5000);

}

QTEST_KSTARS_MAIN(TestFITSViewer)

#endif // HAVE_INDI
