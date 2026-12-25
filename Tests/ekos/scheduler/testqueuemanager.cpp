/*
    SPDX-FileCopyrightText: 2026 KStars Team

    SPDX-License-Identifier: GPL-2.0-or-later
*/
/*
 * Unit tests for the programmatic tasks of the QueueManager (park, unpark, delay) that the scheduler adds
 * on its own, in particular in a session in which no collection file or queue UI loaded the task templates.
 */
#include "ekos/scheduler/taskqueue/queue/queuemanager.h"
#include "ekos/scheduler/taskqueue/queue/queueitem.h"
#include "ekos/scheduler/taskqueue/task.h"
#include "ekos/scheduler/taskqueue/tasktemplate.h"
#include "ekos/scheduler/taskqueue/templatemanager.h"
#include "ekos/scheduler/taskqueue/actions/setaction.h"
#include "auxiliary/kspaths.h"
#include "../../testhelpers.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QTest>

class TestQueueManager : public QObject
{
        Q_OBJECT
    private Q_SLOTS:
        void testCollectionStructure();
        void testCollectionIntegrity_data();
        void testCollectionIntegrity();
        void testQueueFileIntegrity_data();
        void testQueueFileIntegrity();
        void initTestCase();
        void cleanupTestCase();
        void init();
        void cleanup();

        // A fresh session that never loaded the templates still creates the scheduler's tasks
        void testAddTaskWithoutLoadedTemplates_data();
        void testAddTaskWithoutLoadedTemplates();
        // Templates that are already loaded are used as they are, not loaded again
        void testAddTaskKeepsLoadedTemplates();
};

void TestQueueManager::initTestCase()
{
    KTEST_BEGIN();

    // The system templates must come from the source tree, not from an (old or empty) installed copy
    const QString located = KSPaths::locate(QStandardPaths::AppDataLocation, "taskqueue/templates/system",
                                            QStandardPaths::LocateDirectory);
    const QString expected = QDir(KTest::kstarsDataDir()).filePath("taskqueue/templates/system");
    QVERIFY2(!located.isEmpty(), "System template directory not found");
    QVERIFY2(QFileInfo(located).canonicalFilePath() == QFileInfo(expected).canonicalFilePath(),
             qPrintable(QString("System templates found in '%1', expected '%2'").arg(located, expected)));
}

void TestQueueManager::cleanupTestCase()
{
    Ekos::TemplateManager::release();
    KTEST_END();
}

void TestQueueManager::init()
{
    // A new, never initialized template manager is what a session without a collection run has
    Ekos::TemplateManager::release();
}

void TestQueueManager::cleanup()
{
    Ekos::TemplateManager::release();
}

void TestQueueManager::testAddTaskWithoutLoadedTemplates_data()
{
    QTest::addColumn<QString>("templateId");
    QTest::addColumn<QString>("parameter");
    QTest::addColumn<int>("value");
    QTest::addColumn<int>("firstActionType");
    QTest::addColumn<QString>("element");

    QTest::newRow("unpark") << "mount_unpark" << "wait_timeout" << 60
                            << static_cast<int>(Ekos::TaskAction::SET) << "UNPARK";
    QTest::newRow("park") << "mount_park" << "wait_timeout" << 60
                          << static_cast<int>(Ekos::TaskAction::SET) << "PARK";
    QTest::newRow("delay") << "delay" << "delay_seconds" << 5
                           << static_cast<int>(Ekos::TaskAction::DELAY) << "";
}

void TestQueueManager::testAddTaskWithoutLoadedTemplates()
{
    QFETCH(QString, templateId);
    QFETCH(QString, parameter);
    QFETCH(int, value);
    QFETCH(int, firstActionType);
    QFETCH(QString, element);

    Ekos::TemplateManager *manager = Ekos::TemplateManager::Instance();
    QVERIFY2(manager->allTemplates().isEmpty(), "The template manager must start without loaded templates");

    Ekos::QueueManager queue;
    bool added = false;
    if (templateId == "mount_unpark")
        added = queue.addMountUnparkTask(value);
    else if (templateId == "mount_park")
        added = queue.addMountParkTask(value);
    else
        added = queue.addDelayTask(value);

    QVERIFY2(added, qPrintable(QString("No '%1' task created although the template exists").arg(templateId)));
    QCOMPARE(queue.count(), 1);

    Ekos::Task *task = queue.itemAt(0)->task();
    QVERIFY(task != nullptr);
    QCOMPARE(task->templateId(), templateId);
    // The executor assigns the device by its interface at run time
    QVERIFY(task->device().isEmpty());
    QCOMPARE(task->parameters().value(parameter).toInt(), value);
    QVERIFY(task->actionCount() > 0);

    Ekos::TaskAction *first = task->actions().first();
    QCOMPARE(static_cast<int>(first->type()), firstActionType);
    if (first->type() == Ekos::TaskAction::SET)
    {
        QCOMPARE(first->property(), QString("TELESCOPE_PARK"));
        auto setAction = qobject_cast<Ekos::SetAction *>(first);
        QVERIFY(setAction != nullptr);
        QCOMPARE(setAction->element(), element);
    }

    QVERIFY(manager->getTemplate(templateId) != nullptr);
}

void TestQueueManager::testAddTaskKeepsLoadedTemplates()
{
    Ekos::TemplateManager *manager = Ekos::TemplateManager::Instance();
    QVERIFY(manager->initialize());

    Ekos::TaskTemplate *unparkTemplate = manager->getTemplate("mount_unpark");
    QVERIFY(unparkTemplate != nullptr);
    const int templateCount = manager->allTemplates().size();

    Ekos::QueueManager queue;
    QVERIFY(queue.addMountUnparkTask());
    QVERIFY(queue.addMountParkTask());
    QCOMPARE(queue.count(), 2);

    // A reload would have deleted and recreated the templates
    QCOMPARE(manager->getTemplate("mount_unpark"), unparkTemplate);
    QCOMPARE(manager->allTemplates().size(), templateCount);
}

void TestQueueManager::testCollectionStructure()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QFile input(tmp.filePath("queue.json"));
    Ekos::QueueManager queue;
    QVERIFY(input.open(QIODevice::WriteOnly));
    input.write(R"({"tasks":{}})");
    input.close();
    QVERIFY(!queue.loadQueue(input.fileName()));

    QVERIFY(input.open(QIODevice::WriteOnly | QIODevice::Truncate));
    input.write(R"({"tasks":[]})");
    input.close();
    QVERIFY(queue.loadQueue(input.fileName()));
    QCOMPARE(queue.count(), 0);
}

void TestQueueManager::testCollectionIntegrity_data()
{
    QTest::addColumn<QByteArray>("value");
    QTest::addColumn<bool>("valid");
    QTest::newRow("lower") << QByteArray("30") << true;
    QTest::newRow("inside") << QByteArray("31") << true;
    QTest::newRow("upper") << QByteArray("3600") << true;
    QTest::newRow("numeric-string") << QByteArray("\"30\"") << true;
    QTest::newRow("malformed") << QByteArray("\"bad\"") << false;
    QTest::newRow("null") << QByteArray("null") << false;
    QTest::newRow("missing") << QByteArray() << false;
    QTest::newRow("zero") << QByteArray("0") << false;
    QTest::newRow("negative") << QByteArray("-1") << false;
    QTest::newRow("original") << QByteArray("10") << false;
    QTest::newRow("below") << QByteArray("29") << false;
    QTest::newRow("unknown template") << QByteArray("unknown") << false;
    QTest::newRow("invalid entry") << QByteArray("invalid") << false;
    QTest::newRow("above") << QByteArray("3601") << false;
}

void TestQueueManager::testCollectionIntegrity()
{
    QFETCH(QByteArray, value);
    QFETCH(bool, valid);
    const QByteArray prefix = R"({"template_id":"script_execute","parameters":{"script_path":"/bin/true")";
    const QByteArray control = prefix + ",\"timeout\":30}}";
    QByteArray target = prefix;
    if (!value.isEmpty())
        target += ",\"timeout\":" + value;
    target += "}}";
    if (value == "unknown")
        target = R"({"template_id":"unknown_template"})";
    if (value == "invalid")
        target = "null";

    const bool combinations[] = { true, false };
    for (bool mixed : combinations)
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QFile input(tmp.filePath("queue.json"));
        QVERIFY(input.open(QIODevice::WriteOnly));
        const QByteArray tasks = mixed ? control + "," + target + "," + control : target;
        const QByteArray document = "{\"version\":\"1.0\",\"name\":\"QA\",\"tasks\":[" + tasks + "]}";
        QCOMPARE(input.write(document), qint64(document.size()));
        input.close();
        Ekos::QueueManager queue;
        const bool loaded = queue.loadQueue(input.fileName());
        QCOMPARE(loaded, valid);
        QCOMPARE(queue.count(), valid ? (mixed ? 3 : 1) : 0);
        QCOMPARE(queue.loadErrors().count(), valid ? 0 : 1);

        // On request the other tasks are kept, and the entry is reported
        QVERIFY(queue.loadQueue(input.fileName(), Ekos::QueueManager::LOAD_VALID_TASKS));
        QCOMPARE(queue.count(), (mixed ? 2 : 0) + (valid ? 1 : 0));
        QCOMPARE(queue.loadErrors().count(), valid ? 0 : 1);
    }
}

// Queue files saved by the queue editor follow the same rules as collections
void TestQueueManager::testQueueFileIntegrity_data()
{
    QTest::addColumn<QByteArray>("entry");
    QTest::addColumn<bool>("valid");
    const QByteArray delay = R"({"type":"DELAY","duration":0,"unit":0,"timeout":30})";
    QTest::newRow("valid") << QByteArray(R"({"id":"b","task":{"name":"B","actions":[)" + delay + "]}}") << true;
    QTest::newRow("unknown action") << QByteArray(R"({"id":"b","task":{"name":"B","actions":[{"type":"UNKNOWN"}]}})") << false;
    QTest::newRow("one of two actions unknown")
            << QByteArray(R"({"id":"b","task":{"name":"B","actions":[)" + delay + R"(,{"type":"UNKNOWN"}]}})") << false;
    QTest::newRow("no actions") << QByteArray(R"({"id":"b","task":{"name":"B","actions":[]}})") << false;
    QTest::newRow("no task") << QByteArray(R"({"id":"b"})") << false;
    QTest::newRow("invalid entry") << QByteArray("null") << false;
}

void TestQueueManager::testQueueFileIntegrity()
{
    QFETCH(QByteArray, entry);
    QFETCH(bool, valid);
    const QByteArray control =
        R"({"id":"a","task":{"name":"A","actions":[{"type":"DELAY","duration":0,"unit":0,"timeout":30}]}})";

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QFile input(tmp.filePath("queue.kstarsqueue"));
    QVERIFY(input.open(QIODevice::WriteOnly));
    const QByteArray document = "{\"version\":\"1.0\",\"items\":[" + control + "," + entry + "," + control + "]}";
    QCOMPARE(input.write(document), qint64(document.size()));
    input.close();

    Ekos::QueueManager queue;
    QCOMPARE(queue.loadQueue(input.fileName()), valid);
    QCOMPARE(queue.count(), valid ? 3 : 0);
    QCOMPARE(queue.loadErrors().count(), valid ? 0 : 1);

    QVERIFY(queue.loadQueue(input.fileName(), Ekos::QueueManager::LOAD_VALID_TASKS));
    QCOMPARE(queue.count(), valid ? 3 : 2);
    QCOMPARE(queue.loadErrors().count(), valid ? 0 : 1);

    // neither a collection nor a queue
    QVERIFY(input.open(QIODevice::WriteOnly | QIODevice::Truncate));
    input.write(R"({"version":"1.0"})");
    input.close();
    QVERIFY(!queue.loadQueue(input.fileName()));
    QVERIFY(!queue.loadQueue(input.fileName(), Ekos::QueueManager::LOAD_VALID_TASKS));
}

QTEST_GUILESS_MAIN(TestQueueManager)

#include "testqueuemanager.moc"
