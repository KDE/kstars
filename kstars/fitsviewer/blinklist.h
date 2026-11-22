/*
    SPDX-FileCopyrightText: 2026 Andreas R. <temp@ruthner.net>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QDateTime>
#include <QFileInfo>
#include <QString>
#include <QStringList>

/**
 * @class BlinkList
 * @short The list of image files a FITS Viewer blink tab steps through.
 *
 * Holds the files and the index of the one shown. Scans a directory tree for images, sorts them naturally
 * ("_2" before "_10"), keeps the shown file when the list is rescanned and handles removing the shown file.
 * It has no widgets, so it can be tested on its own.
 */
class BlinkList
{
    public:
        /** The result of scanDirectory(). */
        struct ScanResult
        {
            /** Images old enough to be complete, sorted with sortPaths(). */
            QStringList files;
            /** Images modified too recently: they may still be being written. */
            QStringList youngFiles;
            /** Every directory that was scanned, the top directory first. */
            QStringList dirs;
        };

        /** @return true if the file name has one of the image suffixes the blink scan accepts. */
        static bool isImageFile(const QFileInfo &info);

        /**
         * @brief Compares two strings with runs of digits compared by value ("img_2" < "img_10").
         * Letters are compared case-insensitively first, then case-sensitively to keep the order total.
         * @return negative, 0 or positive like QString::compare()
         */
        static int naturalCompare(const QString &a, const QString &b);

        /**
         * @brief Sorts absolute file paths: the files of a directory before the files of its sub-directories,
         * directories and file names in natural order.
         */
        static void sortPaths(QStringList &paths);

        /**
         * @brief Finds all image files in topDir and its sub-directories (symbolic links are not followed).
         * @param topDir the directory to scan
         * @param minAgeMs files modified less than this many milliseconds before (or after, for a network share
         * with a different clock) @p now go to ScanResult::youngFiles instead of ScanResult::files
         * @param now the time the file ages are measured against
         */
        static ScanResult scanDirectory(const QString &topDir, qint64 minAgeMs = 0,
                                        const QDateTime &now = QDateTime::currentDateTime());

        /** @brief Replaces the list. The index is clamped to the list. */
        void setFiles(const QStringList &files, int current = 0);

        /**
         * @brief Replaces the list with a new scan of the same directories.
         * The shown file stays the shown one when it is still in the list. When it is gone, the file now at its
         * index is shown (the last one if the list got shorter).
         * @return true if the list changed
         */
        bool update(const QStringList &files);

        /**
         * @brief Same as update(const QStringList &), for a scan result. A young file that is already in the list
         * (e.g. one that was saved again) stays in it; new young files are left for a later scan.
         */
        bool update(const ScanResult &scan);

        /**
         * @brief Removes the shown file from the list. The file after it becomes the shown one, or the one
         * before it when it was the last.
         */
        void removeCurrent();

        /** @return the index @p steps away from the shown one, wrapping around at both ends; -1 if empty */
        int stepIndex(int steps) const;

        /** @brief Makes the file at @p index the shown one. Ignored when @p index is out of range. */
        void setCurrent(int index);

        int current() const
        {
            return m_Current;
        }
        /** @return the shown file, or an empty string if the list is empty */
        QString currentFile() const;
        const QStringList &files() const
        {
            return m_Files;
        }
        int size() const
        {
            return m_Files.size();
        }
        bool isEmpty() const
        {
            return m_Files.isEmpty();
        }

    private:
        QStringList m_Files;
        int m_Current { 0 };
};
