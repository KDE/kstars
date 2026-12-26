/*
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QSemaphore>
#include <QThreadPool>

#include <memory>

/**
 * @brief Occupies every thread of the global thread pool until release() is called.
 *
 * A QtConcurrent::run() started while the pool is blocked waits in the queue. A test can then
 * change the tool's widgets before the worker starts, and check which values the worker used.
 */
class ThreadPoolBlocker
{
    public:
        ThreadPoolBlocker() : m_Count(QThreadPool::globalInstance()->maxThreadCount())
        {
            // The tasks hold their own references, so they may still be returning from
            // acquire() after the blocker is gone.
            auto started = m_Started;
            auto release = m_Release;
            for (int i = 0; i < m_Count; ++i)
            {
                QThreadPool::globalInstance()->start([started, release]()
                {
                    started->release();
                    release->acquire();
                });
            }
            // Wait until every thread is held, so nothing queued after this can start.
            m_Started->acquire(m_Count);
        }

        ~ThreadPoolBlocker()
        {
            release();
        }

        void release()
        {
            if (m_Released)
                return;
            m_Released = true;
            m_Release->release(m_Count);
        }

    private:
        const int m_Count;
        bool m_Released { false };
        std::shared_ptr<QSemaphore> m_Started { std::make_shared<QSemaphore>() };
        std::shared_ptr<QSemaphore> m_Release { std::make_shared<QSemaphore>() };
};
