/*  KStars UI tests
    SPDX-FileCopyrightText: 2026 Helena Schmidt <kt-stars@ktrask.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "test_ekos_buildfilteroffsets.h"

#if defined(HAVE_INDI)

#include "kstars_ui_tests.h"
#include "test_ekos.h"
#include "test_ekos_helper.h"
#include "test_ekos_simulator.h"
#include "ekos/auxiliary/buildfilteroffsets.h"
#include "ekos/auxiliary/filtermanager.h"
#include "ekos/focus/focus.h"
#include "ekos/focus/focusmodule.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QLabel>
#include <QSignalSpy>

TestEkosBuildFilterOffsets::TestEkosBuildFilterOffsets(QObject *parent) : QObject(parent)
{
}

void TestEkosBuildFilterOffsets::initTestCase()
{
    KVERIFY_EKOS_IS_HIDDEN();
    KTRY_OPEN_EKOS();
    KVERIFY_EKOS_IS_OPENED();
    KTRY_EKOS_START_SIMULATORS();

    m_Helper = new TestEkosHelper();
    m_Helper->init();
    m_Helper->m_FocuserDevice = "Focuser Simulator";
    m_Helper->prepareOpticalTrains();

    QTRY_VERIFY_WITH_TIMEOUT(Ekos::Manager::Instance()->focusModule() != nullptr, 5000);
    QSharedPointer<Ekos::Focus> focuser = Ekos::Manager::Instance()->focusModule()->mainFocuser();
    QVERIFY(focuser != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(focuser->filterManager() != nullptr, 10000);
    m_FilterManager = focuser->filterManager();
    QTRY_VERIFY_WITH_TIMEOUT(m_FilterManager->getFilterLabels().contains("Green"), 10000);
    m_BFO = m_FilterManager->getBuildFilterOffsets();
    QVERIFY(m_BFO != nullptr);

    // Replace autofocus by a stand-in: count the AF requests and answer an abort like Focus does
    replaceAutofocus();
    connect(focuser.get(), &Ekos::Focus::autofocusStarting, this, [this]()
    {
        m_RealAFStarts++;
    });
    connect(m_FilterManager.get(), &Ekos::FilterManager::runAutoFocus, this, [this]()
    {
        m_AFRequests++;
        m_AFFilters << m_FilterManager->getFilterLabels().value(m_FilterManager->getFilterPosition() - 1);
        if (m_CompleteAF)
        {
            const int position = 50000 + 100 * m_AFRequests;
            QTimer::singleShot(200, this, [this, position]()
            {
                m_FilterManager->autoFocusComplete(Ekos::FOCUS_COMPLETE, position, 10.0, 45.0);
            });
        }
    });
    connect(m_FilterManager.get(), &Ekos::FilterManager::abortAutoFocus, this, [this]()
    {
        m_AFAborts++;
        QTimer::singleShot(100, this, [this]()
        {
            m_FilterManager->autoFocusComplete(Ekos::FOCUS_ABORTED, 0, 0, 0);
        });
    });

    m_DialogWatchdog.setInterval(1000);
    connect(&m_DialogWatchdog, &QTimer::timeout, this, [this]()
    {
        auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (dialog == nullptr || dialog == m_BFO)
            return;
        QStringList texts;
        for (auto label : dialog->findChildren<QLabel *>())
            if (!label->text().isEmpty())
                texts << label->text();
        m_UnexpectedDialogs << texts.join(' ');
        dialog->reject();
    });
    m_DialogWatchdog.start();
}

void TestEkosBuildFilterOffsets::replaceAutofocus()
{
    QSharedPointer<Ekos::Focus> focuser = Ekos::Manager::Instance()->focusModule()->mainFocuser();
    disconnect(m_FilterManager.get(), &Ekos::FilterManager::runAutoFocus, focuser.get(), &Ekos::Focus::runAutoFocus);
    disconnect(m_FilterManager.get(), &Ekos::FilterManager::abortAutoFocus, focuser.get(), &Ekos::Focus::abort);
}

void TestEkosBuildFilterOffsets::cleanupTestCase()
{
    m_DialogWatchdog.stop();
    KTRY_EKOS_STOP_SIMULATORS();
    KTRY_CLOSE_EKOS();
    KVERIFY_EKOS_IS_HIDDEN();
}

void TestEkosBuildFilterOffsets::init()
{
    // Start on Red, the first filter BFO uses. Changing to it then signals ready right away, which is also
    // what happens when resuming without a filter change in between.
    replaceAutofocus();
    QVERIFY(changeFilter("Red"));
    m_AFRequests = m_AFAborts = m_RealAFStarts = 0;
    m_AFFilters.clear();
    m_CompleteAF = false;
    m_UnexpectedDialogs.clear();
}

void TestEkosBuildFilterOffsets::cleanup()
{
    if (m_BFO != nullptr && m_BFO->isVisible())
        m_BFO->done(QDialog::Rejected);
    QVERIFY2(m_UnexpectedDialogs.isEmpty(), QString("Unexpected dialogs: %1").arg(m_UnexpectedDialogs.join(" | "))
             .toStdString().c_str());
    QVERIFY2(m_RealAFStarts == 0, "The real autofocus ran, the stand-in was not in place");
}

QPushButton *TestEkosBuildFilterOffsets::findButton(const QString &text) const
{
    for (auto button : m_BFO->buildOffsetsButtonBox->buttons())
    {
        auto pushButton = qobject_cast<QPushButton *>(button);
        if (pushButton != nullptr && pushButton->text().remove('&') == text)
            return pushButton;
    }
    return nullptr;
}

bool TestEkosBuildFilterOffsets::runInDialog(const std::function<bool()> &scenario)
{
    bool passed = false, finished = false;
    QTimer::singleShot(0, this, [&]()
    {
        passed = scenario();
        finished = true;
        // Never leave the modal dialog open, otherwise buildFilterOffsets() does not return
        if (m_BFO->isVisible())
            m_BFO->done(QDialog::Rejected);
    });
    // Same as the "Build Offsets" button in the filter settings: modal, returns when the dialog is closed
    m_FilterManager->buildFilterOffsets();
    KVERIFY_SUB(finished);
    return passed;
}

bool TestEkosBuildFilterOffsets::startAndStopDuringAutofocus()
{
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_BFO->isVisible(), 5000);

    // One AF run on Red and Green only, so tasks are still queued when Stop is pressed
    for (const auto &filter : m_FilterManager->getFilterLabels())
        m_BFO->setNumAFRuns(filter, (filter == "Red" || filter == "Green") ? 1 : 0);

    QPushButton *runButton = findButton(i18n("Run"));
    KVERIFY_SUB(runButton != nullptr && runButton->isEnabled());
    replaceAutofocus();
    QTest::mouseClick(runButton, Qt::LeftButton);

    // BFO changes to Red, then requests the first AF run
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_AFRequests == 1, 30000);

    QPushButton *stopButton = findButton(i18n("Stop"));
    KVERIFY_SUB(stopButton != nullptr && stopButton->isEnabled());
    QTest::mouseClick(stopButton, Qt::LeftButton);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_AFAborts == 1, 5000);

    // Wait until BFO has handled the aborted AF run, either by ending processing or by closing the dialog
    KTRY_VERIFY_WITH_TIMEOUT_SUB(!m_BFO->getAllSettings()["inBuildOffsets"].toBool() || !m_BFO->isVisible(), 5000);
    return true;
}

bool TestEkosBuildFilterOffsets::resumeAndComplete()
{
    QPushButton *resumeButton = findButton(i18n("Resume"));
    KVERIFY_SUB(resumeButton != nullptr && resumeButton->isEnabled());

    m_CompleteAF = true;
    replaceAutofocus();
    QTest::mouseClick(resumeButton, Qt::LeftButton);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_BFO->getAllSettings()["status"].toString() == i18n("Processing complete."), 60000);

    KVERIFY_SUB(m_BFO->getAllSettings()["inBuildOffsets"].toBool() == false);
    KVERIFY_SUB(resumeButton->isEnabled() == false);
    return true;
}

int TestEkosBuildFilterOffsets::afResults(const QString &filter)
{
    int results = 0;
    for (const auto &filterData : m_BFO->getAllSettings()["filters"].toList())
        if (filterData.toMap()["filter"].toString() == filter)
            for (const auto &afRun : filterData.toMap()["afRuns"].toList())
                if (afRun.toInt() > 0)
                    results++;
    return results;
}

bool TestEkosBuildFilterOffsets::changeFilter(const QString &filter)
{
    const int pos = m_FilterManager->getFilterLabels().indexOf(filter) + 1;
    KVERIFY2_SUB(pos > 0, QString("Filter %1 not found").arg(filter).toStdString().c_str());
    if (m_FilterManager->getFilterPosition() == pos)
        return true;

    QSignalSpy readySpy(m_FilterManager.get(), &Ekos::FilterManager::ready);
    KVERIFY_SUB(m_FilterManager->setFilterPosition(pos, Ekos::FilterManager::CHANGE_POLICY));
    KTRY_VERIFY_WITH_TIMEOUT_SUB(readySpy.count() > 0, 30000);
    return true;
}

void TestEkosBuildFilterOffsets::testStopKeepsDialogOpen()
{
    QVERIFY(runInDialog([this]()
    {
        KVERIFY_SUB(startAndStopDuringAutofocus());

        KVERIFY2_SUB(m_BFO->isVisible(), "Stop closed the Build Filter Offsets dialog");
        const QVariantMap settings = m_BFO->getAllSettings();
        KVERIFY_SUB(settings["inBuildOffsets"].toBool() == false);
        KVERIFY_SUB(settings["status"].toString() == i18n("Processing stopped."));
        // The results so far can be saved or discarded, or processing resumed
        KVERIFY_SUB(m_BFO->buildOffsetsButtonBox->button(QDialogButtonBox::Save)->isEnabled());
        KVERIFY_SUB(m_BFO->buildOffsetsButtonBox->button(QDialogButtonBox::Close)->isEnabled());
        KVERIFY_SUB(findButton(i18n("Resume")) != nullptr && findButton(i18n("Resume"))->isEnabled());
        return true;
    }));
}

void TestEkosBuildFilterOffsets::testStopIgnoresLaterFilterChange()
{
    QVERIFY(runInDialog([this]()
    {
        KVERIFY_SUB(startAndStopDuringAutofocus());

        // A capture sequence starting with a filter change must not resume BFO, whether the dialog is open or not
        KVERIFY_SUB(changeFilter("Blue"));
        // Without the fix BFO takes the filter manager's ready signal as its own and moves on to Green.
        // Give it time to do so; there is no event to wait for when it correctly does nothing.
        QTest::qWait(10000);
        KVERIFY2_SUB(m_AFRequests == 1, QString("BFO requested %1 AF runs after Stop").arg(m_AFRequests - 1)
                     .toStdString().c_str());
        KVERIFY_SUB(m_FilterManager->getFilterPosition() == m_FilterManager->getFilterLabels().indexOf("Blue") + 1);
        return true;
    }));
}

void TestEkosBuildFilterOffsets::testResumeAfterFilterChange()
{
    QVERIFY(runInDialog([this]()
    {
        KVERIFY_SUB(startAndStopDuringAutofocus());
        KVERIFY2_SUB(m_BFO->isVisible(), "Stop closed the Build Filter Offsets dialog");
        KVERIFY_SUB(afResults("Red") == 0);

        // Someone else changes the filter while BFO is stopped
        KVERIFY_SUB(changeFilter("Blue"));
        KVERIFY_SUB(resumeAndComplete());
        // BFO changes back to Red before redoing the aborted AF run
        KVERIFY2_SUB(m_AFFilters == QStringList({"Red", "Red", "Green"}), m_AFFilters.join(", ").toStdString().c_str());
        KVERIFY_SUB(afResults("Red") == 1 && afResults("Green") == 1);
        return true;
    }));
}

QTEST_KSTARS_MAIN(TestEkosBuildFilterOffsets)

#endif // HAVE_INDI
