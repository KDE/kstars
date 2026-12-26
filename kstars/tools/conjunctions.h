/*
    SPDX-FileCopyrightText: 2008 Akarsh Simha <akarshsimha@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later


    Much of the code here is taken from Pablo de Vicente's
    modcalcplanets.h

*/

#pragma once

#include "dms.h"
#include "ui_conjunctions.h"

#include <QFrame>
#include <QFutureWatcher>
#include <QMap>
#include <QMutex>
#include <QPointer>
#include <QString>
#include <QStringList>
#include "skycomponents/typedef.h"
#include <memory>

class QProgressBar;
class QProgressDialog;
class QSortFilterProxyModel;
class QStandardItemModel;

class GeoLocation;
class KSPlanetBase;
class SkyObject;

//FIXME: URGENT! There's a bug when setting max sep to 0!

/**
  * @short Predicts conjunctions using KSConjunct in the background
  */
class ConjunctionsTool : public QFrame, public Ui::ConjunctionsDlg
{
        Q_OBJECT

    public:
        explicit ConjunctionsTool(QWidget *p);
        virtual ~ConjunctionsTool() override;

    public Q_SLOTS:

        void slotLocation();
        void slotCompute();
        void showProgress(int);
        void slotFindObject();
        void setMode(int);
        void slotGoto();
        void slotFilterType(int);
        void slotClear();
        void slotExport();
        void slotFilterReg(const QString &);

    private:
        friend class TestConjunctions;

        /** Tells a worker that has not started yet whether the tool still exists. */
        struct SearchGuard
        {
            QMutex mutex;
            bool toolAlive { true };
        };

        /** One search, kept on the GUI thread while its objects are computed one by one. */
        struct Search
        {
            bool running { false };
            bool canceled { false };
            /// True to compare Object2 with the object chosen in Object1, false to go through names.
            bool singleObject { false };
            /// Objects to compare with Object2.
            QStringList names;
            int next { 0 };
            QString object1Name;
            long double startJD { 0 };
            long double stopJD { 0 };
            dms maxSeparation;
            bool opposition { false };
            QPointer<QProgressDialog> progressDialog;
        };

        /** Looks up the next object on the GUI thread and computes it on a worker thread. */
        void computeNext();
        void finishSearch();

        /**
         * @brief Computes the closest approaches of two objects on a worker thread.
         *
         * It uses no widget: the objects are copies that only this worker uses, and progress
         * reaches the progress bar through a queued connection.
         */
        static QMap<long double, dms> findApproaches(const std::shared_ptr<SearchGuard> &guard, QProgressBar *progressBar,
                SkyObject_s object1, KSPlanetBase_s object2, GeoLocation *geo, dms maxSeparation,
                bool opposition, long double startJD, long double stopJD);

        void showConjunctions(const QMap<long double, dms> &conjunctionlist, const QString &object1,
                              const QString &object2);

        /**
         * @brief setUpConjunctionOpposition
         * @short set up ui for conj./opp.
         */
        void setUpConjunctionOpposition();

        /**
         * @brief mode
         * @short Represents whether the tool looks for conj/opp.
         */
        enum MODE
        {
            CONJUNCTION,
            OPPOSITION
        } mode;

        SkyObject_s Object1;
        KSPlanetBase_s Object2; // Second object is always a planet.
        /// To store the names of Planets vs. values expected by KSPlanetBase::createPlanet()
        QHash<int, QString> pNames;

        /// To store Julian Days corresponding to the row index in the output list widget
        QMap<int, long double> outputJDList;
        GeoLocation *geoPlace { nullptr };
        QStandardItemModel *m_Model { nullptr };
        QSortFilterProxyModel *m_SortModel { nullptr };
        int m_index { 0 };

        Search m_Search;
        std::shared_ptr<SearchGuard> m_SearchGuard { std::make_shared<SearchGuard>() };
        QFutureWatcher<QMap<long double, dms>> m_SearchWatcher;
};
