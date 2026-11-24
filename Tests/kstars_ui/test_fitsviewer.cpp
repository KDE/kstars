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
#include "fitsviewer/fitscommon.h"
#include "fitsviewer/fitsdata.h"
#include "fitsviewer/fitstab.h"
#include "fitsviewer/fitsview.h"
#include "fitsviewer/fitsviewer.h"

#include <KActionCollection>
#include <KLocalizedString>
#include <KMessageBox>
#include <KStandardAction>

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QGuiApplication>
#include <QContextMenuEvent>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolBox>

#include <fitsio.h>

#include <functional>
#include <vector>

namespace
{
// The "don't ask again" name of the Move to Trash question
const QString TRASH_QUESTION = QStringLiteral("fits_viewer_move_to_trash");

// Small enough to fit the view at 100 %, large enough to need a scroll bar when zoomed in
constexpr long IMAGE_WIDTH = 400;
constexpr long IMAGE_HEIGHT = 300;

QString trashActionName()
{
    return QString(KStandardAction::name(KStandardAction::MoveToTrash));
}

// The action of Shift+Delete
const QString TRASH_NOW_ACTION = QStringLiteral("move_to_trash_now");

// Answers the popup menu that opens next: picks the entry whose text up to the tab (the key shown) is choice, or
// closes the menu with Escape when choice is empty. Rejects any dialog that opens meanwhile. The texts are kept
// without accelerator markers: KDE adds them to the entries shortly after the menu opens.
class PopupAnswerer : public QObject
{
    public:
        explicit PopupAnswerer(const QString &choice) : m_Choice(choice)
        {
            connect(&m_Timer, &QTimer::timeout, this, &PopupAnswerer::poll);
            m_Timer.start(50);
        }
        // The texts of the menu's entries, empty until it was shown
        QStringList menuTexts;
        int dialogs { 0 };

    private:
        void poll()
        {
            if (auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
            {
                ++dialogs;
                dialog->reject();
                return;
            }
            auto menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (menu == nullptr || !menuTexts.isEmpty())
                return;
            QAction *pick = nullptr;
            for (QAction *entry : menu->actions())
            {
                const QString text = KLocalizedString::removeAcceleratorMarker(entry->text());
                menuTexts << text;
                if (!m_Choice.isEmpty() && text.section(QLatin1Char('\t'), 0, 0) == m_Choice)
                    pick = entry;
            }
            if (pick != nullptr)
            {
                menu->setActiveAction(pick);
                QTest::keyClick(menu, Qt::Key_Return);
            }
            else
                QTest::keyClick(menu, Qt::Key_Escape);
        }

        QString m_Choice;
        QTimer m_Timer;
};

// Returns true if action is an entry of a menu of the menu bar (or of one of their sub-menus)
bool inMenuBar(QMenuBar *bar, const QAction *action)
{
    QList<QMenu *> menus;
    for (QAction *entry : bar->actions())
        if (entry->menu() != nullptr)
            menus << entry->menu();
    while (!menus.isEmpty())
    {
        QMenu *menu = menus.takeFirst();
        for (QAction *entry : menu->actions())
        {
            if (entry == action)
                return true;
            if (entry->menu() != nullptr)
                menus << entry->menu();
        }
    }
    return false;
}

// Runs run() while rejecting any dialog it opens. Returns true if a dialog was shown.
bool runRejectingDialogs(const std::function<void()> &run)
{
    bool dialogShown = false;
    QTimer closer;
    closer.setInterval(100);
    QObject::connect(&closer, &QTimer::timeout, [&dialogShown]()
    {
        if (auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
        {
            dialogShown = true;
            dialog->reject();
        }
    });
    closer.start();
    run();
    closer.stop();
    return dialogShown;
}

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
    KMessageBox::enableMessage(TRASH_QUESTION);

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

QListWidget *TestFITSViewer::blinkFiles() const
{
    QPointer<FITSTab> tab = blinkTab();
    return tab ? tab->findChild<QListWidget *>("blinkFiles") : nullptr;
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

bool TestFITSViewer::trashedCopyExists(const QString &fileName) const
{
    // The trash is in the data directory of the test environment, next to the test HOME
    const QString root = QFileInfo(QDir::homePath()).absolutePath();
    QDirIterator it(root, QDir::Files | QDir::AllDirs | QDir::Hidden | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext())
    {
        const QString path = it.next();
        if (it.fileInfo().isFile() && it.fileName() == fileName && path.contains("/Trash/files/"))
            return true;
    }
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

    // From the KStars window: each opens the viewer for opened images (new, as none is open). Cancelled, that viewer
    // doesn't stay behind empty.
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

void TestFITSViewer::testDialogsStartInImageFolder()
{
    // The folder a file dialog of the action shows when it opens
    auto startFolder = [](QAction * action)
    {
        QString folder;
        triggerRejectingDialogs(action, nullptr, [&folder](QDialog * dialog)
        {
            if (auto fileDialog = qobject_cast<QFileDialog *>(dialog))
                folder = QFileInfo(fileDialog->directory().absolutePath()).canonicalFilePath();
        });
        return folder;
    };
    auto folderOf = [this](const QString & relativePath)
    {
        return QFileInfo(imagePath(relativePath)).canonicalFilePath();
    };
    auto tabCount = [](const QSharedPointer<FITSViewer> &viewer)
    {
        auto tabs = viewer ? qobject_cast<QTabWidget *>(viewer->centralWidget()) : nullptr;
        return tabs ? tabs->count() : -1;
    };

    // After blinking a folder, both dialogs start in it (not in the sub-folder of an image)
    const QString blinked = QFileInfo(m_Dir->path()).canonicalFilePath();
    QCOMPARE(startFolder(viewerAction("file_open")), blinked);
    QCOMPARE(startFolder(viewerAction("blink")), blinked);

    // An image opened another way than with Open Image (D-Bus, Ekos): its folder
    m_Viewer->loadFile(QUrl::fromLocalFile(imagePath("sub/img_3.fits")));
    QTRY_COMPARE_WITH_TIMEOUT(tabCount(m_Viewer), 2, 10000);
    QCOMPARE(startFolder(viewerAction("file_open")), folderOf("sub"));
    QCOMPARE(startFolder(viewerAction("blink")), folderOf("sub"));

    // An Ekos preview in the temporary directory doesn't change it
    QTemporaryDir previews(QDir::tempPath() + "/previews-XXXXXX");
    QVERIFY(previews.isValid());
    const QString preview = previews.filePath("preview.fits");
    QVERIFY(QFile::copy(imagePath("img_1.fits"), preview));
    m_Viewer->loadFile(QUrl::fromLocalFile(preview));
    QTRY_COMPARE_WITH_TIMEOUT(tabCount(m_Viewer), 3, 10000);
    QCOMPARE(startFolder(viewerAction("file_open")), folderOf("sub"));

    // A blinked folder with its images in a sub-folder only: the dialogs start in the blinked folder
    QVERIFY(writeImage("night/lights/img_5.fits", 5));
    m_Viewer->blinkDirectory(imagePath("night"));
    QTRY_COMPARE_WITH_TIMEOUT(tabCount(m_Viewer), 4, 10000);
    QCOMPARE(startFolder(viewerAction("file_open")), folderOf("night"));
    QCOMPARE(startFolder(viewerAction("blink")), folderOf("night"));

    // An image opened from a file manager (KStars as the application for FITS files) in a new viewer: that viewer's
    // dialogs start in the image's folder, not in the home folder
    const bool singleWindowOpened = Options::singleWindowOpenedFITS();
    const bool singleWindowCaptured = Options::singleWindowCapturedFITS();
    auto restoreOptions = qScopeGuard([singleWindowOpened, singleWindowCaptured]()
    {
        Options::setSingleWindowOpenedFITS(singleWindowOpened);
        Options::setSingleWindowCapturedFITS(singleWindowCaptured);
    });
    Options::setSingleWindowOpenedFITS(true);
    Options::setSingleWindowCapturedFITS(false);
    KStars *ks = KStars::Instance();
    const QList<QSharedPointer<FITSViewer>> before = ks->getFITSViewers();
    auto openedViewer = [ks, &before]()
    {
        for (const auto &viewer : ks->getFITSViewers())
            if (!before.contains(viewer))
                return viewer;
        return QSharedPointer<FITSViewer>();
    };
    ks->openFITS(QUrl::fromLocalFile(imagePath("sub/img_3.fits")));
    QTRY_COMPARE_WITH_TIMEOUT(tabCount(openedViewer()), 1, 10000);
    QSharedPointer<FITSViewer> opened = openedViewer();
    QCOMPARE(startFolder(opened->actionCollection()->action("file_open")), folderOf("sub"));
    opened->close();
    opened.clear();
    QTRY_VERIFY_WITH_TIMEOUT(openedViewer().isNull(), 5000);

    // A viewer without an image yet starts in the home folder (also with Qt's own dialog, which ignores a path that
    // isn't a file URL)
    QSharedPointer<FITSViewer> empty = ks->createFITSViewer(true);
    QVERIFY(empty);
    QCOMPARE(startFolder(empty->actionCollection()->action("file_open")), QFileInfo(QDir::homePath()).canonicalFilePath());
    empty->close();
    empty.clear();
    QTRY_VERIFY_WITH_TIMEOUT(openedViewer().isNull(), 5000);
}

void TestFITSViewer::testOpenedImagesShareOneViewer()
{
    KStars *ks = KStars::Instance();
    const bool singleWindowOpened = Options::singleWindowOpenedFITS();
    const bool singleWindowCaptured = Options::singleWindowCapturedFITS();
    QList<QSharedPointer<FITSViewer>> before = ks->getFITSViewers();
    auto newViewers = [ks, &before]()
    {
        QList<QSharedPointer<FITSViewer>> viewers;
        for (const auto &viewer : ks->getFITSViewers())
            if (!before.contains(viewer))
                viewers.append(viewer);
        return viewers;
    };
    auto closeNewViewers = [&newViewers]()
    {
        for (const auto &viewer : newViewers())
            viewer->close();
    };
    auto tabCount = [](const QSharedPointer<FITSViewer> &viewer)
    {
        return viewer ? viewer->tabs().size() : -1;
    };

    // "Single window open" (the default): images opened one after the other from a file manager (handed over by a
    // second launch of KStars) and a drop of two images all end up as tabs of one new viewer, which comes to the front
    Options::setSingleWindowOpenedFITS(true);
    ks->openRequestedFiles({QUrl::fromLocalFile(imagePath("img_1.fits"))});
    ks->openRequestedFiles({QUrl::fromLocalFile(imagePath("img_2.fits"))});
    ks->openFITS(QList<QUrl>
    {
        QUrl::fromLocalFile(imagePath("img_10.fits")), QUrl::fromLocalFile(imagePath("sub/img_3.fits"))
    });
    QTRY_COMPARE_WITH_TIMEOUT(newViewers().size(), 1, 5000);
    QSharedPointer<FITSViewer> opened = newViewers().first();
    QTRY_COMPARE_WITH_TIMEOUT(tabCount(opened), 4, 10000);
    QVERIFY(opened->isVisible());
    QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::focusWindow(), opened->windowHandle(), 5000);
    // The viewer that was open already is left alone
    QCOMPARE(m_Viewer->tabs().size(), 1);

    // A script that opens images over D-Bus adds them as tabs of that viewer, but doesn't take the focus each time
    ks->activateWindow();
    QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::focusWindow(), ks->windowHandle(), 5000);
    ks->openFITS(QUrl::fromLocalFile(imagePath("img_1.fits")));
    ks->openFITS(QUrl::fromLocalFile(imagePath("img_2.fits")));
    QTRY_COMPARE_WITH_TIMEOUT(tabCount(opened), 6, 10000);
    QCOMPARE(newViewers().size(), 1);
    // A late activation would come with the window system's next events
    QTest::qWait(500);
    QCOMPARE(QGuiApplication::focusWindow(), ks->windowHandle());
    closeNewViewers();
    QTRY_VERIFY_WITH_TIMEOUT(newViewers().isEmpty(), 5000);

    // With "Single window capture" as well, the captured images share that viewer: an image opened during an imaging
    // session goes into the window of the captures
    Options::setSingleWindowCapturedFITS(true);
    QSharedPointer<FITSViewer> captures = ks->createFITSViewer();
    QCOMPARE(newViewers().size(), 1);
    ks->openFITS(QUrl::fromLocalFile(imagePath("img_1.fits")));
    QTRY_COMPARE_WITH_TIMEOUT(tabCount(captures), 1, 10000);
    QCOMPARE(newViewers().size(), 1);
    closeNewViewers();
    captures.clear();
    QTRY_VERIFY_WITH_TIMEOUT(newViewers().isEmpty(), 5000);
    Options::setSingleWindowCapturedFITS(false);

    // Without "Single window open", each image gets a viewer of its own, as before
    Options::setSingleWindowOpenedFITS(false);
    ks->openFITS(QUrl::fromLocalFile(imagePath("img_1.fits")));
    ks->openFITS(QUrl::fromLocalFile(imagePath("img_2.fits")));
    QTRY_COMPARE_WITH_TIMEOUT(newViewers().size(), 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(tabCount(newViewers().value(0)) == 1 && tabCount(newViewers().value(1)) == 1, 10000);
    closeNewViewers();
    QTRY_VERIFY_WITH_TIMEOUT(newViewers().isEmpty(), 5000);

    Options::setSingleWindowOpenedFITS(singleWindowOpened);
    Options::setSingleWindowCapturedFITS(singleWindowCaptured);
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

    // The FITS Header and the Blink Files list (shown from the start) can be open at the same time, and close
    // separately
    QVERIFY(viewerAction("blink_files")->isChecked());
    viewerAction("fits_header")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(toolBoxOpen() && blinkFiles()->isVisible(), 5000);
    QVERIFY(fitsView->width() > 0);
    viewerAction("fits_header")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!toolBoxOpen(), 5000);
    QVERIFY(blinkFiles()->isVisible());
    viewerAction("blink_files")->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!blinkFiles()->isVisible(), 5000);
}

void TestFITSViewer::testOpenBlinkDirectory()
{
    QSharedPointer<FITSView> fitsView = view();
    QVERIFY(fitsView);
    // The arrow keys work without clicking the image first
    QCOMPARE(m_Viewer->focusWidget(), fitsView.get());

    QListWidget *list = blinkFiles();
    QVERIFY(list != nullptr);
    QStringList shown;
    for (int i = 0; i < list->count(); ++i)
        shown << list->item(i)->text();
    // Natural order, paths relative to the blink directory
    const QStringList expected = { "img_1.fits", "img_2.fits", "img_10.fits", "sub/img_3.fits" };
    QCOMPARE(shown, expected);
    QCOMPARE(list->currentRow(), 0);

    QVERIFY(viewerAction("next_blink")->isEnabled());
    QVERIFY(viewerAction("previous_blink")->isEnabled());
    QVERIFY(viewerAction(trashActionName())->isEnabled());

    // The list is a panel of its own, not a page of the tool box, shown when the folder is opened
    QAction *showList = viewerAction("blink_files");
    QVERIFY(showList->isEnabled());
    QVERIFY(showList->isCheckable());
    QVERIFY(showList->isChecked());
    QTRY_VERIFY_WITH_TIMEOUT(list->isVisible(), 5000);
    for (QWidget *w = list; w != nullptr; w = w->parentWidget())
        QVERIFY2(qobject_cast<QToolBox *>(w) == nullptr, "The Blink Files list is inside the tool box");
    // A side panel, not half of the window (the viewer is 1000 pixels wide)
    QWidget *panel = list->parentWidget();
    QTRY_VERIFY_WITH_TIMEOUT(panel->width() >= 150 && panel->width() <= 260, 5000);
    QVERIFY(fitsView->width() > 2 * panel->width());

    // File > Blink File List hides it, and shows it again
    showList->trigger();
    QVERIFY(!showList->isChecked());
    QTRY_VERIFY_WITH_TIMEOUT(!list->isVisible(), 5000);
    showList->trigger();
    QVERIFY(showList->isChecked());
    QTRY_VERIFY_WITH_TIMEOUT(list->isVisible() && list->width() > 0, 5000);
    // The current image stays selected
    QCOMPARE(list->currentRow(), 0);
}

void TestFITSViewer::testArrowKeysStep()
{
    QSharedPointer<FITSView> fitsView = view();
    QVERIFY(fitsView);
    QCOMPARE(fitsView->horizontalScrollBar()->maximum(), 0);

    const QStringList forward = { "2/4 img_2.fits", "3/4 img_10.fits", "4/4 img_3.fits", "1/4 img_1.fits" };
    for (const QString &title : forward)
    {
        QTest::keyClick(fitsView.get(), Qt::Key_Right);
        QVERIFY(waitForTitle(title));
    }
    QTest::keyClick(fitsView.get(), Qt::Key_Left);
    QVERIFY(waitForTitle("4/4 img_3.fits"));
    QCOMPARE(blinkFiles()->currentRow(), 3);

    // An arrow key with a modifier doesn't step
    QTest::keyClick(fitsView.get(), Qt::Key_Right, Qt::AltModifier);
    QTest::qWait(1000);
    QCOMPARE(currentTitle(), QString("4/4 img_3.fits"));

    // The old shortcuts still work next to the arrow keys
    QCOMPARE(viewerAction("next_blink")->shortcut(), QKeySequence(QKeySequence::SelectNextWord));
    QCOMPARE(viewerAction("previous_blink")->shortcut(), QKeySequence(QKeySequence::SelectPreviousWord));
    viewerAction("next_blink")->trigger();
    QVERIFY(waitForTitle("1/4 img_1.fits"));
    viewerAction("previous_blink")->trigger();
    QVERIFY(waitForTitle("4/4 img_3.fits"));

    // After stepping, the tab still reports to the viewer (the status bar used to stop updating)
    Q_EMIT blinkTab()->newStatus(QStringLiteral("blink-probe"), FITS_MESSAGE);
    QCOMPARE(m_Viewer->statusBar()->currentMessage(), QString("blink-probe"));
}

void TestFITSViewer::testArrowKeysScrollWhenZoomed()
{
    QSharedPointer<FITSView> fitsView = view();
    QVERIFY(fitsView);
    QScrollBar *bar = fitsView->horizontalScrollBar();

    for (int i = 0; i < 20 && bar->maximum() <= bar->minimum(); ++i)
    {
        blinkTab()->ZoomIn();
        QTest::qWait(100);
    }
    QTRY_VERIFY_WITH_TIMEOUT(bar->maximum() > bar->minimum(), 5000);

    // Zoomed in: Right scrolls the image and stays on it
    bar->setValue(bar->minimum());
    QTest::keyClick(fitsView.get(), Qt::Key_Right);
    QTRY_VERIFY_WITH_TIMEOUT(bar->value() > bar->minimum(), 2000);
    QTest::qWait(1000);
    QCOMPARE(currentTitle(), QString("1/4 img_1.fits"));
    QCOMPARE(blinkTab()->blinkUpto(), 0);

    // Zoomed to fit again: Right steps
    fitsView->ZoomToFit();
    QTRY_VERIFY_WITH_TIMEOUT(bar->maximum() <= bar->minimum(), 5000);
    QTest::keyClick(fitsView.get(), Qt::Key_Right);
    QVERIFY(waitForTitle("2/4 img_2.fits"));
}

void TestFITSViewer::testFileListSelects()
{
    QListWidget *list = blinkFiles();
    QVERIFY(list != nullptr);

    list->setCurrentRow(2);
    QVERIFY(waitForTitle("3/4 img_10.fits"));
    QCOMPARE(blinkTab()->blinkUpto(), 2);

    // Stepping moves the list along
    QTest::keyClick(view().get(), Qt::Key_Left);
    QVERIFY(waitForTitle("2/4 img_2.fits"));
    QCOMPARE(list->currentRow(), 1);
}

void TestFITSViewer::testDirectoryChanges()
{
    blinkFiles()->setCurrentRow(3);
    QVERIFY(waitForTitle("4/4 img_3.fits"));

    // Next on the last image looks for new images first (also where the directory watch doesn't work), so it shows
    // a new image instead of wrapping around. Wait past the rescan throttle, then step before the watch reacts.
    QTest::qWait(1200);
    QVERIFY(writeImage("sub/img_4.fits", 4));
    QTest::keyClick(view().get(), Qt::Key_Right);
    QVERIFY(waitForTitle("5/5 img_4.fits"));

    // A new image found by the directory watch: the shown image stays, its number changes
    QVERIFY(writeImage("img_11.fits", 11));
    QTRY_COMPARE_WITH_TIMEOUT(blinkTab()->blinkFilenames().size(), 6, 10000);
    QVERIFY(waitForTitle("6/6 img_4.fits"));
    QCOMPARE(blinkFiles()->count(), 6);
    QCOMPARE(blinkFiles()->currentRow(), 5);

    // A new image that may still be being written is added once it is a little older
    QVERIFY(writeImage("img_12.fits", 12, true));
    QTRY_COMPARE_WITH_TIMEOUT(blinkTab()->blinkFilenames().size(), 7, 15000);
    QVERIFY(waitForTitle("7/7 img_4.fits"));

    // The shown image is deleted outside KStars: the image that takes its place is shown
    QVERIFY(QFile::remove(imagePath("sub/img_4.fits")));
    QVERIFY(waitForTitle("6/6 img_3.fits"));
    QCOMPARE(blinkFiles()->count(), 6);
}

void TestFITSViewer::testMoveToTrashCancel()
{
    QTest::keyClick(view().get(), Qt::Key_Right);
    QVERIFY(waitForTitle("2/4 img_2.fits"));

    // The question is asked, and Cancel keeps the image
    QVERIFY(triggerRejectingDialogs(viewerAction(trashActionName())));
    QVERIFY(QFile::exists(imagePath("img_2.fits")));
    QTest::qWait(500);
    QCOMPARE(currentTitle(), QString("2/4 img_2.fits"));
    QCOMPARE(blinkTab()->blinkFilenames().size(), 4);
}

void TestFITSViewer::testMoveToTrash()
{
    KMessageBox::saveDontShowAgainContinue(TRASH_QUESTION);
    QCOMPARE(viewerAction(trashActionName())->shortcut(), QKeySequence(Qt::Key_Delete));
    QVERIFY(viewerAction(TRASH_NOW_ACTION) != nullptr);
    QCOMPARE(viewerAction(TRASH_NOW_ACTION)->shortcut(), QKeySequence(Qt::SHIFT | Qt::Key_Delete));
    // The keys and the Blink Files list only, not the menus
    QVERIFY(!inMenuBar(m_Viewer->menuBar(), viewerAction(trashActionName())));
    QVERIFY(!inMenuBar(m_Viewer->menuBar(), viewerAction(TRASH_NOW_ACTION)));

    QTest::keyClick(view().get(), Qt::Key_Right);
    QVERIFY(waitForTitle("2/4 img_2.fits"));
    const QString trashed = imagePath("img_2.fits");

    QVERIFY(!triggerRejectingDialogs(viewerAction(trashActionName())));
    QVERIFY(waitForTitle("2/3 img_10.fits"));
    QVERIFY(!QFile::exists(trashed));
    QVERIFY(trashedCopyExists("img_2.fits"));
    QCOMPARE(blinkFiles()->count(), 3);
    QCOMPARE(blinkFiles()->currentRow(), 1);

    // Gone from Recent Images too, which still has the first image
    bool recentListFound = false;
    for (QListWidget *list : blinkTab()->findChildren<QListWidget *>())
    {
        if (list == blinkFiles())
            continue;
        QVERIFY(list->findItems(trashed, Qt::MatchExactly).isEmpty());
        if (!list->findItems(imagePath("img_1.fits"), Qt::MatchExactly).isEmpty())
            recentListFound = true;
    }
    QVERIFY(recentListFound);

    // The last image of the list: the one before it is shown
    QTest::keyClick(view().get(), Qt::Key_Right);
    QVERIFY(waitForTitle("3/3 img_3.fits"));
    QVERIFY(!triggerRejectingDialogs(viewerAction(trashActionName())));
    QVERIFY(waitForTitle("2/2 img_10.fits"));
    QVERIFY(!QFile::exists(imagePath("sub/img_3.fits")));
}

void TestFITSViewer::testMoveToTrashKeys()
{
    // The keys work in the viewer window without a menu entry
    m_Viewer->activateWindow();
    QTRY_COMPARE_WITH_TIMEOUT(QApplication::activeWindow(), static_cast<QWidget *>(m_Viewer.get()), 5000);
    QSharedPointer<FITSView> fitsView = view();
    QTest::keyClick(fitsView.get(), Qt::Key_Right);
    QVERIFY(waitForTitle("2/4 img_2.fits"));

    // Delete asks: Cancel keeps the image
    QVERIFY(runRejectingDialogs([fitsView]()
    {
        QTest::keyClick(fitsView.get(), Qt::Key_Delete);
    }));
    QVERIFY(QFile::exists(imagePath("img_2.fits")));
    QCOMPARE(currentTitle(), QString("2/4 img_2.fits"));
    // The offscreen test platform doesn't give the activation back after a dialog, as a window manager does
    m_Viewer->activateWindow();
    QTRY_COMPARE_WITH_TIMEOUT(QApplication::activeWindow(), static_cast<QWidget *>(m_Viewer.get()), 5000);

    // Shift+Delete doesn't ask, although the question is on
    QVERIFY(!runRejectingDialogs([fitsView]()
    {
        QTest::keyClick(fitsView.get(), Qt::Key_Delete, Qt::ShiftModifier);
    }));
    QVERIFY(waitForTitle("2/3 img_10.fits"));
    QVERIFY(!QFile::exists(imagePath("img_2.fits")));
    QVERIFY(trashedCopyExists("img_2.fits"));

    // Also with the focus in the Blink Files list
    blinkFiles()->setFocus();
    QTRY_VERIFY_WITH_TIMEOUT(blinkFiles()->hasFocus(), 5000);
    QVERIFY(!runRejectingDialogs([this]()
    {
        QTest::keyClick(blinkFiles(), Qt::Key_Delete, Qt::ShiftModifier);
    }));
    QVERIFY(waitForTitle("2/2 img_3.fits"));
    QVERIFY(!QFile::exists(imagePath("img_10.fits")));
}

void TestFITSViewer::testBlinkFilesContextMenu()
{
    QListWidget *list = blinkFiles();
    QVERIFY(list != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(list->isVisible(), 5000);
    auto rightClick = [list](int row)
    {
        const QPoint pos = list->visualItemRect(list->item(row)).center();
        QContextMenuEvent event(QContextMenuEvent::Mouse, pos, list->viewport()->mapToGlobal(pos));
        QApplication::sendEvent(list->viewport(), &event);
    };
    QVERIFY(viewerAction(TRASH_NOW_ACTION) != nullptr);
    const QString trashText = KLocalizedString::removeAcceleratorMarker(viewerAction(trashActionName())->text());
    const QString trashNowText = KLocalizedString::removeAcceleratorMarker(viewerAction(TRASH_NOW_ACTION)->text());

    // Right-click on another entry: its image is shown, the menu offers both ways with their keys
    {
        PopupAnswerer answer(trashNowText);
        rightClick(2);
        QTRY_VERIFY_WITH_TIMEOUT(!answer.menuTexts.isEmpty(), 10000);
        const QStringList expected =
        {
            trashText + QLatin1Char('\t') + viewerAction(trashActionName())->shortcut().toString(QKeySequence::NativeText),
            trashNowText + QLatin1Char('\t') + viewerAction(TRASH_NOW_ACTION)->shortcut().toString(QKeySequence::NativeText)
        };
        QCOMPARE(answer.menuTexts, expected);
        // Without the question, although it is on
        QVERIFY(waitForTitle("3/3 img_3.fits"));
        QCOMPARE(answer.dialogs, 0);
        QVERIFY(!QFile::exists(imagePath("img_10.fits")));
        QVERIFY(trashedCopyExists("img_10.fits"));
    }

    // Move to Trash asks; Cancel keeps the image, which stays shown
    {
        PopupAnswerer answer(trashText);
        rightClick(0);
        QVERIFY(waitForTitle("1/3 img_1.fits"));
        QTRY_COMPARE_WITH_TIMEOUT(answer.dialogs, 1, 10000);
        QTest::qWait(300);
        QVERIFY(QFile::exists(imagePath("img_1.fits")));
        QCOMPARE(currentTitle(), QString("1/3 img_1.fits"));
    }

    // Escape closes the menu: nothing is removed
    {
        PopupAnswerer answer { QString() };
        rightClick(1);
        QTRY_VERIFY_WITH_TIMEOUT(!answer.menuTexts.isEmpty(), 10000);
        QTest::qWait(300);
        QVERIFY(waitForTitle("2/3 img_2.fits"));
        QCOMPARE(answer.dialogs, 0);
        QCOMPARE(blinkTab()->blinkFilenames().size(), 3);
    }
}

void TestFITSViewer::testMoveToTrashClosesTab()
{
    KMessageBox::saveDontShowAgainContinue(TRASH_QUESTION);

    const QStringList titles = { "1/3 img_2.fits", "1/2 img_10.fits", "1/1 img_3.fits" };
    for (const QString &title : titles)
    {
        QVERIFY(!triggerRejectingDialogs(viewerAction(trashActionName())));
        QVERIFY(waitForTitle(title));
    }
    QVERIFY(!triggerRejectingDialogs(viewerAction(trashActionName())));
    QTRY_VERIFY_WITH_TIMEOUT(m_Viewer->tabs().isEmpty(), 5000);
    QVERIFY(!viewerAction(trashActionName())->isEnabled());
    QVERIFY(!viewerAction("blink_files")->isEnabled());
    QVERIFY(!viewerAction("next_blink")->isEnabled());

    // A tab with a single image (not a blink tab) is closed as well
    QVERIFY(writeImage("single.fits", 20));
    m_Viewer->loadFile(QUrl::fromLocalFile(imagePath("single.fits")));
    QTRY_COMPARE_WITH_TIMEOUT(m_Viewer->tabs().size(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(viewerAction(trashActionName())->isEnabled(), 5000);
    QVERIFY(!viewerAction("blink_files")->isEnabled());
    QVERIFY(!triggerRejectingDialogs(viewerAction(trashActionName())));
    QTRY_VERIFY_WITH_TIMEOUT(m_Viewer->tabs().isEmpty(), 5000);
    QVERIFY(!QFile::exists(imagePath("single.fits")));
    QVERIFY(trashedCopyExists("single.fits"));
}

void TestFITSViewer::testEkosCapturesNotTrashable()
{
    // Capture hands its frames to the viewer as data with the file it saved, in a FITS_NORMAL tab (as
    // CameraProcess::updateFITSViewer() does). Trashing one would lose a frame of the session and change the frame
    // count the scheduler reads from disk: neither key nor action may do it.
    QVERIFY(writeImage("Light/capture_001.fits", 30));
    QVERIFY(writeImage("Light/capture_002.fits", 31));
    int tabUID = -1;
    for (const QString &capture :
            {
                QStringLiteral("Light/capture_001.fits"), QStringLiteral("Light/capture_002.fits")
            })
    {
        QSharedPointer<FITSData> data(new FITSData(FITS_NORMAL));
        QVERIFY(data->loadFromFile(imagePath(capture)).result());
        const QUrl url = QUrl::fromLocalFile(imagePath(capture));
        // The first frame gets a tab, the next one replaces it, as with "Single preview"
        if (tabUID < 0)
            QVERIFY(m_Viewer->loadData(data, url, &tabUID, FITS_NORMAL));
        else
            QVERIFY(m_Viewer->updateData(data, url, tabUID, &tabUID, FITS_NORMAL));
        QTRY_COMPARE_WITH_TIMEOUT(tabWidget()->currentIndex(), m_Viewer->tabs().size() - 1, 5000);
        QVERIFY(!viewerAction(trashActionName())->isEnabled());
        QVERIFY(!viewerAction(TRASH_NOW_ACTION)->isEnabled());

        m_Viewer->activateWindow();
        QTRY_COMPARE_WITH_TIMEOUT(QApplication::activeWindow(), static_cast<QWidget *>(m_Viewer.get()), 5000);
        QSharedPointer<FITSView> fitsView = view();
        QVERIFY(fitsView);
        QVERIFY(!runRejectingDialogs([fitsView]()
        {
            QTest::keyClick(fitsView.get(), Qt::Key_Delete, Qt::ShiftModifier);
            QTest::keyClick(fitsView.get(), Qt::Key_Delete);
        }));
        QVERIFY(QFile::exists(imagePath(capture)));
        QCOMPARE(m_Viewer->tabs().size(), 2);
    }
}

QTEST_KSTARS_MAIN(TestFITSViewer)

#endif // HAVE_INDI
