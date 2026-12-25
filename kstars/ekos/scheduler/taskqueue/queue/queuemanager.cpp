/*
    SPDX-FileCopyrightText: 2025 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "queuemanager.h"
#include "../task.h"
#include "../tasktemplate.h"
#include "../templatemanager.h"
#include "Options.h"
#include <ekos_scheduler_debug.h>

#include <KLocalizedString>

#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QStandardPaths>

namespace Ekos
{

QueueManager::QueueManager(QObject *parent)
    : QObject(parent)
{
}

QueueManager::~QueueManager()
{
    clear();
}

void QueueManager::addItem(QueueItem *item)
{
    if (!item)
        return;

    item->setParent(this);
    m_items.append(item);
    Q_EMIT itemAdded(item, m_items.size() - 1);
}

void QueueManager::insertItem(int index, QueueItem *item)
{
    if (!item || index < 0 || index > m_items.size())
        return;

    item->setParent(this);
    m_items.insert(index, item);
    Q_EMIT itemAdded(item, index);
}

bool QueueManager::removeItem(int index)
{
    if (index < 0 || index >= m_items.size())
        return false;

    QueueItem *item = m_items.at(index);

    // Don't remove currently executing item
    if (item == m_currentItem && m_state == RUNNING)
        return false;

    m_items.removeAt(index);
    Q_EMIT itemRemoved(item, index);

    // Delete the item
    item->deleteLater();

    return true;
}

bool QueueManager::removeItem(QueueItem *item)
{
    int index = m_items.indexOf(item);
    if (index < 0)
        return false;

    return removeItem(index);
}

void QueueManager::clear()
{
    // Don't clear while running
    if (m_state == RUNNING)
        return;

    // Use deleteLater() to allow proper cleanup of device connections
    // and shared pointers in TaskActions before destruction
    for (QueueItem *item : m_items)
    {
        if (item)
            item->deleteLater();
    }

    m_items.clear();
    m_currentItem = nullptr;

    Q_EMIT queueCleared();
}

bool QueueManager::moveItem(int fromIndex, int toIndex)
{
    if (fromIndex < 0 || fromIndex >= m_items.size() ||
            toIndex < 0 || toIndex >= m_items.size())
        return false;

    if (fromIndex == toIndex)
        return true;

    // Don't move currently executing item
    if (m_items.at(fromIndex) == m_currentItem && m_state == RUNNING)
        return false;

    m_items.move(fromIndex, toIndex);
    Q_EMIT itemMoved(fromIndex, toIndex);

    return true;
}

bool QueueManager::moveUp(int index)
{
    if (index <= 0)
        return false;

    return moveItem(index, index - 1);
}

bool QueueManager::moveDown(int index)
{
    if (index < 0 || index >= m_items.size() - 1)
        return false;

    return moveItem(index, index + 1);
}

QueueItem *QueueManager::itemAt(int index) const
{
    if (index < 0 || index >= m_items.size())
        return nullptr;

    return m_items.at(index);
}

int QueueManager::indexOf(QueueItem *item) const
{
    return m_items.indexOf(item);
}

void QueueManager::setState(QueueState state)
{
    if (m_state != state)
    {
        m_state = state;
        Q_EMIT stateChanged(state);
    }
}

void QueueManager::setCurrentItem(QueueItem *item)
{
    if (m_currentItem != item)
    {
        m_currentItem = item;
        Q_EMIT currentItemChanged(item);
    }
}

int QueueManager::currentIndex() const
{
    return m_items.indexOf(m_currentItem);
}

bool QueueManager::saveQueue(const QString &filePath)
{
    QJsonObject json = toJson();
    QJsonDocument doc(json);

    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        return false;
    }

    file.write(doc.toJson(QJsonDocument::Indented));
    file.close();

    return true;
}

bool QueueManager::loadQueue(const QString &filePath, LoadMode mode)
{
    m_loadErrors.clear();
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }

    QByteArray data = file.readAll();
    file.close();

    QJsonParseError error;
    QJsonDocument doc = QJsonDocument::fromJson(data, &error);

    if (error.error != QJsonParseError::NoError)
    {
        return false;
    }

    if (!doc.isObject())
    {
        return false;
    }

    QJsonObject json = doc.object();

    // Check if this is a collection file (has "tasks" array) or queue file (has "items" array)
    if (json.contains("tasks"))
    {
        return loadCollectionFromJson(json, mode);
    }
    else
    {
        return fromJson(json, mode);
    }
}

QJsonObject QueueManager::toJson() const
{
    QJsonObject json;

    json["version"] = "1.0";
    json["state"] = static_cast<int>(m_state);

    if (m_currentItem)
    {
        json["current_index"] = m_items.indexOf(m_currentItem);
    }

    QJsonArray itemsArray;
    for (QueueItem *item : m_items)
    {
        itemsArray.append(item->toJson());
    }
    json["items"] = itemsArray;

    return json;
}

bool QueueManager::fromJson(const QJsonObject &json, LoadMode mode)
{
    if (m_state == RUNNING)
        return false;

    // Clear existing queue
    clear();
    if (!json["items"].isArray())
        return false;

    // Load items
    QJsonArray itemsArray = json["items"].toArray();
    for (const QJsonValue &val : itemsArray)
    {
        QueueItem *item = new QueueItem(this);
        if (item->loadFromJson(val.toObject()) && item->task() != nullptr)
        {
            m_items.append(item);
        }
        else
        {
            const QString name = val.toObject()["task"].toObject()["name"].toString();
            m_loadErrors.append(i18n("Cannot load task %1",
                                     name.isEmpty() ? QString::number(m_items.count() + m_loadErrors.count() + 1) : name));
            qCWarning(KSTARS_EKOS_SCHEDULER) << m_loadErrors.last();
            delete item;
            if (mode == LOAD_COMPLETE)
            {
                clear();
                return false;
            }
        }
    }

    // Restore state
    m_state = static_cast<QueueState>(json["state"].toInt());

    // Restore current item
    if (json.contains("current_index"))
    {
        int index = json["current_index"].toInt();
        if (index >= 0 && index < m_items.size())
        {
            m_currentItem = m_items.at(index);
        }
    }

    return true;
}

int QueueManager::completedCount() const
{
    int count = 0;
    for (QueueItem *item : m_items)
    {
        if (item->status() == QueueItem::COMPLETED)
            count++;
    }
    return count;
}

int QueueManager::failedCount() const
{
    int count = 0;
    for (QueueItem *item : m_items)
    {
        if (item->status() == QueueItem::FAILED)
            count++;
    }
    return count;
}

int QueueManager::pendingCount() const
{
    int count = 0;
    for (QueueItem *item : m_items)
    {
        if (item->status() == QueueItem::PENDING ||
                item->status() == QueueItem::SCHEDULED)
            count++;
    }
    return count;
}

void QueueManager::resetAllItems()
{
    // Don't reset while running
    if (m_state == RUNNING)
        return;

    for (QueueItem *item : m_items)
    {
        if (item)
        {
            // This resets status, progress, error message, timestamps,
            // and also resets the underlying task and all its actions
            item->reset();
        }
    }

    // Reset queue state to IDLE
    m_state = IDLE;
    m_currentItem = nullptr;

    Q_EMIT itemsReset();
}

Task *QueueManager::createTaskFromTemplate(const QString &templateId, const QMap<QString, QVariant> &parameters)
{
    // Get the template manager instance
    TemplateManager *templateMgr = TemplateManager::Instance();
    if (!templateMgr)
        return nullptr;

    // Load the templates on first use. Only running a collection file or the queue UI loaded them before,
    // so the scheduler's park and unpark tasks found no template in a session without such a collection.
    if (templateMgr->allTemplates().isEmpty() && !templateMgr->initialize())
        return nullptr;

    // Load the template
    TaskTemplate *tmpl = templateMgr->getTemplate(templateId);
    if (!tmpl)
        return nullptr;

    // Create a new task instance
    Task *task = new Task(this);

    // Pass an empty device name so QueueExecutor will dynamically discover
    // the correct INDI device by its interface type at runtime (same as collection files).
    if (!task->instantiateFromTemplate(tmpl, "", parameters))
    {
        delete task;
        return nullptr;
    }

    return task;
}

bool QueueManager::addMountParkTask(int timeout)
{
    QMap<QString, QVariant> params;
    params["wait_timeout"] = timeout;

    Task *task = createTaskFromTemplate("mount_park", params);
    if (!task)
        return false;

    QueueItem *item = new QueueItem(task, this);
    addItem(item);

    return true;
}

bool QueueManager::addMountUnparkTask(int timeout)
{
    QMap<QString, QVariant> params;
    params["wait_timeout"] = timeout;

    Task *task = createTaskFromTemplate("mount_unpark", params);
    if (!task)
        return false;

    QueueItem *item = new QueueItem(task, this);
    addItem(item);

    return true;
}

bool QueueManager::addDelayTask(int delaySeconds)
{
    QMap<QString, QVariant> params;
    params["delay_seconds"] = delaySeconds;

    Task *task = createTaskFromTemplate("delay", params);
    if (!task)
        return false;

    QueueItem *item = new QueueItem(task, this);
    addItem(item);

    return true;
}

bool QueueManager::loadCollectionFromJson(const QJsonObject &json, LoadMode mode)
{
    if (m_state == RUNNING)
        return false;

    clear();
    if (!json["tasks"].isArray())
        return false;

    // Get template manager and ensure it's initialized
    TemplateManager *templateMgr = TemplateManager::Instance();
    if (!templateMgr)
        return false;

    // Initialize template manager if not already done
    if (templateMgr->allTemplates().isEmpty())
    {
        if (!templateMgr->initialize())
            return false;
    }

    // Load tasks from collection
    QJsonArray tasksArray = json["tasks"].toArray();
    for (const QJsonValue &val : tasksArray)
    {
        QJsonObject taskJson = val.toObject();
        QString templateId = taskJson["template_id"].toString();
        QString deviceName = taskJson["device"].toString();

        // Get parameters
        QMap<QString, QVariant> params;
        QJsonObject paramsJson = taskJson["parameters"].toObject();
        for (const QString &key : paramsJson.keys())
        {
            params[key] = paramsJson[key].toVariant();
        }

        // Find the template
        TaskTemplate *tmpl = templateMgr->getTemplate(templateId);
        if (!tmpl)
        {
            m_loadErrors.append(i18n("Unknown task template %1", templateId));
            qCWarning(KSTARS_EKOS_SCHEDULER) << m_loadErrors.last();
            if (mode == LOAD_VALID_TASKS)
                continue;
            clear();
            return false;
        }

        // Create task from template
        Task *task = new Task(this);
        if (task->instantiateFromTemplate(tmpl, deviceName, params))
        {
            // Read device mapping failure action if specified
            if (taskJson.contains("failure_action"))
            {
                int failureActionValue = taskJson["failure_action"].toInt(-1);
                if (failureActionValue >= 0 && failureActionValue <= 2)
                {
                    task->setDeviceMappingFailureAction(static_cast<TaskAction::FailureAction>(failureActionValue));
                }
            }

            QueueItem *item = new QueueItem(task, this);
            m_items.append(item);
        }
        else
        {
            m_loadErrors.append(i18nc("task name, then the reason", "Cannot create task %1: %2", templateId,
                                      task->errorMessage()));
            qCWarning(KSTARS_EKOS_SCHEDULER) << m_loadErrors.last();
            delete task;
            if (mode == LOAD_VALID_TASKS)
                continue;
            // A part of the list must not run as if it were the list
            clear();
            return false;
        }
    }

    // If camera warmup is enabled and this is the Observatory Shutdown collection,
    // ensure a warmup task is appended at the end
    if (Options::cameraWarmupEnabled() &&
            json["name"].toString() == "Observatory Shutdown Tasks")
    {
        // Check if a warmup task already exists in the queue
        bool hasWarmup = false;
        for (QueueItem *item : m_items)
        {
            Task *existingTask = item->task();
            if (existingTask && (existingTask->templateId() == "camera_warm" ||
                                 existingTask->templateId() == "camera_warm_passive"))
            {
                hasWarmup = true;
                break;
            }
        }

        if (!hasWarmup)
        {
            TaskTemplate *warmTmpl = templateMgr->getTemplate("camera_warm");
            if (warmTmpl)
            {
                QMap<QString, QVariant> parameters;
                parameters["target_temperature"] = 20;
                parameters["ramp_slope"] = static_cast<int>(Options::cameraWarmupRamp());
                parameters["tolerance"] = 2.0;
                parameters["ramp_threshold"] = 0.5;
                parameters["max_wait_time"] = 600;

                Task *warmTask = new Task(this);
                if (warmTask->instantiateFromTemplate(warmTmpl, "", parameters))
                {
                    QueueItem *warmItem = new QueueItem(warmTask, this);
                    // Append at the end so warmup runs after all parking tasks
                    m_items.append(warmItem);
                }
                else
                {
                    delete warmTask;
                }
            }
        }
    }

    return true;
}

} // namespace Ekos
