/*
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@openfuture.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "skyobjectsearchadapter.h"
#include "finddialog.h"
#include "skyobjectlistmodel.h"
#include "catalogscomponent.h"
#include "kstarsdata.h"
#include "skyobjects/skyobject.h"
#include "skycomponents/skymapcomposite.h"

#include <QLineEdit>
#include <QTimer>
#include <QCompleter>
#include <QSortFilterProxyModel>
#include <QAbstractItemView>
#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QPixmap>
#include <QPainter>
#include <QPainterPath>

SkyObjectSearchAdapter::SkyObjectSearchAdapter(QLineEdit *lineEdit, QObject *parent)
    : QObject(parent)
    , m_lineEdit(lineEdit)
    , m_dbManager(CatalogsDB::dso_db_path())
{
    m_model = new SkyObjectListModel(this);

    m_sortModel = new QSortFilterProxyModel(this);
    m_sortModel->setFilterCaseSensitivity(Qt::CaseInsensitive);
    m_sortModel->setSourceModel(m_model);
    m_sortModel->setSortRole(Qt::DisplayRole);
    m_sortModel->setFilterRole(Qt::DisplayRole);
    m_sortModel->setDynamicSortFilter(true);
    m_sortModel->sort(0);

    m_completer = new QCompleter(m_sortModel, this);
    m_completer->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
    m_completer->setCaseSensitivity(Qt::CaseInsensitive);
    m_completer->setCompletionRole(Qt::DisplayRole);
    m_completer->setMaxVisibleItems(10);
    m_completer->setWidget(m_lineEdit);

    connect(m_completer, QOverload<const QModelIndex &>::of(&QCompleter::activated),
            this, &SkyObjectSearchAdapter::activated);
    connect(m_lineEdit, &QLineEdit::textEdited, this, &SkyObjectSearchAdapter::enqueueSearch);

    // plain leading search icon
    m_lineEdit->addAction(QIcon::fromTheme("search"), QLineEdit::LeadingPosition);

    // small trailing chevron, opens the category filter menu. Hand-drawn
    // (rather than a themed standard icon) so it stays crisp this small.
    const int chevronIconSize = 12;
    QPixmap chevronPixmap(chevronIconSize, chevronIconSize);
    chevronPixmap.fill(Qt::transparent);
    {
        QPainter painter(&chevronPixmap);
        painter.setRenderHint(QPainter::Antialiasing);

        QPen pen(m_lineEdit->palette().color(QPalette::WindowText));
        pen.setWidthF(1.4);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter.setPen(pen);

        const qreal w = chevronIconSize * 0.55;
        const qreal h = chevronIconSize * 0.3;
        const qreal x0 = (chevronIconSize - w) / 2.0;
        const qreal y0 = (chevronIconSize - h) / 2.0;
        QPainterPath chevron;
        chevron.moveTo(x0, y0);
        chevron.lineTo(x0 + w / 2.0, y0 + h);
        chevron.lineTo(x0 + w, y0);
        painter.strokePath(chevron, pen);
    }

    auto *filterAction = m_lineEdit->addAction(QIcon(chevronPixmap), QLineEdit::TrailingPosition);
    filterAction->setToolTip(i18n("Restrict search to an object category"));
    buildFilterMenu(filterAction);
}

void SkyObjectSearchAdapter::buildFilterMenu(QAction *filterAction)
{
    m_filterMenu = new QMenu(m_lineEdit);
    auto *group  = new QActionGroup(m_filterMenu);
    group->setExclusive(true);

    for (const auto &entry : FindDialog::filterCategories())
    {
        const FindDialog::FilterCategory category = entry.category;
        auto *action = m_filterMenu->addAction(entry.label);
        action->setData(static_cast<int>(category));
        action->setCheckable(true);
        action->setChecked(category == m_category);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, category]()
        {
            m_category = category;
            if (FindDialog::processSearchText(m_lineEdit->text()).length() >= 2)
                filterList();
        });
    }

    connect(filterAction, &QAction::triggered, this, [this]()
    {
        const int x = m_lineEdit->width() - m_filterMenu->sizeHint().width();
        m_filterMenu->popup(m_lineEdit->mapToGlobal(QPoint(x, m_lineEdit->height())));
    });
}

void SkyObjectSearchAdapter::enqueueSearch()
{
    if (m_timer == nullptr)
    {
        m_timer = new QTimer(this);
        m_timer->setSingleShot(true);
        connect(m_timer, &QTimer::timeout, this, &SkyObjectSearchAdapter::filterList);
    }
    m_timer->start(500);
}

void SkyObjectSearchAdapter::filterList()
{
    const QString searchText = FindDialog::processSearchText(m_lineEdit->text());

    if (searchText.length() < 2)
    {
        m_completer->popup()->hide();
        return;
    }

    // pull in DSOs not yet loaded into memory (e.g. below the current magnitude limit or radio sources)
    if (m_category == FindDialog::FilterAny)
    {
        const auto objs = m_dbManager.find_objects_by_name(searchText, 10);
        for (const auto &obj : objs)
            KStarsData::Instance()->skyComposite()->catalogsComponent()->insertStaticObject(obj);
    }
    else if (const auto entry = FindDialog::filterCategoryEntry(m_category))
    {
        if (entry->catalogBacked)
            FindDialog::loadCatalogObjectsForTypes(m_dbManager, entry->types, searchText);
    }

    m_model->setSkyObjectsList(FindDialog::objectsForCategory(m_category));

    m_sortModel->setFilterFixedString(searchText);
    m_completer->complete();
}

void SkyObjectSearchAdapter::activated(const QModelIndex &index)
{
    QVariant sObj = index.data(SkyObjectListModel::SkyObjectRole);
    auto *object = reinterpret_cast<SkyObject *>(sObj.value<void *>());
    if (object == nullptr)
        return;

    m_lineEdit->setText(object->name());
    Q_EMIT objectSelected(object);
}
