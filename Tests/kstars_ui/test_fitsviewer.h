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
class QTabWidget;

/**
 * @brief UI tests for the FITS Viewer: its file dialogs and the side panels.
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
        /** @brief FITS Header / Statistics close the tool box on a second click, another page switches it. */
        void testSidePanelsToggle();

    private:
        bool writeImage(const QString &relativePath, int seed, bool recent = false);
        QString imagePath(const QString &relativePath) const;
        QTabWidget *tabWidget() const;
        QPointer<FITSTab> blinkTab() const;
        QSharedPointer<FITSView> view() const;
        QString currentTitle() const;
        QAction *viewerAction(const QString &name) const;
        bool waitForTitle(const QString &title, int timeoutMs = 10000);

        QSharedPointer<FITSViewer> m_Viewer;
        std::unique_ptr<QTemporaryDir> m_Dir;
};

#endif // HAVE_INDI
