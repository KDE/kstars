/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "tools/imagingplanner.h"

#include <QFrame>
#include <QMouseEvent>
#include <QPushButton>
#include <QTest>

#include <memory>

/**
 * @brief Tests the event filter of the Imaging Planner on its help button.
 *
 * The filter treated every event as a mouse event and read its button before it checked its type. For an event
 * that is not a mouse event, that read goes past the end of the event. AddressSanitizer reports it when KStars
 * starts (heap-use-after-free or heap-buffer-overflow, depending on what lies beyond the event); a build without
 * AddressSanitizer reads leftover memory and goes on, because the type check then fails anyway. So the
 * non-mouse-event rows fail only under AddressSanitizer.
 */
class TestImagingPlanner : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testNonMouseEventOnHelpButton_data();
        void testNonMouseEventOnHelpButton();
        void testHiddenShortcutShowsDevelopmentButtons();
};

void TestImagingPlanner::initTestCase()
{
    KTEST_BEGIN();
}

void TestImagingPlanner::cleanupTestCase()
{
    KTEST_END();
}

void TestImagingPlanner::testNonMouseEventOnHelpButton_data()
{
    QTest::addColumn<int>("type");

    QTest::newRow("Enter") << int(QEvent::Enter);
    QTest::newRow("Leave") << int(QEvent::Leave);
    QTest::newRow("FontChange") << int(QEvent::FontChange);
}

void TestImagingPlanner::testNonMouseEventOnHelpButton()
{
    QFETCH(int, type);

    // The planner is not shown, so it does not start loading its catalog
    ImagingPlanner planner;
    auto *help = planner.findChild<QPushButton *>(QStringLiteral("helpButton"));
    QVERIFY(help != nullptr);
    auto *devel = planner.findChild<QFrame *>(QStringLiteral("DevelFrame"));
    QVERIFY(devel != nullptr);
    QVERIFY(devel->isHidden());

    // On the heap, so that AddressSanitizer sees a read past its end
    auto event = std::make_unique<QEvent>(static_cast<QEvent::Type>(type));
    QVERIFY(!planner.eventFilter(help, event.get()));

    // Only a mouse button release with the hidden shortcut shows the development buttons
    QVERIFY(devel->isHidden());
}

void TestImagingPlanner::testHiddenShortcutShowsDevelopmentButtons()
{
    ImagingPlanner planner;
    auto *help = planner.findChild<QPushButton *>(QStringLiteral("helpButton"));
    QVERIFY(help != nullptr);
    auto *devel = planner.findChild<QFrame *>(QStringLiteral("DevelFrame"));
    QVERIFY(devel != nullptr);
    QVERIFY(devel->isHidden());

    // A left button release on the help button with Shift, Control and Alt held
    const QPointF position(help->width() / 2.0, help->height() / 2.0);
    QMouseEvent release(QEvent::MouseButtonRelease, position, help->mapToGlobal(position), Qt::LeftButton,
                        Qt::NoButton, Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier);
    QVERIFY(!planner.eventFilter(help, &release));

    QVERIFY(!devel->isHidden());
}

QTEST_MAIN(TestImagingPlanner)

#include "testimagingplanner.moc"
