/*
    KStars UI tests for the FITS Viewer
    SPDX-FileCopyrightText: 2026 Andreas R. <temp@ruthner.net>
    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "config-kstars.h"

#if defined(HAVE_INDI)

#include <QObject>
#include <QPointer>
#include <QSharedPointer>
#include <QTemporaryDir>
#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtTest/QTest>
#else
#include <QTest>
#endif

#include <memory>

class FITSTab;
class FITSView;
class FITSViewer;
class QListWidget;
class QTabWidget;

/**
 * @brief UI tests for the FITS Viewer: its file dialogs, the side panels, and File > Open/Blink Directory (stepping
 * with the arrow keys, the Blink Files list, images added or removed while the tab is open, Move to Trash).
 *
 * No INDI devices are used. Each test starts with a blink tab of small FITS files written below the test HOME.
 */
class TestFITSViewer : public QObject
{
        Q_OBJECT

    public:
        explicit TestFITSViewer(QObject *parent = nullptr);

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();
        void init();
        void cleanup();

        /** @brief The file dialogs belong to the viewer window; a cancelled new viewer doesn't stay open. */
        void testFileDialogsBelongToViewer();
        /** @brief Open Image and Blink Directory start in the folder of the last image shown or folder blinked. */
        void testDialogsStartInImageFolder();
        /** @brief With "Single window open", opened images (file manager, D-Bus, a drop) go into one viewer as tabs. */
        void testOpenedImagesShareOneViewer();
        /** @brief FITS Header / Statistics close the tool box on a second click; the Blink Files panel is separate. */
        void testSidePanelsToggle();
        /** @brief The blink tab opens on the first image, with the view focused and the Blink Files list filled. */
        void testOpenBlinkDirectory();
        /** @brief Plain Left/Right step and wrap around; the old shortcuts still work; the tab stays connected. */
        void testArrowKeysStep();
        /** @brief Zoomed in, the arrow keys scroll the image; zoomed to fit, they step again. */
        void testArrowKeysScrollWhenZoomed();
        /** @brief Picking a file in the Blink Files list shows it. */
        void testFileListSelects();
        /** @brief Images added or removed while the tab is open; Next on the last image shows a new one. */
        void testDirectoryChanges();
        /** @brief Cancelling the question keeps the image. */
        void testMoveToTrashCancel();
        /** @brief Move to Trash removes the image and shows the next one; it is not in the menus. */
        void testMoveToTrash();
        /** @brief Delete asks, Shift+Delete doesn't; both work without a menu entry, also from the file list. */
        void testMoveToTrashKeys();
        /** @brief Right-click on a Blink Files entry shows its image and offers both ways to trash it. */
        void testBlinkFilesContextMenu();
        /** @brief Trashing the last image closes the blink tab; a plain image tab closes as well. */
        void testMoveToTrashClosesTab();
        /** @brief Frames Ekos hands over (captures, also with their saved file) can't be moved to the trash. */
        void testEkosCapturesNotTrashable();

    private:
        bool writeImage(const QString &relativePath, int seed, bool recent = false);
        QString imagePath(const QString &relativePath) const;
        QTabWidget *tabWidget() const;
        QPointer<FITSTab> blinkTab() const;
        QSharedPointer<FITSView> view() const;
        QListWidget *blinkFiles() const;
        QString currentTitle() const;
        QAction *viewerAction(const QString &name) const;
        bool waitForTitle(const QString &title, int timeoutMs = 10000);
        bool trashedCopyExists(const QString &fileName) const;

        QSharedPointer<FITSViewer> m_Viewer;
        std::unique_ptr<QTemporaryDir> m_Dir;
};

#endif // HAVE_INDI
