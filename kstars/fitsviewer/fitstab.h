/*
    SPDX-FileCopyrightText: 2012 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "blinklist.h"
#include "fitscommon.h"
#include "fitshistogrameditor.h"
#include "fitsstackmonitor.h"

#include <QElapsedTimer>
#include <QTimer>
#include <QUndoStack>
#include <QSplitter>
#include <QToolBox>
#include <QUrl>
#include <QWidget>
#include "ui_fitsheaderdialog.h"
#include "ui_statform.h"
#include "ui_platesolve.h"
#include "ui_livestacking.h"
#include "ui_catalogobject.h"
#include "ui_catalogobjecttypefilter.h"
#include <QFuture>
#include <QPointer>
#include <QListWidget>
#include <QLabel>
#include <QPushButton>
#include <memory>
#include <KConfigDialog>
#include <QNetworkAccessManager>
#include <QStandardItemModel>

class QFileSystemWatcher;
class FITSHistogramEditor;
class FITSView;
class FITSViewer;
class FITSData;
class FITSStretchUI;
class PlateSolve;

namespace Ekos
{
class StellarSolverProfileEditor;
}

/**
 * @brief The FITSTab class holds information on the current view (drawing area) in addition to the undo/redo stacks
 *  and status of current document (clean or dirty). It also creates the corresponding histogram associated with the
 *  image data that is stored in the FITSView class.
 * @author Jasem Mutlaq
 */
class FITSTab : public QWidget
{
        Q_OBJECT
    public:
        explicit FITSTab(FITSViewer *parent);
        virtual ~FITSTab() override;

        enum
        {
            STAT_WIDTH,
            STAT_HEIGHT,
            STAT_BITPIX,
            STAT_HFR,
            STAT_MIN,
            STAT_MAX,
            STAT_MEAN,
            STAT_MEDIAN,
            STAT_STDDEV
        };

        void clearRecentFITS();
        void selectRecentFITS(int i);
        void loadFile(const QUrl &imageURL, FITSMode mode = FITS_NORMAL, FITSScale filter = FITS_NONE);

        bool loadData(const QSharedPointer<FITSData> &data, FITSMode mode = FITS_NORMAL, FITSScale filter = FITS_NONE);

        // Methods to setup and control blinking--loading a directory of images one-by-one
        // into a single tab.
        /**
         * @brief Makes this a blink tab for the images below topDir. The directories are watched, so new images
         * are added to the list while the tab is open.
         * @param topDir the directory the images were found in
         * @param scan the scan of topDir: the images, in the order they are stepped through, and the directories
         */
        void initBlink(const QString &topDir, const BlinkList::ScanResult &scan);
        const QStringList &blinkFilenames() const
        {
            return m_Blink.files();
        }
        const BlinkList &blinkList() const
        {
            return m_Blink;
        }
        bool isBlinkTab() const
        {
            return !m_BlinkTopDir.isEmpty();
        }
        int blinkUpto() const
        {
            return m_Blink.current();
        };
        /** @brief Makes the file at index the shown one, also in the Blink Files list. */
        void setBlinkUpto(int index);
        /**
         * @brief Scans the blink directories again. New images still being written are left for a later scan.
         * @param ifOlderThanMs if > 0, the scan is skipped when the last one is more recent than this
         * @return true if the list changed (blinkListChanged() is emitted then as well)
         */
        bool rescanBlink(qint64 ifOlderThanMs = 0);
        /** @brief Removes the shown file from the blink list, e.g. after it was moved to the trash. */
        void removeCurrentBlink();
        /** @brief Removes a file from the Recent Images list, e.g. after it was moved to the trash. */
        void forgetRecentFile(const QString &filename);

        /**
         * @brief Initialise Live Stacking processing
         */
        void initStack(const QString &dir, FITSMode mode = FITS_LIVESTACKING, FITSScale filter = FITS_NONE);

        void setTabName(const QString &name)
        {
            m_TabName = name;
        }
        /**
         * @brief Gets the name of this tab, which may be set by the user.
         */
        QString getTabName()
        {
            return m_TabName;
        }

        /**
         * @brief Like tabName, but may include the number of subs stacked in this tab.
         */
        QString getTabTitle() const;

        bool saveImage(const QString &filename);

        inline QUndoStack *getUndoStack()
        {
            return undoStack;
        }
        inline QUrl *getCurrentURL()
        {
            return &currentURL;
        }
        inline const QSharedPointer<FITSView> &getView()
        {
            return m_View;
        }
        inline QPointer<FITSHistogramEditor> getHistogram()
        {
            return m_HistogramEditor;
        }
        inline QPointer<FITSViewer> getViewer()
        {
            return viewer;
        }

        bool saveFile();
        bool saveFileAs();
        void copyFITS();
        void loadFITSHeader();
        void loadCatalogObjects();
        void queriedCatalogObjects();
        void catQueryFailed(const QString text);
        void catReset();
        void catHighlightChanged(const int highlight);
        void catHighlightRow(const int row);
        void headerFITS();
        void histoFITS();
        void statFITS();
        /** @brief Shows or hides the Blink Files panel right of the image (blink tabs only). */
        void setBlinkFilesShown(bool shown);
        bool isBlinkFilesShown() const;

        Q_SCRIPTABLE void setStretchValues(double shadows, double midtones, double highlights);
        Q_SCRIPTABLE void setAutoStretch();

        void setUID(int newID)
        {
            uid = newID;
        }
        int getUID()
        {
            return uid;
        }

        void saveUnsaved();
        void tabPositionUpdated();
        void selectGuideStar();

        QString getPreviewText() const;
        void setPreviewText(const QString &value);
        bool shouldComputeHFR() const;

    public Q_SLOTS:
        void modifyFITSState(bool clean = true, const QUrl &imageURL = QUrl());
        void ZoomIn();
        void ZoomOut();
        void ZoomDefault();
        void displayStats(bool roi = false);
        void extractImage();
        void liveStack();

        /**
         * @brief Start live stacking programmatically, bypassing the UI input fields.
         * Updates the GUI (directory field, Start/Stop button, stats) to reflect the
         * running state and then starts the stacking pipeline with the given parameters.
         */
        void startProgrammatically(const QString &dir, const StackData &params);

        /**
         * @brief Stop live stacking programmatically, updating the GUI button state.
         */
        void stopProgrammatically();

    protected:
        virtual void closeEvent(QCloseEvent *ev) override;

    private:
        bool setupView(FITSMode mode, FITSScale filter);
        // Opens the tool box left of the image on page.
        void openToolPage(QWidget *page);
        // Opens the tool box on page, or closes it if it shows page already. Returns true if it opened.
        bool toggleToolPage(QWidget *page);
        void processData();
        void imageSolved(bool success);

        /** Ask user whether he wants to save changes and save if he do. */

        /// The FITSTools Toolbox
        QPointer<QToolBox> fitsTools;
        /// The Splitter for th FITSTools Toolbox
        QPointer<QSplitter> fitsSplitter;
        /// The FITS Header Panel
        QPointer<QDialog> fitsHeaderDialog;
        Ui::fitsHeaderDialog header;
        /// The Statistics Panel
        QPointer<QDialog> statWidget;
        Ui::statForm stat;
        /// The Live Stacking UI
        QPointer<QDialog> m_LiveStackingWidget;
        Ui::LiveStackingUI m_LiveStackingUI;
        /// Catalog Object UI
        QPointer<QDialog> m_CatalogObjectWidget;
        Ui::CatalogObjectUI m_CatalogObjectUI;
        QPointer<QDialog> m_CatObjTypeFilterDialog;
        Ui::CatalogObjectTypeFilterUI m_CatObjTypeFilterUI;
        /// FITS Histogram
        QPointer<FITSHistogramEditor> m_HistogramEditor;
        QPointer<FITSViewer> viewer;

        QPointer<QListWidget> recentImages;

        /// FITS image object
        QSharedPointer<FITSView> m_View;

        /// History for undo/redo
        QUndoStack *undoStack { nullptr };
        /// FITS File name and path
        QUrl currentURL;

        bool mDirty { false };
        QString previewText;
        int uid { 0 };

        std::unique_ptr<FITSStretchUI> stretchUI;

        // Used for catalog table processing
        typedef enum { CAT_NUM,
                       CAT_CDSPORTAL,
                       CAT_SIMBAD,
                       CAT_NED,
                       CAT_OBJECT,
                       CAT_TYPECODE,
                       CAT_TYPELABEL,
                       CAT_COORDS,
                       CAT_DISTANCE,
                       CAT_MAGNITUDE,
                       CAT_SIZE,
                       CAT_MAX_COLS
                     } CatCols;

        typedef enum { CATTYPE_CODE,
                       CATTYPE_CANDCODE,
                       CATTYPE_LABEL,
                       CATTYPE_DESCRIPTION,
                       CATTYPE_COMMENTS,
                       CATTYPE_MAX_COLS
                     } CatTypeCols;

        void catRowChanged(const QModelIndex &current, const QModelIndex &previous);
        void catCellDoubleClicked(const QModelIndex &index);
        void launchCatTypeFilterDialog();
        void showCatObjNames(bool enabled);
        void launchSimbad(QString name);
        void launchCDS(QString name);
        void launchNED(QString name);
        void initCatalogObject();
        void setupCatObjTypeFilter();
        void initLiveStacking();
        void selectLiveStack(QLineEdit *targetEdit, const QString &title);

        void toggleMultiC();
        void stackDirChanged(const QString &text);
        void launchLiveStackingHelp();
        void launchLiveStackWebcast();
        QString getStackDialogFilters();
        void selectLiveStackMaster(QLineEdit *targetEdit, const QString &title);
        void selectLiveStackAlignSub();
        void applyTypeFilter();
        void checkAllTypeFilter();
        void uncheckAllTypeFilter();
        void typeFilterItemChanged(QTreeWidgetItem *item, int column);
        QPushButton *m_CheckAllButton;
        QPushButton *m_UncheckAllButton;
        int m_CatalogObjectItem { 0 };
        QStandardItemModel m_CatObjModel;

        // Blink: the images stepped through, the directory they come from, the Blink Files list and the
        // watcher that picks up new images.
        void setupBlinkPanel();
        void refreshBlinkPanel();
        void selectBlinkRow();
        void watchBlinkDirs(const QStringList &dirs);
        BlinkList m_Blink;
        QString m_BlinkTopDir;
        QPointer<QWidget> m_BlinkPanel;
        QPointer<QListWidget> m_BlinkFiles;
        QFileSystemWatcher *m_BlinkWatcher { nullptr };
        QTimer m_BlinkRescanTimer;
        QElapsedTimer m_BlinkLastScan;

        QPointer<PlateSolve> m_PlateSolve;

        // Live Stacking
        void plateSolveSub(const double ra, const double dec, const double pixScale, const int index,
                           const int healpix, const StackFrameWeighting &weighting);
        void stackInProgress();
        void alignMasterChosen(const QString &alignMaster);
        void stackUpdateStats(const bool ok, const int sub, const int total, const double meanSNR, const double minSNR,
                              const double maxSNR);
        void updateStackSNR(const double SNR);
        void resetStack(const bool cancelled);
        void saveSettings();
        void initSettings();
        StackData getAllSettings();
        StackPPData getPPSettings();
        void stackMethodChanged(int index);
        void redoPostProcessing();
        void calcSNRChanged();

        int m_LiveStackingItem { 0 };
        QStringList m_liveStackDir;
        QString m_CurrentStackDir;
        QString m_TabName;
        bool m_StackStarted { false };
        bool m_StackCancelled { false };
        int m_StackSubsTotal { 0 };
        int m_StackSubsProcessed { 0 };
        int m_StackSubsFailed { 0 };
        double m_StackMedianHFR { -1.0 };
        int m_StackNumStars { 0 };
        bool m_StackExtendedPlateSolve { false };
        // Last resort, like Align's blind scale pass: solve without the scale hint
        bool m_StackBlindScalePlateSolve { false };
        bool m_StackMultiC { true };
        QString m_StackDefTabName;
        QString m_StackLastFilter;

        // Stack Monitor
        StackMonitor *m_StackMonitor = nullptr;

    Q_SIGNALS:
        void debayerToggled(bool);
        void newStatus(const QString &msg, FITSBar id);
        void changeStatus(bool clean, const QUrl &imageUrl);
        void loaded();
        void updated();
        void failed(const QString &errorMessage);
        /** @brief The user picked the image at index in the Blink Files list. */
        void blinkFileSelected(int index);
        /** @brief The user right-clicked the entry at row of the Blink Files list (globalPos: screen position). */
        void blinkFileContextMenuRequested(int row, const QPoint &globalPos);
        /** @brief A rescan changed the blink list (new, removed or renamed images). */
        void blinkListChanged();
        /** @brief Left (-1) or Right (+1) was pressed in the image view of this blink tab. */
        void blinkStepRequested(int steps);
};
