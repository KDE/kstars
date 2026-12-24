/*  Ekos Observatory Module: the logic of the observatory, without any widgets
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@t-online.de>
    SPDX-FileCopyrightText: 2026 Ed Lee

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "observatoryprocess.h"

#include "kstarsdata.h"

#include "ekos_observatory_debug.h"

#include <KLocalizedString>

namespace Ekos
{
ObservatoryProcess::ObservatoryProcess(QObject *parent) : QObject(parent)
{
}

void ObservatoryProcess::appendLogText(const QString &text)
{
    m_LogText.insert(0, i18nc("log entry; %1 is the date, %2 is the text", "%1 %2",
                              KStarsData::Instance()->lt().toString("yyyy-MM-ddThh:mm:ss"), text));

    qCInfo(KSTARS_EKOS_OBSERVATORY) << text;

    Q_EMIT newLog(text);
}

void ObservatoryProcess::clearLog()
{
    m_LogText.clear();
    Q_EMIT newLog(QString());
}
}
