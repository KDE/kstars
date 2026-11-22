/*
    SPDX-FileCopyrightText: 2026 Andreas R. <temp@ruthner.net>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "blinklist.h"

#include <QDir>
#include <QRegularExpression>

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace
{
bool isAsciiDigit(QChar c)
{
    return c >= QLatin1Char('0') && c <= QLatin1Char('9');
}

// Number of digits in the run that starts at index i of s.
int digitRunLength(const QString &s, int i)
{
    int end = i;
    while (end < s.size() && isAsciiDigit(s[end]))
        ++end;
    return end - i;
}

// Compares two lists of path segments one segment at a time; a list that is a prefix of the other comes first.
int compareSegments(const QStringList &a, const QStringList &b)
{
    const int common = std::min(a.size(), b.size());
    for (int i = 0; i < common; ++i)
    {
        const int order = BlinkList::naturalCompare(a[i], b[i]);
        if (order != 0)
            return order;
    }
    if (a.size() == b.size())
        return 0;
    return a.size() < b.size() ? -1 : 1;
}
}

bool BlinkList::isImageFile(const QFileInfo &info)
{
    static const QRegularExpression re(
        ".*(fits|fits.fz|fit|fts|xisf|jpg|jpeg|png|gif|bmp|cr2|cr3|crw|nef|raf|dng|arw|orf)$");
    return re.match(info.completeSuffix()).hasMatch();
}

int BlinkList::naturalCompare(const QString &a, const QString &b)
{
    int ia = 0, ib = 0;
    while (ia < a.size() && ib < b.size())
    {
        if (isAsciiDigit(a[ia]) && isAsciiDigit(b[ib]))
        {
            const int lengthA = digitRunLength(a, ia);
            const int lengthB = digitRunLength(b, ib);
            // Skip leading zeros (keep the last digit), then the number with more digits is the bigger one.
            int startA = ia, startB = ib;
            while (startA < ia + lengthA - 1 && a[startA] == QLatin1Char('0'))
                ++startA;
            while (startB < ib + lengthB - 1 && b[startB] == QLatin1Char('0'))
                ++startB;
            const int digitsA = ia + lengthA - startA;
            const int digitsB = ib + lengthB - startB;
            if (digitsA != digitsB)
                return digitsA < digitsB ? -1 : 1;
            for (int k = 0; k < digitsA; ++k)
            {
                if (a[startA + k] != b[startB + k])
                    return a[startA + k] < b[startB + k] ? -1 : 1;
            }
            ia += lengthA;
            ib += lengthB;
            continue;
        }

        const QChar ca = a[ia].toCaseFolded();
        const QChar cb = b[ib].toCaseFolded();
        if (ca != cb)
            return ca < cb ? -1 : 1;
        ++ia;
        ++ib;
    }

    if (ia < a.size())
        return 1;
    if (ib < b.size())
        return -1;

    // Equal apart from letter case or leading zeros: a plain comparison keeps the order total.
    const int plain = QString::compare(a, b);
    return plain < 0 ? -1 : (plain > 0 ? 1 : 0);
}

void BlinkList::sortPaths(QStringList &paths)
{
    struct Key
    {
        QStringList dirSegments;
        QString name;
        QString path;
    };

    std::vector<Key> keys;
    keys.reserve(paths.size());
    for (const QString &path : std::as_const(paths))
    {
        const int slash = path.lastIndexOf(QLatin1Char('/'));
        keys.push_back({ path.left(std::max(slash, 0)).split(QLatin1Char('/')), path.mid(slash + 1), path });
    }

    std::stable_sort(keys.begin(), keys.end(), [](const Key & a, const Key & b)
    {
        const int dirOrder = compareSegments(a.dirSegments, b.dirSegments);
        if (dirOrder != 0)
            return dirOrder < 0;
        return naturalCompare(a.name, b.name) < 0;
    });

    paths.clear();
    for (const Key &key : keys)
        paths.append(key.path);
}

BlinkList::ScanResult BlinkList::scanDirectory(const QString &topDir, qint64 minAgeMs, const QDateTime &now)
{
    ScanResult result;
    const QDir::Filters filter = QDir::AllDirs | QDir::NoDotAndDotDot | QDir::Files | QDir::NoSymLinks;
    QStringList pending { QDir(topDir).absolutePath() };
    while (!pending.isEmpty())
    {
        const QString dirPath = pending.takeFirst();
        result.dirs.append(dirPath);

        const QFileInfoList entries = QDir(dirPath).entryInfoList(filter);
        for (const QFileInfo &entry : entries)
        {
            if (entry.isDir())
            {
                pending.append(entry.absoluteFilePath());
                continue;
            }
            if (!isImageFile(entry))
                continue;
            // A file modified within minAgeMs of now (either side, the clock of a network share may be off)
            // may still be being written.
            if (minAgeMs > 0 && std::llabs(entry.lastModified().msecsTo(now)) < minAgeMs)
                result.youngFiles.append(entry.absoluteFilePath());
            else
                result.files.append(entry.absoluteFilePath());
        }
    }

    sortPaths(result.files);
    return result;
}

void BlinkList::setFiles(const QStringList &files, int current)
{
    m_Files = files;
    m_Current = std::clamp(current, 0, std::max(0, static_cast<int>(m_Files.size()) - 1));
}

bool BlinkList::update(const QStringList &files)
{
    if (files == m_Files)
        return false;

    const QString shown = currentFile();
    const int oldIndex = m_Current;
    m_Files = files;

    int index = shown.isEmpty() ? -1 : m_Files.indexOf(shown);
    if (index < 0)
        index = std::min(oldIndex, static_cast<int>(m_Files.size()) - 1);
    m_Current = std::max(0, index);
    return true;
}

bool BlinkList::update(const ScanResult &scan)
{
    QStringList files = scan.files;
    bool keptYoung = false;
    for (const QString &young : scan.youngFiles)
    {
        if (m_Files.contains(young))
        {
            files.append(young);
            keptYoung = true;
        }
    }
    if (keptYoung)
        sortPaths(files);
    return update(files);
}

void BlinkList::removeCurrent()
{
    if (m_Files.isEmpty())
        return;

    m_Files.removeAt(m_Current);
    if (m_Current >= m_Files.size())
        m_Current = std::max(0, static_cast<int>(m_Files.size()) - 1);
}

int BlinkList::stepIndex(int steps) const
{
    const int count = m_Files.size();
    if (count == 0)
        return -1;
    return ((m_Current + steps) % count + count) % count;
}

void BlinkList::setCurrent(int index)
{
    if (index >= 0 && index < m_Files.size())
        m_Current = index;
}

QString BlinkList::currentFile() const
{
    if (m_Current < 0 || m_Current >= m_Files.size())
        return QString();
    return m_Files[m_Current];
}
