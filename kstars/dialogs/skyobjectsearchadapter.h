/*
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@openfuture.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "catalogsdb.h"
#include "finddialog.h"

#include <QObject>
#include <QModelIndex>

class QLineEdit;
class QTimer;
class QCompleter;
class QSortFilterProxyModel;
class QAction;
class QMenu;
class SkyObjectListModel;
class SkyObject;

/**
 * @class SkyObjectSearchAdapter
 * Attaches an incremental, debounced sky object name search to an existing
 * QLineEdit via QCompleter. Typing at least 2 characters triggers a 500ms
 * debounced search across all currently known sky objects (stars, solar
 * system bodies, DSOs, etc.), augmented by CatalogsDB for DSOs not yet
 * loaded into memory. Selecting an entry emits objectSelected(). A trailing
 * chevron icon opens a menu to restrict the search to a FindDialog::FilterCategory.
 *
 * Backend search logic and category definitions are shared with FindDialog.
 */
class SkyObjectSearchAdapter : public QObject
{
        Q_OBJECT
    public:
        explicit SkyObjectSearchAdapter(QLineEdit *lineEdit, QObject *parent = nullptr);

    Q_SIGNALS:
        void objectSelected(SkyObject *object);

    private Q_SLOTS:
        void enqueueSearch();
        void filterList();
        void activated(const QModelIndex &index);

    private:
        void buildFilterMenu(QAction *filterAction);

        QLineEdit *m_lineEdit { nullptr };
        SkyObjectListModel *m_model { nullptr };
        QSortFilterProxyModel *m_sortModel { nullptr };
        QCompleter *m_completer { nullptr };
        QTimer *m_timer { nullptr };
        QMenu *m_filterMenu { nullptr };
        FindDialog::FilterCategory m_category { FindDialog::FilterAny };

        // DSO database, mirrors FindDialog owning its own connection
        CatalogsDB::DBManager m_dbManager;

        friend class TestFindDialog;
};
