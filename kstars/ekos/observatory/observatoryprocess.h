/*  Ekos Observatory Module: the logic of the observatory, without any widgets
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@t-online.de>
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QObject>
#include <QStringList>

namespace Ekos
{

/**
 * @class ObservatoryProcess
 * @brief The observatory's logic, which the Observatory panel shows and controls.
 *
 * It holds no widgets, so that it can be used and tested without the panel. The panel is one client of its
 * interface among others.
 */
class ObservatoryProcess : public QObject
{
        Q_OBJECT

    public:
        explicit ObservatoryProcess(QObject *parent = nullptr);

        // Logging
        QStringList logText() const
        {
            return m_LogText;
        }
        QString getLogText() const
        {
            return m_LogText.join("\n");
        }
        void appendLogText(const QString &text);
        void clearLog();

    Q_SIGNALS:
        // A new log entry, or an empty text when the log was cleared
        void newLog(const QString &text);

    private:
        // Newest entry first
        QStringList m_LogText;
};
}
