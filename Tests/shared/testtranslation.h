/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <KLocalizedString>

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QMap>
#include <QStringList>
#include <QXmlStreamReader>

#include <clocale>

/**
 * @brief Runs a test with a translated KStars, without depending on the translations in po/ or on the system.
 *
 * All given texts are "translated" to French as "fr:<text>".
 */
namespace TestTranslation
{

inline QString translated(const QString &text)
{
    return QStringLiteral("fr:") + text;
}

/** @brief The combo boxes of a .ui file with their translatable entries, by object name. */
inline QMap<QString, QStringList> comboEntries(const QString &uiFile)
{
    QMap<QString, QStringList> combos;
    QFile file(uiFile);
    if (!file.open(QIODevice::ReadOnly))
        return combos;

    // object name of each open widget, empty if it is not a combo box
    QStringList widgets;
    bool inItem = false, inText = false;
    QXmlStreamReader xml(&file);
    while (!xml.atEnd())
    {
        xml.readNext();
        if (xml.isStartElement())
        {
            const auto attributes = xml.attributes();
            if (xml.name() == QLatin1String("widget"))
                widgets.append(attributes.value(QLatin1String("class")) == QLatin1String("QComboBox") ?
                               attributes.value(QLatin1String("name")).toString() : QString());
            else if (xml.name() == QLatin1String("item"))
                inItem = !widgets.isEmpty() && !widgets.last().isEmpty();
            else if (xml.name() == QLatin1String("property"))
                inText = inItem && attributes.value(QLatin1String("name")) == QLatin1String("text");
            else if (xml.name() == QLatin1String("string") && inText
                     && attributes.value(QLatin1String("notr")) != QLatin1String("true"))
                combos[widgets.last()].append(xml.readElementText());
        }
        else if (xml.isEndElement())
        {
            if (xml.name() == QLatin1String("widget"))
                widgets.removeLast();
            else if (xml.name() == QLatin1String("item"))
                inItem = false;
            else if (xml.name() == QLatin1String("property"))
                inText = false;
        }
    }
    return combos;
}

/**
 * @brief Install a catalog with the given texts, and switch to it. Call this before creating any widgets.
 * @param directory where to write the catalog
 * @return false if this system cannot show translations, e.g. because it has no other locale than C
 */
inline bool install(const QString &directory, const QStringList &texts)
{
    // The catalog format needs the texts sorted by their bytes
    QMap<QByteArray, QByteArray> messages;
    messages.insert(QByteArray(), "Content-Type: text/plain; charset=UTF-8\nLanguage: fr\n");
    for (const auto &text : texts)
        messages.insert(text.toUtf8(), translated(text).toUtf8());

    const QString path = directory + QStringLiteral("/fr/LC_MESSAGES");
    QFile file(path + QStringLiteral("/kstars.mo"));
    if (!QDir().mkpath(path) || !file.open(QIODevice::WriteOnly))
        return false;

    // GNU gettext .mo file: header, table of the texts, table of the translations, strings
    const quint32 count = messages.size(), header = 28;
    quint32 offset = header + 2 * 8 * count;
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out << quint32(0x950412de) << quint32(0) << count << header << header + 8 * count << quint32(0) << offset;
    const auto strings = messages.keys() + messages.values();
    for (const auto &string : strings)
    {
        out << quint32(string.size()) << offset;
        offset += string.size() + 1;
    }
    for (const auto &string : strings)
        out.writeRawData(string.constData(), string.size() + 1);
    file.close();

    // gettext never translates in the C locale
    const char *locale = setlocale(LC_MESSAGES, nullptr);
    if (locale == nullptr || qstrncmp(locale, "C", 1) == 0)
    {
        for (const char *name :
                {"en_US.UTF-8", "fr_FR.UTF-8"
                })
        {
            if (setlocale(LC_MESSAGES, name) != nullptr)
            {
                qputenv("LC_ALL", name);
                break;
            }
        }
    }

    KLocalizedString::setApplicationDomain("kstars");
    KLocalizedString::addDomainLocaleDir("kstars", directory);
    KLocalizedString::setLanguages({QStringLiteral("fr")});
    return !texts.isEmpty() && ki18n(texts.first().toUtf8().constData()).toString() == translated(texts.first());
}

}
