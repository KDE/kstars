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
#include <QSpinBox>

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
        replaceAutofocus();
        m_AFRequests++;
        m_AFFilters << m_FilterManager->getFilterLabels().value(m_FilterManager->getFilterPosition() - 1);
        if (m_CompleteAF && m_AFRequests <= m_CompleteAFLimit)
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
        replaceAutofocus();
        m_AFAborts++;
        QTimer::singleShot(100, this, [this]()
        {
            m_FilterManager->autoFocusComplete(Ekos::FOCUS_ABORTED, 0, 0, 0);
        });
    });

    connect(m_BFO, &Ekos::BuildFilterOffsets::offsetCalculated, this, [this]()
    {
        m_OffsetsCalculated++;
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
    m_AFRequests = m_AFAborts = m_RealAFStarts = m_OffsetsCalculated = 0;
    m_AFFilters.clear();
    m_CompleteAF = false;
    m_CompleteAFLimit = 0;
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

    for (const auto &filter : m_FilterManager->getFilterLabels())
        m_BFO->setNumAFRuns(filter, filter == "Red" ? 2 : filter == "Green" ? 2 : filter == "Blue" ? 1 : 0);

    QPushButton *runButton = findButton(i18n("Run"));
    KVERIFY_SUB(runButton != nullptr && runButton->isEnabled());
    // Both AF runs on Red and the first on Green complete, the second on Green keeps running
    m_CompleteAF = true;
    m_CompleteAFLimit = 3;
    replaceAutofocus();
    QTest::mouseClick(runButton, Qt::LeftButton);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_AFRequests == 4, 60000);
    KVERIFY_SUB(afResults("Red") == 2 && afResults("Green") == 1 && afResults("Blue") == 0);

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
    m_CompleteAFLimit = 1000;
    replaceAutofocus();
    QTest::mouseClick(resumeButton, Qt::LeftButton);
    KTRY_VERIFY_WITH_TIMEOUT_SUB(m_BFO->getAllSettings()["status"].toString() == i18n("Processing complete."), 60000);

    KVERIFY_SUB(m_BFO->getAllSettings()["inBuildOffsets"].toBool() == false);
    KVERIFY_SUB(resumeButton->isEnabled() == false);
    return true;
}

bool TestEkosBuildFilterOffsets::runsEditable(const QString &filter)
{
    auto view = m_BFO->buildOffsetsTableView;
    const int row = m_FilterManager->getFilterLabels().indexOf(filter);
    // Column 3 is "# Focus Runs". Open its editor like a double click does; the IntegerDelegate makes a spin box
    const QModelIndex index = view->model()->index(row, 3);
    view->edit(index);
    QSpinBox *editor = nullptr;
    for (auto spinBox : view->viewport()->findChildren<QSpinBox *>())
        if (spinBox->isVisible())
            editor = spinBox;
    if (editor == nullptr)
        return false;
    // Close the editor again and let the view delete it before the next check
    QTest::keyClick(editor, Qt::Key_Escape);
    QTest::qWait(100);
    return true;
}

QVariantMap TestEkosBuildFilterOffsets::filterData(const QString &filter)
{
    for (const auto &data : m_BFO->getAllSettings()["filters"].toList())
        if (data.toMap()["filter"].toString() == filter)
            return data.toMap();
    return QVariantMap();
}

int TestEkosBuildFilterOffsets::afResults(const QString &filter)
{
    int results = 0;
    for (const auto &afRun : filterData(filter)["afRuns"].toList())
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

        // The results so far are untouched: Red is complete, Green has its first run and its offset from that
        KVERIFY_SUB(afResults("Red") == 2 && afResults("Green") == 1 && afResults("Blue") == 0);
        KVERIFY_SUB(filterData("Red")["save"].toInt() == 1 && filterData("Green")["save"].toInt() == 1);
        // Blue was never measured, so it must not get an offset or be marked for saving, and Stop must not
        // report any offset to EkosLive (one offset per completed AF run so far)
        KVERIFY2_SUB(filterData("Blue")["newOffset"].toInt() == 0 && filterData("Blue")["save"].toInt() == 0,
                     QString("Blue has offset %1, save %2 without an AF run").arg(filterData("Blue")["newOffset"].toInt())
                     .arg(filterData("Blue")["save"].toInt()).toStdString().c_str());
        KVERIFY2_SUB(m_OffsetsCalculated == 3, QString("%1 offsets calculated").arg(m_OffsetsCalculated)
                     .toStdString().c_str());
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
        // Without the fix BFO takes the filter manager's ready signal as its own and moves on to Blue.
        // Give it time to do so; there is no event to wait for when it correctly does nothing.
        QTest::qWait(3000);
        KVERIFY2_SUB(m_AFRequests == 4, QString("BFO requested %1 AF runs after Stop").arg(m_AFRequests - 4)
                     .toStdString().c_str());
        KVERIFY2_SUB(m_FilterManager->getFilterPosition() == m_FilterManager->getFilterLabels().indexOf("Blue") + 1,
                     "BFO changed the filter after Stop");
        return true;
    }));
}

void TestEkosBuildFilterOffsets::testResumeAfterFilterChange()
{
    QVERIFY(runInDialog([this]()
    {
        KVERIFY_SUB(startAndStopDuringAutofocus());
        KVERIFY2_SUB(m_BFO->isVisible(), "Stop closed the Build Filter Offsets dialog");

        // Someone else changes the filter while BFO is stopped
        KVERIFY_SUB(changeFilter("Blue"));
        KVERIFY_SUB(resumeAndComplete());
        // BFO changes back to Green before redoing the aborted AF run, then does Blue
        KVERIFY2_SUB(m_AFFilters == QStringList({"Red", "Red", "Green", "Green", "Green", "Blue"}),
                     m_AFFilters.join(", ").toStdString().c_str());
        KVERIFY_SUB(afResults("Red") == 2 && afResults("Green") == 2 && afResults("Blue") == 1);
        KVERIFY_SUB(filterData("Blue")["save"].toInt() == 1);
        return true;
    }));
}

void TestEkosBuildFilterOffsets::testReopenAfterRunOnFirstFilterOnly()
{
    // First filter (Red, the reference) only, then save and close like the user does
    QVERIFY(runInDialog([this]()
    {
        KTRY_VERIFY_WITH_TIMEOUT_SUB(m_BFO->isVisible(), 5000);
        for (const auto &filter : m_FilterManager->getFilterLabels())
            m_BFO->setNumAFRuns(filter, filter == "Red" ? 1 : 0);
        m_CompleteAF = true;
        m_CompleteAFLimit = 1000;
        replaceAutofocus();
        QTest::mouseClick(findButton(i18n("Run")), Qt::LeftButton);
        KTRY_VERIFY_WITH_TIMEOUT_SUB(m_BFO->getAllSettings()["status"].toString() == i18n("Processing complete."), 30000);
        KVERIFY_SUB(afResults("Red") == 1);
        QTest::mouseClick(m_BFO->buildOffsetsButtonBox->button(QDialogButtonBox::Save), Qt::LeftButton);
        KTRY_VERIFY_WITH_TIMEOUT_SUB(!m_BFO->isVisible(), 5000);
        return true;
    }));

    // Reopen: the other filters can be measured now, with one of them as the reference
    QVERIFY(runInDialog([this]()
    {
        KTRY_VERIFY_WITH_TIMEOUT_SUB(m_BFO->isVisible(), 5000);
        KVERIFY2_SUB(runsEditable("Red"), "Number of AF runs of Red not editable after reopening");
        KVERIFY2_SUB(runsEditable("Green"), "Number of AF runs of Green not editable after reopening");

        // Double click on Green in the filter column makes it the reference filter
        auto view = m_BFO->buildOffsetsTableView;
        const QModelIndex green = view->model()->index(m_FilterManager->getFilterLabels().indexOf("Green"), 0);
        // The view only reports a double click on the cell that was pressed before
        QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, view->visualRect(green).center());
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, view->visualRect(green).center());
        KVERIFY_SUB(m_BFO->getAllSettings()["refFilter"].toString() == "Green");

        for (const auto &filter : m_FilterManager->getFilterLabels())
            m_BFO->setNumAFRuns(filter, filter == "Green" ? 1 : 0);
        m_AFFilters.clear();
        replaceAutofocus();
        QTest::mouseClick(findButton(i18n("Run")), Qt::LeftButton);
        KTRY_VERIFY_WITH_TIMEOUT_SUB(m_BFO->getAllSettings()["status"].toString() == i18n("Processing complete."), 30000);
        KVERIFY2_SUB(m_AFFilters == QStringList({"Green"}), m_AFFilters.join(", ").toStdString().c_str());
        return true;
    }));
}

QTEST_KSTARS_MAIN(TestEkosBuildFilterOffsets)

#endif // HAVE_INDI
