/*  KStars UI tests
    SPDX-FileCopyrightText: 2026 Helena Schmidt <kt-stars@ktrask.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#ifndef TESTEKOSBUILDFILTEROFFSETS_H
#define TESTEKOSBUILDFILTEROFFSETS_H

#include "config-kstars.h"

#if defined(HAVE_INDI)

#include <QObject>
#include <QPushButton>
#include <QSharedPointer>
#include <QStringList>
#include <QTimer>

#include <functional>

#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QtTest/QTest>
#else
#include <QTest>
#endif

class TestEkosHelper;

namespace Ekos
{
class FilterManager;
class BuildFilterOffsets;
}

/**
 * @brief UI tests for stopping the Build Filter Offsets (BFO) utility.
 *
 * The tests use the INDI simulators for the filter wheel. Autofocus is replaced by a stand-in that only counts
 * the AF requests and answers an abort, so that the tests do not depend on stars in the simulated image.
 */
class TestEkosBuildFilterOffsets : public QObject
{
        Q_OBJECT

    public:
        explicit TestEkosBuildFilterOffsets(QObject *parent = nullptr);

    private:
        TestEkosHelper *m_Helper { nullptr };
        QSharedPointer<Ekos::FilterManager> m_FilterManager;
        Ekos::BuildFilterOffsets *m_BFO { nullptr };
        // AF runs requested and aborted through the filter manager
        int m_AFRequests { 0 };
        int m_AFAborts { 0 };
        // AF runs the real Focus module started, should stay 0 with the stand-in
        int m_RealAFStarts { 0 };
        // Filter in the wheel at each AF request
        QStringList m_AFFilters;
        // Let the stand-in complete AF runs successfully instead of leaving them running until aborted
        bool m_CompleteAF { false };
        // ... but only this many of them, later ones stay running until aborted
        int m_CompleteAFLimit { 0 };
        // Offsets BFO has calculated (and sent to EkosLive)
        int m_OffsetsCalculated { 0 };
        // Closes message boxes nobody expects, so that a broken BFO cannot block the test
        QTimer m_DialogWatchdog;
        QStringList m_UnexpectedDialogs;

        /**
         * @brief Disconnect the real Focus module from the filter manager's AF requests.
         * Focus reconnects whenever it refreshes its filter wheel, so the stand-in does this again on every request.
         */
        void replaceAutofocus();

        /**
         * @brief Open the BFO dialog like the user does (modal) and run the scenario inside it.
         * The dialog is closed afterwards if the scenario left it open.
         */
        bool runInDialog(const std::function<bool()> &scenario);
        /**
         * @brief Start BFO with 2 AF runs on Red (the reference filter) and Green and 1 on Blue, let the first three
         * complete and press Stop during the second AF run on Green. So Red is done, Green is half done and Blue
         * has not been reached. Blue has fewer runs than the table has columns, which matters for Stop.
         */
        bool startAndStopDuringAutofocus();
        /** @brief Change the filter like Capture does and wait for the filter manager to signal ready. */
        bool changeFilter(const QString &filter);
        /** @brief Find a button of the BFO dialog by its (translated) text. */
        QPushButton *findButton(const QString &text) const;
        /** @brief Press Resume and wait until BFO has completed the remaining AF runs. */
        bool resumeAndComplete();
        /** @brief Whether the user can edit the number of AF runs of the filter in the table. */
        bool runsEditable(const QString &filter);
        /** @brief The filter's row of the BFO table, as BFO reports it to EkosLive. */
        QVariantMap filterData(const QString &filter);
        /** @brief Number of AF results BFO has recorded in the table for the filter. */
        int afResults(const QString &filter);

    private Q_SLOTS:
        void initTestCase();
        void cleanupTestCase();

        void init();
        void cleanup();

        /**
         * @brief Stop during an AF run ends processing but keeps the dialog open with the results so far.
         * Filters BFO has not reached get no offset and are not marked for saving.
         */
        void testStopKeepsDialogOpen();
        /** @brief After Stop, a filter change (e.g. Capture starting a sequence) must not resume BFO. */
        void testStopIgnoresLaterFilterChange();
        /**
         * @brief Resume redoes the aborted AF run and completes the remaining ones.
         * The filter was changed meanwhile, so BFO has to change back to the filter of the aborted AF run first.
         */
        void testResumeAfterFilterChange();
        /**
         * @brief After a run on the first filter only, saved and closed, BFO reopened offers all filters again:
         * the number of AF runs of the other filters is editable and another filter can be the reference.
         */
        void testReopenAfterRunOnFirstFilterOnly();
};

#endif // HAVE_INDI
#endif // TESTEKOSBUILDFILTEROFFSETS_H
