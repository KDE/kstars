/*
    SPDX-FileCopyrightText: 2012 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "guide.h"

#include "guideadaptor.h"
#include "kstars.h"
#include "ksmessagebox.h"
#include "kstarsdata.h"
#include "ksnotification.h"
#include "opscalibration.h"
#include "opsguide.h"
#include "opsaiconfig.h"
#include "aiguidewizard.h"
#include "aiguideprotocol.h"
#include "opsdither.h"
#include "opsgpg.h"
#include "Options.h"
#include "indi/indiguider.h"
#include "indi/indiadaptiveoptics.h"
#include "auxiliary/QProgressIndicator.h"
#include "ekos/auxiliary/opticaltrainmanager.h"
#include "ekos/auxiliary/profilesettings.h"
#include "ekos/auxiliary/opticaltrainsettings.h"
#include "ekos/auxiliary/darklibrary.h"
#include "externalguide/linguider.h"
#include "externalguide/phd2.h"
#include "fitsviewer/fitsdata.h"
#include "fitsviewer/fitsview.h"
#include "fitsviewer/fitsviewer.h"
#include "internalguide/internalguider.h"
#include "guideview.h"
#include "guidegraph.h"
#include "guidestatewidget.h"
#include "manualpulse.h"
#include "ekos/auxiliary/darkprocessor.h"

#include <KConfigDialog>

#include <QFileDialog>
#include <QMenu>
#include <QAction>
#include <QJsonDocument>
#include <QFile>
#include <QDir>
#include <QStandardPaths>

#include "kspaths.h"

#include <basedevice.h>
#include <ekos_guide_debug.h>

#include "ui_manualdither.h"

#include <random>

#define CAPTURE_TIMEOUT_THRESHOLD 30000

namespace Ekos
{
Guide::Guide() : QWidget()
{
    // #0 Prelude
    internalGuider = new InternalGuider(); // Init Internal Guider always

    KConfigDialog *dialog = new KConfigDialog(this, "guidesettings", Options::self());

    opsGuide = new OpsGuide();  // Initialize sub dialog AFTER main dialog
    KPageWidgetItem *page = dialog->addPage(opsGuide, i18n("Guide"));
    page->setIcon(QIcon::fromTheme("kstars_guides"));
    connect(opsGuide, &OpsGuide::settingsUpdated, this, [this]()
    {
        onSettingsUpdated(Options::guideAlgorithm());
        configurePHD2Camera();
        configSEPMultistarOptions(); // due to changes in 'Guide Setting: Algorithm'
        checkUseGuideHead();
    });

    opsCalibration = new OpsCalibration(internalGuider);
    page = dialog->addPage(opsCalibration, i18n("Calibration"));
    page->setIcon(QIcon::fromTheme("tool-measure"));

    opsDither = new OpsDither();
    page = dialog->addPage(opsDither, i18n("Dither"));
    page->setIcon(QIcon::fromTheme("transform-move"));

    opsGPG = new OpsGPG(internalGuider);
    page = dialog->addPage(opsGPG, i18n("GPG RA Guider"));
    page->setIcon(QIcon::fromTheme("pathshape"));

    opsAIConfig = new OpsAIConfig();
    page = dialog->addPage(opsAIConfig, i18n("AI Guider"));
    page->setIcon(QIcon::fromTheme("tools-wizard"));

    // #1 Setup UI
    setupUi(this);

    // #2 Register DBus
    qRegisterMetaType<Ekos::GuideState>("Ekos::GuideState");
    qDBusRegisterMetaType<Ekos::GuideState>();
    new GuideAdaptor(this);
    QDBusConnection::sessionBus().registerObject("/KStars/Ekos/Guide", this);

    // #3 Init Plots
    initPlots();

    // #4 Init View
    initView();
    internalGuider->setGuideView(m_GuideView);

    // #5 Init Connections
    initConnections();

    // Progress Indicator
    m_ProgressIndicator = new QProgressIndicator(this);
    controlLayout->addWidget(m_ProgressIndicator, 1, 2, 1, 1);

    showFITSViewerB->setIcon(
        QIcon::fromTheme("kstars_fitsviewer"));
    connect(showFITSViewerB, &QPushButton::clicked, this, &Ekos::Guide::showFITSViewer);
    showFITSViewerB->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    guideAutoScaleGraphB->setIcon(
        QIcon::fromTheme("zoom-fit-best"));
    connect(guideAutoScaleGraphB, &QPushButton::clicked, this, &Ekos::Guide::slotAutoScaleGraphs);
    guideAutoScaleGraphB->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    guideSaveDataB->setIcon(
        QIcon::fromTheme("document-save"));
    connect(guideSaveDataB, &QPushButton::clicked, driftGraph, &GuideDriftGraph::exportGuideData);
    guideSaveDataB->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    guideDataClearB->setIcon(
        QIcon::fromTheme("application-exit"));
    connect(guideDataClearB, &QPushButton::clicked, this, &Ekos::Guide::clearGuideGraphs);
    guideDataClearB->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    // These icons seem very hard to read for this button. Just went with +.
    // guideZoomInXB->setIcon(QIcon::fromTheme("zoom-in"));
    guideZoomInXB->setText("+");
    connect(guideZoomInXB, &QPushButton::clicked, driftGraph, &GuideDriftGraph::zoomInX);
    guideZoomInXB->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    // These icons seem very hard to read for this button. Just went with -.
    // guideZoomOutXB->setIcon(QIcon::fromTheme("zoom-out"));
    guideZoomOutXB->setText("-");
    connect(guideZoomOutXB, &QPushButton::clicked, driftGraph, &GuideDriftGraph::zoomOutX);
    guideZoomOutXB->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    // Icons
    focalLengthIcon->setPixmap(QIcon::fromTheme("gnumeric-formulaguru").pixmap(32, 32));
    apertureIcon->setPixmap(QIcon::fromTheme("lensautofix").pixmap(32, 32));
    reducerIcon->setPixmap(QIcon::fromTheme("format-align-vertical-bottom").pixmap(32, 32));
    FOVIcon->setPixmap(QIcon::fromTheme("timeline-use-zone-on").pixmap(32, 32));
    focalRatioIcon->setPixmap(QIcon::fromTheme("node-type-symmetric").pixmap(32, 32));

    // Exposure
    //Should we set the range for the spin box here?
    QList<double> exposureValues;
    exposureValues << 0.001 << 0.002 << 0.005 << 0.01 << 0.02 << 0.05 << 0.1 << 0.2 << 0.5 << 1 << 1.5 << 2 << 2.5 << 3 << 3.5
                   << 4 << 4.5 << 5 << 6 << 7 << 8 << 9
                   << 10 << 15 << 30;
    guideExposure->setRecommendedValues(exposureValues);
    connect(guideExposure, &NonLinearDoubleSpinBox::editingFinished, this, &Ekos::Guide::saveDefaultGuideExposure);

    // Set current guide type
    setGuiderType(-1);

    //This allows the current guideSubframe option to be loaded.
    if(guiderType == GUIDE_PHD2)
    {
        setExternalGuiderBLOBEnabled(!Options::guideSubframe());
    }
    else
    {
        // These only apply to PHD2, so disabling them when using the internal guider.
        opsDither->kcfg_DitherTimeout->setEnabled(false);
        opsDither->kcfg_DitherThreshold->setEnabled(false);
        opsDither->kcfg_DitherMaxIterations->setEnabled(!Options::ditherWithOnePulse());
    }

    // Initialize non guided dithering random generator.
    resetNonGuidedDither();

    //Note:  This is to prevent a button from being called the default button
    //and then executing when the user hits the enter key such as when on a Text Box
    QList<QPushButton *> qButtons = findChildren<QPushButton *>();
    for (auto &button : qButtons)
        button->setAutoDefault(false);

    connect(KStars::Instance(), &KStars::colorSchemeChanged, driftGraph, &GuideDriftGraph::refreshColorScheme);

    m_DarkProcessor = new DarkProcessor(this);
    connect(m_DarkProcessor, &DarkProcessor::newLog, this, &Ekos::Guide::appendLogText);
    connect(m_DarkProcessor, &DarkProcessor::darkFrameCompleted, this, [this](bool completed)
    {
        if (completed != guideDarkFrame->isChecked())
            setDarkFrameEnabled(completed);
        m_GuideView->setProperty("suspended", false);
        if (completed)
        {
            m_GuideView->rescale(ZOOM_KEEP_LEVEL);
            m_GuideView->updateFrame();
        }
        m_GuideView->updateFrame();
        setCaptureComplete();
    });

    m_ManaulPulse = new ManualPulse(this);
    connect(m_ManaulPulse, &ManualPulse::newSinglePulse, this, &Guide::sendSinglePulse);
    connect(manualPulseB, &QPushButton::clicked, this, [this]()
    {
        m_ManaulPulse->reset();
        m_ManaulPulse->show();
    });

    // AI Guider protocol
    m_AIGuideProtocol = new AIGuideProtocol(this);

    connect(m_AIGuideProtocol, &AIGuideProtocol::protocolLog, this, &Guide::newAIGuideLog);
    connect(m_AIGuideProtocol, &AIGuideProtocol::protocolProgress, this, &Guide::newAIGuideProgress);
    connect(m_AIGuideProtocol, &AIGuideProtocol::protocolComplete, this, &Guide::newAIGuideComplete);

    // AI Guider training signals
    connect(m_AIGuideProtocol, &AIGuideProtocol::trainingRequested, this, &Guide::newTrainingData);
    connect(m_AIGuideProtocol, &AIGuideProtocol::trainingProgress, this, &Guide::newAIGuideTrainingProgress);
    connect(m_AIGuideProtocol, &AIGuideProtocol::trainingComplete, this, &Guide::newAIGuideTrainingComplete);
    connect(m_AIGuideProtocol, &AIGuideProtocol::trainingError, this, &Guide::newAIGuideTrainingError);

    loadGlobalSettings();
    connectSettings();

    setupOpticalTrainManager();
}

Guide::~Guide()
{
    delete m_GuiderInstance;
}

void Guide::handleHorizontalPlotSizeChange()
{
    targetPlot->handleHorizontalPlotSizeChange();
    calibrationPlot->xAxis->setScaleRatio(calibrationPlot->yAxis, 1.0);
    calibrationPlot->replot();
}

void Guide::handleVerticalPlotSizeChange()
{
    targetPlot->handleVerticalPlotSizeChange();
    calibrationPlot->yAxis->setScaleRatio(calibrationPlot->xAxis, 1.0);
    calibrationPlot->replot();
}

void Guide::guideAfterMeridianFlip()
{
    //This will clear the tracking box selection
    //The selected guide star is no longer valid due to the flip
    m_GuideView->setTrackingBoxEnabled(false);
    starCenter = QVector3D();

    if (Options::resetGuideCalibration())
        clearCalibration();

    // GPG guide algorithm should be reset on any slew.
    if (guiderType == GUIDE_INTERNAL &&
            (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM))
        m_GuiderInstance->resetGPG();

    guide();
}

void Guide::resizeEvent(QResizeEvent * event)
{
    if (event->oldSize().width() != -1)
    {
        if (event->oldSize().width() != size().width())
            handleHorizontalPlotSizeChange();
        else if (event->oldSize().height() != size().height())
            handleVerticalPlotSizeChange();
    }
    else
    {
        QTimer::singleShot(10, this, &Ekos::Guide::handleHorizontalPlotSizeChange);
    }
}

void Guide::buildTarget()
{
    targetPlot->buildTarget(guiderAccuracyThreshold->value());
}

void Guide::clearGuideGraphs()
{
    driftGraph->clear();
    targetPlot->clear();
}

void Guide::clearCalibrationGraphs()
{
    calibrationPlot->graph(GuideGraph::G_RA)->data()->clear(); //RA out
    calibrationPlot->graph(GuideGraph::G_DEC)->data()->clear(); //RA back
    calibrationPlot->graph(GuideGraph::G_RA_HIGHLIGHT)->data()->clear(); //Backlash
    calibrationPlot->graph(GuideGraph::G_DEC_HIGHLIGHT)->data()->clear(); //DEC out
    calibrationPlot->graph(GuideGraph::G_RA_PULSE)->data()->clear(); //DEC back
    calRALabel->setVisible(false);
    calRAArrow->setVisible(false);
    calDECLabel->setVisible(false);
    calDECArrow->setVisible(false);
    calibrationPlot->replot();
}

void Guide::slotAutoScaleGraphs()
{
    driftGraph->zoomX(defaultXZoomLevel);

    driftGraph->autoScaleGraphs();
    targetPlot->autoScaleGraphs(guiderAccuracyThreshold->value());

    calibrationPlot->rescaleAxes();
    calibrationPlot->yAxis->setScaleRatio(calibrationPlot->xAxis, 1.0);
    calibrationPlot->xAxis->setScaleRatio(calibrationPlot->yAxis, 1.0);
    calibrationPlot->replot();
}

void Guide::guideHistory()
{
    int sliderValue = guideSlider->value();
    latestCheck->setChecked(sliderValue == guideSlider->maximum() - 1 || sliderValue == guideSlider->maximum());
    double ra = driftGraph->graph(GuideGraph::G_RA)->dataMainValue(sliderValue); //Get RA from RA data
    double de = driftGraph->graph(GuideGraph::G_DEC)->dataMainValue(sliderValue); //Get DEC from DEC data
    driftGraph->guideHistory(sliderValue, graphOnLatestPt);

    targetPlot->showPoint(ra, de);
}

void Guide::setLatestGuidePoint(bool isChecked)
{
    graphOnLatestPt = isChecked;
    driftGraph->setLatestGuidePoint(isChecked);
    targetPlot->setLatestGuidePoint(isChecked);

    if(isChecked)
        guideSlider->setValue(guideSlider->maximum());
}

QString Guide::setRecommendedExposureValues(QList<double> values)
{
    guideExposure->setRecommendedValues(values);
    return guideExposure->getRecommendedValuesString();
}

bool Guide::setCamera(ISD::Camera * device)
{
    if (m_Camera && device == m_Camera)
    {
        checkCamera();
        return false;
    }

    if (m_Camera)
        m_Camera->disconnect(this);

    m_Camera = device;

    if (m_Camera)
    {
        connect(m_Camera, &ISD::Camera::Connected, this, [this]()
        {
            controlGroupBox->setEnabled(true);
        });
        connect(m_Camera, &ISD::ConcreteDevice::Disconnected, this, [this]()
        {
            controlGroupBox->setEnabled(false);
        });
    }

    controlGroupBox->setEnabled(m_Camera && m_Camera->isConnected());

    // If camera was reset, return now.
    if (!m_Camera)
        return false;

    if(guiderType != GUIDE_INTERNAL)
        m_Camera->setBLOBEnabled(false);

    checkCamera();
    configurePHD2Camera();

    // In case we are recovering from a crash and capture is pending, process it immediately.
    if (captureTimeout.isActive() && m_State >= Ekos::GUIDE_CAPTURE)
        QTimer::singleShot(100, this, &Guide::processCaptureTimeout);

    return true;
}

void Guide::configurePHD2Camera()
{
    //Maybe something like this can be done for Linguider?
    //But for now, Linguider doesn't support INDI Cameras
    if(guiderType != GUIDE_PHD2)
        return;
    //This prevents a crash if phd2guider is null
    if(!phd2Guider)
        return;
    //This way it doesn't check if the equipment isn't connected yet.
    //It will check again when the equipment is connected.
    if(!phd2Guider->isConnected())
        return;
    //This way it doesn't check if the equipment List has not been received yet.
    //It will ask for the list.  When the list is received it will check again.
    if(phd2Guider->getCurrentCamera().isEmpty())
    {
        phd2Guider->requestCurrentEquipmentUpdate();
        return;
    }

    //this checks to see if a CCD in the list matches the name of PHD2's camera
    ISD::Camera *ccdMatch = nullptr;
    QString currentPHD2CameraName = "None";
    if(m_Camera && phd2Guider->getCurrentCamera().contains(m_Camera->getDeviceName()))
    {
        ccdMatch = m_Camera;
        currentPHD2CameraName = (phd2Guider->getCurrentCamera());
    }

    //If this method gives the same result as last time, no need to update the Camera info again.
    //That way the user doesn't see a ton of messages printing about the PHD2 external camera.
    //But lets make sure the blob is set correctly every time.
    if(m_LastPHD2CameraName == currentPHD2CameraName)
    {
        setExternalGuiderBLOBEnabled(!guideSubframe->isChecked());
        return;
    }

    //This means that a Guide Camera was connected before but it changed.
    if(m_Camera)
        setExternalGuiderBLOBEnabled(false);

    //Updating the currentCCD
    m_Camera = ccdMatch;

    //This updates the last camera name for the next time it is checked.
    m_LastPHD2CameraName = currentPHD2CameraName;

    m_LastPHD2MountName = phd2Guider->getCurrentMount();

    //This sets a boolean that allows you to tell if the PHD2 camera is in Ekos
    phd2Guider->setCurrentCameraIsNotInEkos(m_Camera == nullptr);

    if(phd2Guider->isCurrentCameraNotInEkos())
    {
        appendLogText(
            i18n("PHD2's current camera: %1, is not connected to Ekos.  The PHD2 Guide Star Image will be received, but the full external guide frames cannot.",
                 phd2Guider->getCurrentCamera()));
        guideSubframe->setEnabled(false);
        //We don't want to actually change the user's subFrame Setting for when a camera really is connected, just check the box to tell the user.
        disconnect(guideSubframe, &QCheckBox::toggled, this, &Ekos::Guide::setSubFrameEnabled);
        guideSubframe->setChecked(true);
        return;
    }

    appendLogText(
        i18n("PHD2's current camera: %1, is connected to Ekos.  You can select whether to use the full external guide frames or just receive the PHD2 Guide Star Image using the SubFrame checkbox.",
             phd2Guider->getCurrentCamera()));
    guideSubframe->setEnabled(true);
    connect(guideSubframe, &QCheckBox::toggled, this, &Ekos::Guide::setSubFrameEnabled);
    guideSubframe->setChecked(guideSubframe->isChecked());
}

bool Guide::setMount(ISD::Mount * device)
{
    if (m_Mount && m_Mount == device)
    {
        syncTelescopeInfo();
        return false;
    }

    if (m_Mount)
        m_Mount->disconnect(this);

    m_Mount = device;
    syncTelescopeInfo();
    return true;
}

QString Guide::camera()
{
    if (m_Camera)
        return m_Camera->getDeviceName();

    return QString();
}

void Guide::checkCamera()
{
    // Do NOT perform checks when the camera is capturing as this may result
    // in signals/slots getting disconnected.
    if (!m_Camera || guiderType != GUIDE_INTERNAL)
        return;

    switch (m_State)
    {
        // Not busy, camera change is OK
        case GUIDE_IDLE:
        case GUIDE_ABORTED:
        case GUIDE_CONNECTED:
        case GUIDE_DISCONNECTED:
        case GUIDE_CALIBRATION_ERROR:
            break;

        // Busy, camera change is not OK
        case GUIDE_CAPTURE:
        case GUIDE_LOOPING:
        case GUIDE_DARK:
        case GUIDE_SUBFRAME:
        case GUIDE_STAR_SELECT:
        case GUIDE_CALIBRATING:
        case GUIDE_CALIBRATION_SUCCESS:
        case GUIDE_GUIDING:
        case GUIDE_SUSPENDED:
        case GUIDE_REACQUIRE:
        case GUIDE_DITHERING:
        case GUIDE_MANUAL_DITHERING:
        case GUIDE_DITHERING_ERROR:
        case GUIDE_DITHERING_SUCCESS:
        case GUIDE_DITHERING_SETTLE:
            return;
    }

    checkUseGuideHead();

    auto targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    if (!targetChip)
    {
        qCCritical(KSTARS_EKOS_GUIDE) << "Failed to retrieve active guide chip in camera";
        return;
    }

    if (targetChip->isCapturing())
        return;

    if (guiderType != GUIDE_INTERNAL)
    {
        syncCameraInfo();
        return;
    }

    connect(m_Camera, &ISD::Camera::propertyUpdated, this, &Ekos::Guide::updateProperty, Qt::UniqueConnection);
    connect(m_Camera, &ISD::Camera::newExposureValue, this, &Ekos::Guide::checkExposureValue, Qt::UniqueConnection);

    syncCameraInfo();
}

void Ekos::Guide::checkUseGuideHead()
{
    if (m_Camera == nullptr)
        return;

    if (m_Camera->hasGuideHead() && Options::useGuideHead())
        useGuideHead = true;
    else
        useGuideHead = false;
    // guiding option only enabled if camera has a dedicated guiding chip
    opsGuide->kcfg_UseGuideHead->setEnabled(m_Camera->hasGuideHead());
}

void Guide::syncCameraInfo()
{
    if (!m_Camera)
        return;

    auto nvp = m_Camera->getNumber(useGuideHead ? "GUIDER_INFO" : "CCD_INFO");

    if (nvp)
    {
        auto np = nvp.findWidgetByName("CCD_PIXEL_SIZE_X");
        if (np)
            ccdPixelSizeX = np->getValue();

        np = nvp.findWidgetByName( "CCD_PIXEL_SIZE_Y");
        if (np)
            ccdPixelSizeY = np->getValue();

        np = nvp.findWidgetByName("CCD_PIXEL_SIZE_Y");
        if (np)
            ccdPixelSizeY = np->getValue();
    }

    updateGuideParams();
}

void Guide::syncTelescopeInfo()
{
    if (m_Mount == nullptr || m_Mount->isConnected() == false)
        return;

    updateGuideParams();
}

void Guide::updateGuideParams()
{
    if (m_Camera == nullptr)
        return;

    checkUseGuideHead();

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);

    if (targetChip == nullptr)
    {
        appendLogText(i18n("Connection to the guide camera is lost."));
        return;
    }

    if (targetChip->getFrameType() != FRAME_LIGHT)
        return;

    if(guiderType == GUIDE_INTERNAL)
        guideBinning->setEnabled(targetChip->canBin());

    int subBinX = 1, subBinY = 1;
    if (targetChip->canBin())
    {
        int maxBinX, maxBinY;

        targetChip->getBinning(&subBinX, &subBinY);
        targetChip->getMaxBin(&maxBinX, &maxBinY);

        //override with stored guide bin index, if within the range of possible bin modes
        if( guideBinIndex >= 0 && guideBinIndex < maxBinX && guideBinIndex < maxBinY )
        {
            subBinX = guideBinIndex + 1;
            subBinY = guideBinIndex + 1;
        }

        guideBinIndex = subBinX - 1;

        guideBinning->blockSignals(true);

        guideBinning->clear();
        for (int i = 1; i <= maxBinX; i++)
            guideBinning->addItem(QString("%1x%2").arg(i).arg(i));

        // If we have a saved binning from optical train settings, apply it now
        // that the combo is populated. This handles the case where setAllSettings()
        // ran before the camera connected and the combo was still empty.
        auto savedBinning = m_Settings["guideBinning"];
        if (savedBinning.isValid())
        {
            int idx = guideBinning->findText(savedBinning.toString());
            if (idx >= 0)
            {
                guideBinIndex = idx;
                subBinX = idx + 1;
                subBinY = idx + 1;
            }
        }

        guideBinning->setCurrentIndex( guideBinIndex );

        guideBinning->blockSignals(false);

        // setAllSettings() (per-train restore) skips syncing this combo to Options when
        // it runs before the camera connects, since the combo is still empty and its
        // currentIndex() would be -1 (see the comment above) — it never gets a second
        // chance once the real value is restored here, signals blocked. Close that gap
        // directly so the global Options mirror doesn't stay stale relative to the
        // per-train binning actually in use. Guarded on change to avoid redundant writes
        // on every reconnect.
        if (Options::guideBinning() != guideBinning->currentText())
            Options::setGuideBinning(guideBinning->currentText());
    }

    // If frame setting does not exist, create a new one.
    if (frameSettings.contains(targetChip) == false)
    {
        int x, y, w, h;
        if (targetChip->getFrame(&x, &y, &w, &h))
        {
            if (w > 0 && h > 0)
            {
                int minX, maxX, minY, maxY, minW, maxW, minH, maxH;
                targetChip->getFrameMinMax(&minX, &maxX, &minY, &maxY, &minW, &maxW, &minH, &maxH);
                // SEP MultiStar always uses the full frame (Subframe means local star search there).
                auto subframed = guideSubframe->isChecked() &&
                                 !(guiderType == GUIDE_INTERNAL && internalGuider->SEPMultiStarEnabled());

                QVariantMap settings;

                settings["x"]    = subframed ? x : minX;
                settings["y"]    = subframed ? y : minY;
                settings["w"]    = subframed ? w : maxW;
                settings["h"]    = subframed ? h : maxH;
                settings["binx"] = subBinX;
                settings["biny"] = subBinY;
                // The chip size these settings belong to, see checkGuideChipFrameLimits()
                settings["maxw"] = maxW;
                settings["maxh"] = maxH;

                frameSettings[targetChip] = settings;
            }
        }
    }
    // Otherwise update existing map
    else
    {
        QVariantMap settings = frameSettings[targetChip];
        settings["binx"] = subBinX;
        settings["biny"] = subBinY;
        frameSettings[targetChip] = settings;
    }

    if (ccdPixelSizeX != -1 && ccdPixelSizeY != -1 && m_FocalLength > 0)
    {
        auto effectiveFocaLength = m_Reducer * m_FocalLength;
        m_GuiderInstance->setGuiderParams(ccdPixelSizeX, ccdPixelSizeY, m_Aperture, effectiveFocaLength);
        if (internalGuider)
        {
            // The guide camera a calibration belongs to: device, chip and its full (unbinned) size
            int minX, maxX, minY, maxY, minW, maxW = 0, minH, maxH = 0;
            targetChip->getFrameMinMax(&minX, &maxX, &minY, &maxY, &minW, &maxW, &minH, &maxH);
            internalGuider->setGuideCamera(m_Camera->getDeviceName() + (useGuideHead ? QString(" (guide head)") : QString()),
                                           maxW, maxH);
        }
        checkCalibrationOptics();
        Q_EMIT guideChipUpdated(targetChip);

        int x, y, w, h;
        if (targetChip->getFrame(&x, &y, &w, &h))
        {
            m_GuiderInstance->setFrameParams(x, y, w, h, subBinX, subBinY);
        }

        l_Focal->setText(QString("%1mm").arg(m_FocalLength, 0, 'f', 0));
        if (m_Aperture > 0)
            l_Aperture->setText(QString("%1mm").arg(m_Aperture, 0, 'f', 0));
        // FIXME is there a way to know aperture?
        else
            l_Aperture->setText("DSLR");
        l_Reducer->setText(QString("%1x").arg(QString::number(m_Reducer, 'f', 2)));

        if (m_FocalRatio > 0)
            l_FbyD->setText(QString("F/%1").arg(m_FocalRatio, 0, 'f', 1));
        else if (m_Aperture > 0)
            l_FbyD->setText(QString("F/%1").arg(m_FocalLength / m_Aperture, 0, 'f', 1));

        // Pixel scale in arcsec/pixel
        pixScaleX = 206264.8062470963552 * ccdPixelSizeX / 1000.0 / effectiveFocaLength;
        pixScaleY = 206264.8062470963552 * ccdPixelSizeY / 1000.0 / effectiveFocaLength;

        // FOV in arcmin
        double fov_w = (w * pixScaleX) / 60.0;
        double fov_h = (h * pixScaleY) / 60.0;

        l_FOV->setText(QString("%1' x %2'").arg(QString::number(fov_w, 'f', 1), QString::number(fov_h, 'f', 1)));
    }

    // Gain Check
    if (m_Camera->hasGain())
    {
        double min, max, step, value;
        m_Camera->getGainMinMaxStep(&min, &max, &step);

        // Allow the possibility of no gain value at all.
        guideGainSpecialValue = min - step;
        guideGain->setRange(guideGainSpecialValue, max);
        guideGain->setSpecialValueText(i18n("--"));
        guideGain->setEnabled(true);
        guideGain->setSingleStep(step);
        m_Camera->getGain(&value);

        auto gain = m_Settings["guideGain"];
        // Set the custom gain if we have one
        // otherwise it will not have an effect.
        if (gain.isValid())
            TargetCustomGainValue = gain.toDouble();
        if (TargetCustomGainValue > 0)
            guideGain->setValue(TargetCustomGainValue);
        else
            guideGain->setValue(guideGainSpecialValue);

        guideGain->setReadOnly(m_Camera->getGainPermission() == IP_RO);

        connect(guideGain, &QDoubleSpinBox::editingFinished, this, [this]()
        {
            if (guideGain->value() > guideGainSpecialValue)
            {
                TargetCustomGainValue = guideGain->value();
                // Apply gain immediately if streaming is active
                if (m_StreamingGuide && m_Camera && m_Camera->hasGain())
                    m_Camera->setGain(guideGain->value());
            }
        });
    }
    else
        guideGain->setEnabled(false);
}

bool Guide::setGuider(ISD::Guider * device)
{
    if (guiderType != GUIDE_INTERNAL || (m_Guider && device == m_Guider))
        return false;

    if (m_Guider)
        m_Guider->disconnect(this);

    m_Guider = device;

    if (m_Guider)
    {
        connect(m_Guider, &ISD::ConcreteDevice::Connected, this, [this]()
        {
            guideB->setEnabled(true);
        });
        connect(m_Guider, &ISD::ConcreteDevice::Disconnected, this, [this]()
        {
            guideB->setEnabled(false);
        });
    }

    guideB->setEnabled(m_Guider && m_Guider->isConnected());
    return true;
}

bool Guide::setAdaptiveOptics(ISD::AdaptiveOptics * device)
{
    if (guiderType != GUIDE_INTERNAL || (m_AO && device == m_AO))
        return false;

    if (m_AO)
        m_AO->disconnect(this);

    // FIXME AO are not yet utilized property in Guide module
    m_AO = device;
    return true;
}

QString Guide::guider()
{
    if (guiderType != GUIDE_INTERNAL || m_Guider == nullptr)
        return QString();

    return m_Guider->getDeviceName();
}

bool Guide::capture()
{
    // Only capture if we're not already capturing.
    //
    // This is necessary due to the possibility of multiple asynchronous actions in the guider.
    // It would be better to have a synchronous guider, but that is not the current guider.
    //
    // One situation I'm seeing this fire is with the internal guider, using GPG,
    // set to suspend guiding during focus, when focus has been completed and guiding moves
    // back from suspended to guiding. Here's why:
    // During focus, even though guiding is suspended and not sending guide pulses, it still
    // captures images and compute guide offsets and send those offset values to gpg
    // (see setCaptureComple() case GUIDE_SUSPENDED). When focus completes, guiding moves from
    // suspended back to guiding--resume() gets called (from the focuser connected through the
    // manager) which calls InternalGuider::resume() which emits frameCaptureRequested() which
    // calls Guide::capture().  So, there would likely be a call to capture() while the previous
    // gpg-induced capture is still running (above setCaptureComplete case GUIDE_SUSPENDED).
    // I'm leaving this behavior in the code, as this seems like an ok solution.
    //
    // Similarly, this duplicate capturing can happen during ordinary guiding and dithering. Guiding
    // captures, then receives an image. Around the same time capture receives an image and decides it's
    // time to dither (guiding hasn't yet processed the image it received). For whatever reason, guiding
    // does the dither processing first (say it's one-pulse-dither and it's done quickly, and emits the
    // signal that generates the dither pulses). Then the previous guide processing happens, and it
    // completes and sends out its guide pulses followed by a signal to recapture. Then the dither settle
    // happens and it tries to recapture after its settle time completes.
    if (guiderType == GUIDE_INTERNAL && captureTimeout.isActive() && captureTimeout.remainingTime() > 0)
    {
        qCDebug(KSTARS_EKOS_GUIDE) << "Internal guider skipping capture, already running with remaining seconds =" <<
                                   captureTimeout.remainingTime() / 1000.0;
        return false;
    }

    buildOperationStack(GUIDE_CAPTURE);

    return executeOperationStack();
}

bool Guide::captureOneFrame()
{
    // In streaming guide mode, frames are delivered continuously by the camera's stream pipeline.
    // There is nothing to "capture" — just return true so the operation stack completes normally.
    if (m_StreamingGuide)
        return true;

    captureTimeout.stop();

    if (m_Camera == nullptr)
        return false;

    if (m_Camera->isConnected() == false)
    {
        appendLogText(i18n("Error: lost connection to camera."));
        return false;
    }

    double seqExpose = guideExposure->value();

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);

    prepareCapture(targetChip);

    m_GuideView->setBaseSize(guideWidget->size());
    setBusy(true);

    // Check if we have a valid frame setting
    if (frameSettings.contains(targetChip))
    {
        QVariantMap settings = frameSettings[targetChip];
        targetChip->setFrame(settings["x"].toInt(), settings["y"].toInt(), settings["w"].toInt(),
                             settings["h"].toInt());
        targetChip->setBinning(settings["binx"].toInt(), settings["biny"].toInt());
    }

    qCDebug(KSTARS_EKOS_GUIDE) << "Capturing frame...";

    double finalExposure = seqExpose;

    // Increase exposure for calibration frame if we need auto-select a star
    // To increase chances we detect one.
    if (operationStack.contains(GUIDE_STAR_SELECT) && guideAutoStar->isChecked() &&
            !((guiderType == GUIDE_INTERNAL) && internalGuider->SEPMultiStarEnabled()))
        finalExposure *= 3;

    // Prevent flicker when processing dark frame by suspending updates
    m_GuideView->setProperty("suspended", operationStack.contains(GUIDE_DARK));

    // Timeout is exposure duration + timeout threshold in seconds
    captureTimeout.start(finalExposure * 1000 + CAPTURE_TIMEOUT_THRESHOLD);

    targetChip->capture(finalExposure);

    return true;
}

bool Guide::startGuideStreaming()
{
    if (!m_Camera || !m_Camera->hasVideoStream())
        return false;

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    if (!targetChip)
        return false;

    // Set chip to guide mode so the stream frames are routed through the guide pipeline
    // (ISD::Camera::processStream detects FITS_GUIDE and uses the latest-frame-wins dispatch)
    targetChip->setCaptureMode(FITS_GUIDE);
    targetChip->setFrameType(FRAME_LIGHT);
    targetChip->setCaptureFilter(FITS_NONE);

    // Apply streaming exposure time from the guide exposure control
    m_Camera->setStreamExposure(guideExposure->value());

    // Apply frame, binning and gain from the guide module settings so the driver
    // uses the correct values even if another module changed them previously.
    // This mirrors what captureOneFrame() does for single-frame captures.
    if (frameSettings.contains(targetChip))
    {
        QVariantMap settings = frameSettings[targetChip];
        targetChip->setFrame(settings["x"].toInt(), settings["y"].toInt(),
                             settings["w"].toInt(), settings["h"].toInt());
        int binIndex = settings["binx"].toInt();
        targetChip->setBinning(binIndex, binIndex);
    }
    else
    {
        // No frame settings yet — apply binning from the guide UI at minimum
        int binIndex = guideBinning->currentIndex() + 1;
        targetChip->setBinning(binIndex, binIndex);
    }

    // Apply gain if applicable
    if (m_Camera->hasGain() && guideGain->isEnabled() && guideGain->value() > guideGainSpecialValue)
        m_Camera->setGain(guideGain->value());

    // Apply the stream bit depth selected in the guide UI (saved per optical train).
    // guideStreamMode: index 1 = 16-bit (full depth), index 2 = 8-bit.
    const int streamDepth = (guideStreamMode->currentIndex() == 1) ? 1 : 0; // 1 = 16-bit, 0 = 8-bit
    m_Camera->setStreamDepth(streamDepth);

    if (!m_Camera->setVideoStreamEnabled(true))
    {
        qCWarning(KSTARS_EKOS_GUIDE) << "startGuideStreaming: failed to enable video stream";
        return false;
    }

    // Re-apply stream exposure after enabling — some drivers set their own
    // exposure from FPS when the stream starts, overriding our earlier setting.
    m_Camera->setStreamExposure(guideExposure->value());

    m_StreamingGuide = true;

    // Allow the per-frame dark/defect-map lookup to run again for this streaming session.
    m_streamDarkUnavailable = false;

    // Tell the internal guider not to request captures after pulses — frames arrive continuously
    if (guiderType == GUIDE_INTERNAL)
        internalGuider->setStreamingMode(true);

    appendLogText(i18n("Guide streaming started."));
    qCDebug(KSTARS_EKOS_GUIDE) << "Guide streaming started, exposure=" << guideExposure->value() << "s";
    return true;
}

void Guide::stopGuideStreaming()
{
    if (!m_StreamingGuide || !m_Camera)
        return;

    m_Camera->setVideoStreamEnabled(false);
    m_StreamingGuide = false;

    // Cancel any in-flight pulse gate so it doesn't fire after streaming stops.
    m_streamingPulseGuard.stop();

    // Restore single-capture mode in the internal guider
    if (guiderType == GUIDE_INTERNAL)
        internalGuider->setStreamingMode(false);

    appendLogText(i18n("Guide streaming stopped."));
    qCDebug(KSTARS_EKOS_GUIDE) << "Guide streaming stopped";
}

void Guide::prepareCapture(ISD::CameraChip * targetChip)
{
    targetChip->setBatchMode(false);
    targetChip->setCaptureMode(FITS_GUIDE);
    targetChip->setFrameType(FRAME_LIGHT);
    targetChip->setCaptureFilter(FITS_NONE);
    m_Camera->setEncodingFormat("FITS");

    // Set gain if applicable
    if (m_Camera->hasGain() && guideGain->isEnabled() && guideGain->value() > guideGainSpecialValue)
        m_Camera->setGain(guideGain->value());
}

void Guide::abortExposure()
{
    if (m_Camera && guiderType == GUIDE_INTERNAL)
    {
        captureTimeout.stop();
        m_PulseTimer.stop();
        ISD::CameraChip *targetChip =
            m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
        if (targetChip->isCapturing())
        {
            qCDebug(KSTARS_EKOS_GUIDE) << "Aborting guide capture";
            targetChip->abortExposure();
        }
    }
}

bool Guide::abort()
{
    if (m_Camera && guiderType == GUIDE_INTERNAL)
    {
        captureTimeout.stop();
        m_PulseTimer.stop();

        // Stop streaming if we were in streaming guide mode
        if (m_StreamingGuide)
            stopGuideStreaming();

        ISD::CameraChip *targetChip =
            m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
        if (targetChip->isCapturing())
            targetChip->abortExposure();
    }

    manualDitherB->setEnabled(false);

    setBusy(false);

    switch (m_State)
    {
        case GUIDE_IDLE:
        case GUIDE_CONNECTED:
        case GUIDE_DISCONNECTED:
            break;

        case GUIDE_CALIBRATING:
        case GUIDE_DITHERING:
        case GUIDE_DITHERING_SETTLE:
        case GUIDE_STAR_SELECT:
        case GUIDE_CAPTURE:
        case GUIDE_GUIDING:
        case GUIDE_LOOPING:
        // Also abort from the active guiding sub-states, otherwise the internal guider is
        // left in that state. In particular, stopping while reacquiring left state at
        // GUIDE_REACQUIRE, so the next guide() hit InternalGuider::guide()'s early return
        // (state >= GUIDE_GUIDING -> processGuiding()) and never started a fresh capture —
        // "no new frame" until a manual Capture/Loop reset the state.
        case GUIDE_REACQUIRE:
        case GUIDE_SUSPENDED:
        case GUIDE_MANUAL_DITHERING:
            // Persist the periodic-error period length learned during this session before stopping.
            saveGPGPeriod();
            m_GuiderInstance->abort();
            break;

        default:
            break;
    }

    return true;
}

void Guide::setBusy(bool enable)
{
    if (enable && m_ProgressIndicator->isAnimated())
        return;

    if (enable)
    {
        connect(m_Camera, &ISD::Camera::newImage, this, &Ekos::Guide::processData, Qt::UniqueConnection);

        clearCalibrationB->setEnabled(false);
        guideB->setEnabled(false);
        captureB->setEnabled(false);
        loopB->setEnabled(false);
        guideDarkFrame->setEnabled(false);
        // With SEP MultiStar, Subframe only switches the local star search, which may change while busy.
        guideSubframe->setEnabled(guiderType == GUIDE_INTERNAL && internalGuider->SEPMultiStarEnabled());
        guideAutoStar->setEnabled(false);
        // Stream mode (depth) cannot be changed mid-session; the stream must be
        // (re)started to apply a new depth. Lock it while busy.
        guideStreamMode->setEnabled(false);
        stopB->setEnabled(true);
        // Optical Train
        opticalTrainCombo->setEnabled(false);
        trainB->setEnabled(false);

        // Lock the AI Guider options while AI guiding is active (mirrors Focus locking its ops pages),
        // so weights / prediction gain can't be changed mid-run.
        const bool aiSelected = (Options::rAGuidePulseAlgorithm() == OpsGuide::AI_ALGORITHM ||
                                 Options::dECGuidePulseAlgorithm() == (OpsGuide::AI_ALGORITHM - 1));
        if (aiSelected && opsAIConfig)
            opsAIConfig->aiGroupBox->setEnabled(false);

        m_ProgressIndicator->startAnimation();
    }
    else
    {
        if(guiderType != GUIDE_LINGUIDER)
        {
            captureB->setEnabled(true);
            loopB->setEnabled(true);
        }

        switch (guiderType)
        {
            case GUIDE_INTERNAL:
                guideDarkFrame->setEnabled(true);
                guideAutoStar->setEnabled(!internalGuider->SEPMultiStarEnabled()); // cf. configSEPMultistarOptions()
                if(m_Camera)
                    guideSubframe->setEnabled(true); // cf. configSEPMultistarOptions()
                break;
            case GUIDE_PHD2:
                guideSubframe->setEnabled(!phd2Guider->isCurrentCameraNotInEkos());
                break;
            default:
                // do nothing
                break;
        }

        if (calibrationComplete ||
                ((guiderType == GUIDE_INTERNAL) &&
                 Options::reuseGuideCalibration() &&
                 !Options::serializedCalibration().isEmpty()))
            clearCalibrationB->setEnabled(true);
        guideB->setEnabled(true);
        stopB->setEnabled(false);
        guideStreamMode->setEnabled(true);
        m_ProgressIndicator->stopAnimation();

        // Optical Train
        opticalTrainCombo->setEnabled(true);
        trainB->setEnabled(true);

        // Re-enable the AI Guider options (unconditionally, in case the algorithm changed mid-session).
        if (opsAIConfig)
            opsAIConfig->aiGroupBox->setEnabled(true);

        disconnect(m_Camera, &ISD::Camera::newImage, this, &Ekos::Guide::processData);
        connect(m_GuideView.get(), &FITSView::trackingStarSelected, this, &Ekos::Guide::setTrackingStar, Qt::UniqueConnection);
    }
}

void Guide::processCaptureTimeout()
{
    // Don't restart if we've since been suspended.
    if (m_State == GUIDE_SUSPENDED)
    {
        appendLogText(i18n("Exposure timeout, but suspended. Ignoring..."));
        return;
    }

    auto restartExposure = [&]()
    {
        appendLogText(i18n("Exposure timeout. Restarting exposure..."));
        m_Camera->setEncodingFormat("FITS");
        ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
        targetChip->abortExposure();
        prepareCapture(targetChip);
        connect(m_Camera, &ISD::Camera::newImage, this, &Ekos::Guide::processData, Qt::UniqueConnection);
        connect(m_Camera, &ISD::Camera::propertyUpdated, this, &Ekos::Guide::updateProperty, Qt::UniqueConnection);
        connect(m_Camera, &ISD::Camera::newExposureValue, this, &Ekos::Guide::checkExposureValue, Qt::UniqueConnection);
        targetChip->capture(guideExposure->value());
        captureTimeout.start(guideExposure->value() * 1000 + CAPTURE_TIMEOUT_THRESHOLD);
    };

    m_CaptureTimeoutCounter++;

    if (m_Camera == nullptr)
        return;

    if (m_DeviceRestartCounter >= 3)
    {
        m_CaptureTimeoutCounter = 0;
        m_DeviceRestartCounter = 0;
        if (m_State == GUIDE_GUIDING)
            appendLogText(i18n("Exposure timeout. Aborting Autoguide."));
        else if (m_State == GUIDE_DITHERING)
            appendLogText(i18n("Exposure timeout. Aborting Dithering."));
        else if (m_State == GUIDE_CALIBRATING)
            appendLogText(i18n("Exposure timeout. Aborting Calibration."));

        captureTimeout.stop();
        m_PendingFailInfo = GuideInterface::FailInfo();
        m_PendingFailInfo.reason = GuideFailReason::CaptureTimeout;
        abort();
        return;
    }

    if (m_CaptureTimeoutCounter > 3)
    {
        appendLogText(i18n("Exposure timeout. Too many. Restarting driver."));
        QString camera = m_Camera->getDeviceName();
        QString via = m_Guider ? m_Guider->getDeviceName() : "";
        ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
        QVariantMap settings = frameSettings[targetChip];
        Q_EMIT driverTimedout(camera);
        QTimer::singleShot(5000, this, [guard = QPointer<Guide>(this), camera, settings]()
        {
            if (!guard)
                return;
            guard->m_DeviceRestartCounter++;
            guard->reconnectDriver(camera, settings);
        });
        return;
    }
    else
        restartExposure();
}

void Guide::reconnectDriver(const QString &camera, QVariantMap settings)
{
    if (m_Camera && m_Camera->getDeviceName() == camera)
    {
        // Set state to IDLE so that checkCamera is processed since it will not process GUIDE_GUIDING state.
        Ekos::GuideState currentState = m_State;
        m_State = GUIDE_IDLE;
        checkCamera();
        // Restore state to last state.
        m_State = currentState;

        if (guiderType == GUIDE_INTERNAL)
        {
            // Reset the frame settings to the restarted camera once again before capture.
            ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
            frameSettings[targetChip] = settings;
            // restart capture
            m_CaptureTimeoutCounter = 0;
            captureOneFrame();
        }

        return;
    }

    // Guard against infinite retry when camera was removed during driver restart
    if (m_DeviceRestartCounter >= 3)
    {
        appendLogText(i18n("Failed to reconnect camera after driver restart."));
        m_PendingFailInfo = GuideInterface::FailInfo();
        m_PendingFailInfo.reason = GuideFailReason::CameraLost;
        abort();
        return;
    }

    QTimer::singleShot(5000, this, [guard = QPointer<Guide>(this), camera, settings]()
    {
        if (!guard)
            return;
        guard->reconnectDriver(camera, settings);
    });
}

void Guide::processData(const QSharedPointer<FITSData> &data)
{
    // In streaming guide mode, only discard frames during the post-dither settle phase —
    // that is purely time-based and no frame processing is needed.
    // Active dithering states (GUIDE_DITHERING, GUIDE_MANUAL_DITHERING) must let frames
    // through so that setCaptureComplete() can call m_GuiderInstance->dither() for each
    // convergence iteration.  Rate-limiting during individual pulses is handled by the
    // m_streamingPulseGuard check below.
    if (m_StreamingGuide && m_State == GUIDE_DITHERING_SETTLE)
        return;

    // In streaming mode, discard frames that arrive while a guide pulse is still in-flight.
    // Without this gate every stream frame immediately triggers another guide correction
    // before the previous pulse has finished executing, causing rapid-fire overlapping
    // pulses that drive oscillations.  The m_streamingPulseGuard timer is started by
    // sendMultiPulse() / sendSinglePulse() and expires after the pulse duration + margin.
    if (m_StreamingGuide && m_streamingPulseGuard.isActive())
    {
        qCDebug(KSTARS_EKOS_GUIDE) << "Streaming: discarding frame while pulse guard is active ("
                                   << m_streamingPulseGuard.remainingTime() << "ms remaining)";
        return;
    }

    // Re-entrancy guard: StellarSolver::extract() spins a nested QEventLoop while
    // detecting stars.  If streaming is active a queued newImage signal can fire
    // inside that loop and call processData() a second time before the first guide
    // cycle has finished.  The second call would emit newAxisDelta with uninitialised
    // values, causing QCustomPlot to crash with qRound(inf).  Drop the re-entrant
    // call silently — the "latest-frame-wins" logic in processStream() already
    // ensures we never fall behind on the most current frame.
    if (m_isProcessingFrame)
        return;
    m_isProcessingFrame = true;
    auto frameGuard = qScopeGuard([this] { m_isProcessingFrame = false; });

    // Guard against the case where the camera driver was removed/restarted and a
    // newImage signal was already queued in the event loop before m_Camera was set
    // to nullptr.  Dereferencing a null m_Camera causes SIGSEGV at the primaryChip
    // offset inside ISD::Camera.
    if (!m_Camera)
        return;

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    if (targetChip->getCaptureMode() != FITS_GUIDE)
    {
        if (data)
        {
            QString blobInfo = QString("{Device: %1 Property: %2 Element: %3 Chip: %4}").arg(data->property("device").toString())
                               .arg(data->property("blobVector").toString())
                               .arg(data->property("blobElement").toString())
                               .arg(data->property("chip").toInt());

            qCWarning(KSTARS_EKOS_GUIDE) << blobInfo << "Ignoring Received FITS as it has the wrong capture mode" <<
                                         targetChip->getCaptureMode();
        }

        return;
    }

    // The camera works again, so earlier driver restarts no longer count toward giving up
    captureTimeout.stop();
    m_CaptureTimeoutCounter = 0;
    m_DeviceRestartCounter = 0;

    // Streaming guide has no single-capture lifecycle, so the GUIDE_DARK operation step
    // is skipped (see buildOperationStack). Apply the master dark / defect map here,
    // synchronously and BEFORE the frame is loaded into the view or handed to the guider,
    // so the live view, the guider's star detection, and any saved guide image all use the
    // same corrected buffer. Inline (not the async denoise()) so it is ready before
    // setCaptureComplete() runs the solver, and to avoid re-entrancy with the streaming
    // newImage dispatch.
    if (m_StreamingGuide && guideDarkFrame->isChecked() && data && !m_streamDarkUnavailable)
    {
        uint16_t offsetX = 0, offsetY = 0;
        if (frameSettings.contains(targetChip))
        {
            QVariantMap settings = frameSettings[targetChip];
            if (settings["x"].isValid() && settings["y"].isValid() &&
                    settings["binx"].isValid() && settings["biny"].isValid())
            {
                offsetX = settings["x"].toInt() / settings["binx"].toInt();
                offsetY = settings["y"].toInt() / settings["biny"].toInt();
            }
        }

        const int trainID = OpticalTrainManager::Instance()->id(opticalTrainCombo->currentText());
        if (!m_DarkProcessor->denoiseSynchronous(trainID, targetChip, data,
                guideExposure->value(), offsetX, offsetY))
            // No matching dark/defect map — stop retrying so we don't repeat the lookup
            // and log message on every incoming stream frame. Reset when streaming
            // restarts or the dark checkbox is toggled.
            m_streamDarkUnavailable = true;
    }

    if (data && (!guideShowFrame->isEnabled() || guideShowFrame->isChecked()))
    {
        m_GuideView->loadData(data);
        m_ImageData = data;
    }
    else
        m_ImageData.reset();

    if (guiderType == GUIDE_INTERNAL)
        internalGuider->setImageData(m_ImageData);

    // qCDebug(KSTARS_EKOS_GUIDE) << "Received guide frame.";

    int subBinX = 1, subBinY = 1;
    targetChip->getBinning(&subBinX, &subBinY);

    if (starCenter.x() == 0 && starCenter.y() == 0)
    {
        int x = 0, y = 0, w = 0, h = 0;

        if (frameSettings.contains(targetChip))
        {
            QVariantMap settings = frameSettings[targetChip];
            x                    = settings["x"].toInt();
            y                    = settings["y"].toInt();
            w                    = settings["w"].toInt();
            h                    = settings["h"].toInt();
        }
        else
            targetChip->getFrame(&x, &y, &w, &h);

        starCenter.setX(w / (2 * subBinX));
        starCenter.setY(h / (2 * subBinY));
        starCenter.setZ(subBinX);
    }

    syncTrackingBoxPosition();
    // qCDebug(KSTARS_EKOS_GUIDE) << "Tracking box position synched.";

    setCaptureComplete();
    // qCDebug(KSTARS_EKOS_GUIDE) << "Capture complete.";

}

void Guide::setCaptureComplete()
{
    if (!m_GuideView.isNull())
        m_GuideView->clearNeighbors();

    DarkLibrary::Instance()->disconnect(this);

    if (operationStack.isEmpty() == false)
    {
        executeOperationStack();
        return;
    }

    qCDebug(KSTARS_EKOS_GUIDE) << "Capture complete, state=" << getGuideStatusString(m_State);
    switch (m_State)
    {
        case GUIDE_IDLE:
        case GUIDE_ABORTED:
        case GUIDE_CONNECTED:
        case GUIDE_DISCONNECTED:
        case GUIDE_CALIBRATION_SUCCESS:
        case GUIDE_CALIBRATION_ERROR:
        case GUIDE_DITHERING_ERROR:
            setBusy(false);
            break;

        case GUIDE_CAPTURE:
            qCDebug(KSTARS_EKOS_GUIDE) << "Guiding capture complete.";
            m_State = GUIDE_IDLE;
            Q_EMIT newStatus(m_State);
            setBusy(false);
            break;

        case GUIDE_LOOPING:
            capture();
            break;

        case GUIDE_CALIBRATING:
            m_GuiderInstance->calibrate();
            break;

        case GUIDE_GUIDING:
            if (guiderType == GUIDE_INTERNAL)
            {
                // only the internal guider needs a guide command after each captured frame
                m_GuiderInstance->guide();
            }
            break;

        case GUIDE_DITHERING:
            m_GuiderInstance->dither(Options::ditherPixels());
            break;

        // Feature only of internal guider
        case GUIDE_MANUAL_DITHERING:
            dynamic_cast<InternalGuider*>(m_GuiderInstance)->processManualDithering();
            break;

        case GUIDE_REACQUIRE:
            m_GuiderInstance->reacquire();
            break;

        case GUIDE_DITHERING_SETTLE:
            if (Options::ditherNoGuiding())
                return;
            // Do nothing
            break;

        case GUIDE_SUSPENDED:
            if (guiderType == GUIDE_INTERNAL &&
                    (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM))
                m_GuiderInstance->guide();
            break;

        default:
            break;
    }

    // A suspend, abort or dither can arrive while this frame's stars are detected (nested event loop),
    // and the search may still have drawn the boxes blue afterwards. Repaint now, because newImage and
    // newStarPixmap below copy the view (EkosLive, Ekos summary).
    if (m_State != GUIDE_GUIDING && !m_GuideView.isNull() && m_GuideView->localSearchUsed())
    {
        m_GuideView->setLocalSearchUsed(false);
        m_GuideView->updateFrame(true);
    }

    Q_EMIT newImage(m_GuideView);
    Q_EMIT newStarPixmap(m_GuideView->getTrackingBoxPixmap(10));
}

void Guide::appendLogText(const QString &text)
{
    m_LogText.insert(0, i18nc("log entry; %1 is the date, %2 is the text", "%1 %2",
                              KStarsData::Instance()->lt().toString("yyyy-MM-ddThh:mm:ss"), text));

    qCInfo(KSTARS_EKOS_GUIDE) << text;

    Q_EMIT newLog(text);
}

void Guide::clearLog()
{
    m_LogText.clear();
    Q_EMIT newLog(QString());
}

void Guide::setDECSwap(bool enable)
{
    if (m_Guider == nullptr || m_GuiderInstance == nullptr)
        return;

    if (guiderType == GUIDE_INTERNAL)
    {
        dynamic_cast<InternalGuider *>(m_GuiderInstance)->setDECSwap(enable);
        m_Guider->setDECSwap(enable);
    }
}

bool Guide::sendMultiPulse(GuideDirection ra_dir, int ra_msecs, GuideDirection dec_dir, int dec_msecs,
                           CaptureAfterPulses followWithCapture)
{
    if (m_Guider == nullptr || (ra_dir == NO_DIR && dec_dir == NO_DIR))
        return false;

    // Suppress individual direction pulses when the user has disabled them.
    // The gmath layer may still produce directional pulses even if the axis
    // checkbox is on but the specific +/- direction is off, so we guard here.
    if (ra_dir == RA_INC_DIR && !Options::eastRAGuideEnabled())
    {
        ra_dir = NO_DIR;
        ra_msecs = 0;
    }
    else if (ra_dir == RA_DEC_DIR && !Options::westRAGuideEnabled())
    {
        ra_dir = NO_DIR;
        ra_msecs = 0;
    }
    if (dec_dir == DEC_INC_DIR && !Options::northDECGuideEnabled())
    {
        dec_dir = NO_DIR;
        dec_msecs = 0;
    }
    else if (dec_dir == DEC_DEC_DIR && !Options::southDECGuideEnabled())
    {
        dec_dir = NO_DIR;
        dec_msecs = 0;
    }

    // If both directions were suppressed, bail out.
    if (ra_dir == NO_DIR && dec_dir == NO_DIR)
        return true;

    if (m_AIFreeDrift)
    {
        appendLogText(i18n("AI Free Drift active. Suppressed multi-pulse (RA: %1ms, DEC: %2ms).", ra_msecs, dec_msecs));

        if (followWithCapture == StartCaptureAfterPulses)
        {
            auto ms = std::max(ra_msecs, dec_msecs) + 100;
            auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);
            m_PulseTimer.start(delay);
        }
        else if (m_StreamingGuide)
        {
            auto ms = std::max(ra_msecs, dec_msecs) + 100;
            auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);
            m_streamingPulseGuard.start(delay);
        }
        return true;
    }

    if (followWithCapture == StartCaptureAfterPulses)
    {
        // Delay next capture by user-configurable delay.
        // If user delay is zero, delay by the pulse length plus 100 milliseconds before next capture.
        auto ms = std::max(ra_msecs, dec_msecs) + 100;
        auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);

        m_PulseTimer.start(delay);
    }
    else if (m_StreamingGuide)
    {
        // In streaming mode frames keep arriving continuously, so we must gate them
        // while the mount is still responding to this pulse.  Without this guard every
        // stream frame would immediately trigger another guide correction, causing the
        // rapid-fire overlapping pulses that produce oscillations.
        // The gate duration is the longer of the two pulse lengths plus a small
        // propagation margin, floored by the user's guide delay setting.
        // (Calibration never streams — see Guide::calibrate() — so this only ever gates
        // closed-loop correction pulses.)
        auto ms = std::max(ra_msecs, dec_msecs) + 100;
        auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);
        qCDebug(KSTARS_EKOS_GUIDE) << "Streaming pulse guard started for" << delay << "ms";
        m_streamingPulseGuard.start(delay);
    }

    return m_Guider->doPulse(ra_dir, ra_msecs, dec_dir, dec_msecs);
}

bool Guide::sendSinglePulse(GuideDirection dir, int msecs, CaptureAfterPulses followWithCapture)
{
    if (m_Guider == nullptr || dir == NO_DIR)
        return false;

    // Suppress the pulse if its direction has been disabled by the user. The switches limit guiding corrections:
    // calibration measures all four directions, as PHD2 does with its DEC guide mode, and hung before when a
    // direction was off, e.g. DEC guiding north only.
    const bool calibrating = m_State == GUIDE_CALIBRATING;
    const bool disabled = !calibrating &&
                          ((dir == RA_INC_DIR && !Options::eastRAGuideEnabled()) ||
                           (dir == RA_DEC_DIR && !Options::westRAGuideEnabled()) ||
                           (dir == DEC_INC_DIR && !Options::northDECGuideEnabled()) ||
                           (dir == DEC_DEC_DIR && !Options::southDECGuideEnabled()));

    // A suppressed pulse still requests the next frame where a sent one would, or the caller waits for it forever
    if (disabled || m_AIFreeDrift)
    {
        if (m_AIFreeDrift)
            appendLogText(i18n("AI Free Drift active. Suppressed single pulse (%1ms).", msecs));
        else
            qCDebug(KSTARS_EKOS_GUIDE) << "Suppressed single pulse" << dir << msecs << "ms: its direction is disabled";

        if (followWithCapture == StartCaptureAfterPulses)
        {
            auto ms = msecs + 100;
            auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);
            m_PulseTimer.start(delay);
        }
        else if (m_StreamingGuide && followWithCapture == DontCaptureAfterPulses)
        {
            auto ms = msecs + 100;
            auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);
            m_streamingPulseGuard.start(delay);
        }
        // DarkGuidePulse: no capture, no stream gate — just a between-frame prediction.
        return true;
    }

    if (followWithCapture == StartCaptureAfterPulses)
    {
        // Delay next capture by user-configurable delay.
        // If user delay is zero, delay by the pulse length plus 100 milliseconds before next capture.
        auto ms = msecs + 100;
        auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);

        m_PulseTimer.start(delay);
    }
    else if (m_StreamingGuide && followWithCapture == DontCaptureAfterPulses)
    {
        // Same pulse-in-flight gate as sendMultiPulse() above — correction pulses only.
        // (Calibration never streams — see Guide::calibrate() — so this only gates the
        // closed-loop guiding correction pulses.)
        auto ms = msecs + 100;
        auto delay = std::max(static_cast<int>(guideDelay->value() * 1000), ms);
        qCDebug(KSTARS_EKOS_GUIDE) << "Streaming pulse guard started for" << delay << "ms (single pulse)";
        m_streamingPulseGuard.start(delay);
    }
    // DarkGuidePulse falls through: send the prediction without gating the stream, so the next
    // real frame is still processed (dark guiding stays usable in streaming, e.g. long exposures).

    return m_Guider->doPulse(dir, msecs);
}

bool Guide::calibrate()
{
    // A new run: the reasons of an earlier failure no longer apply
    clearFailInfo();

    // Set status to idle and let the operations change it as they get executed
    m_State = GUIDE_IDLE;
    qCDebug(KSTARS_EKOS_GUIDE) << "Calibrating...";
    Q_EMIT newStatus(m_State);

    if (guiderType == GUIDE_INTERNAL)
    {
        if (!m_Camera)
        {
            KSNotification::error(i18n("No camera detected. Check camera in optical trains."));
            return false;
        }

        if (!m_Guider)
        {
            KSNotification::error(i18n("No guider detected. Check guide-via in optical trains."));
            return false;
        }

        auto targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);

        if (frameSettings.contains(targetChip))
        {
            targetChip->resetFrame();
            int x, y, w, h;
            targetChip->getFrame(&x, &y, &w, &h);
            QVariantMap settings      = frameSettings[targetChip];
            settings["x"]             = x;
            settings["y"]             = y;
            settings["w"]             = w;
            settings["h"]             = h;
            frameSettings[targetChip] = settings;

            subFramed = false;
        }
    }

    // Calibration must always run in single-frame mode. It is frame-driven and issues one pulse
    // per frame, expecting each measurement to reflect a completed, settled pulse. Streaming
    // delivers frames continuously with no pulse-to-frame synchronization, so the star is still
    // moving (and smearing) when the next frame is measured, corrupting the per-step drift and
    // tripping the "double the pulse" escalation. Stop any active stream here, before the
    // operation stack is built, so the single-frame capture path (and the correct dark/subframe
    // handling in buildOperationStack) is used throughout. Streaming is (re)started on entry to
    // GUIDE_GUIDING if the user enabled it.
    if (guiderType == GUIDE_INTERNAL && m_StreamingGuide)
        stopGuideStreaming();

    buildOperationStack(GUIDE_CALIBRATING);

    executeOperationStack();

    if (m_Camera && m_Guider)
    {
        qCDebug(KSTARS_EKOS_GUIDE) << "Starting calibration using camera:" << m_Camera->getDeviceName() << "via" <<
                                   m_Guider->getDeviceName();
    }

    return true;
}

bool Guide::guide()
{
    // A new run: the reasons of an earlier failure no longer apply
    clearFailInfo();

    // A calibration made with other optics (e.g. after a guide camera resolution change during guiding) is
    // not used: clearing it here makes the run below calibrate first.
    checkCalibrationOptics();
    // A saved calibration that doesn't fit is reported by InternalGuider::restoreCalibration() when this run
    // calibrates, no early warning any more
    m_SavedCalibrationCheckTimer.stop();

    auto executeGuide = [this]()
    {
        if(guiderType != GUIDE_PHD2)
        {
            if (calibrationComplete == false && !m_AIFreeDrift)
            {
                calibrate();
                return;
            }
        }

        m_GuiderInstance->guide();

        //If PHD2 gets a Guide command and it is looping, it will accept a lock position
        //but if it was not looping it will ignore the lock position and do an auto star automatically
        //This is not the default behavior in Ekos if auto star is not selected.
        //This gets around that by noting the position of the tracking box, and enforcing it after the state switches to guide.
        if(!guideAutoStar->isChecked())
        {
            if(guiderType == GUIDE_PHD2 && m_GuideView->isTrackingBoxEnabled())
            {
                double x = starCenter.x();
                double y = starCenter.y();

                if(!m_ImageData.isNull())
                {
                    if(m_ImageData->width() > 50)
                    {
                        guideConnect = connect(this, &Guide::newStatus, this, [this, x, y](Ekos::GuideState newState)
                        {
                            if(newState == GUIDE_GUIDING)
                            {
                                phd2Guider->setLockPosition(x, y);
                                disconnect(guideConnect);
                            }
                        });
                    }
                }
            }
        }
    };

    if (m_MountStatus == ISD::Mount::MOUNT_PARKED)
    {
        KSMessageBox::Instance()->sorry(i18n("The mount is parked. Unpark to start guiding."));
        return false;
    }

    executeGuide();
    return true;
}

bool Guide::dither()
{
    if (Options::ditherNoGuiding() && m_State == GUIDE_IDLE)
    {
        nonGuidedDither();
        return true;
    }

    if (m_State == GUIDE_DITHERING || m_State == GUIDE_DITHERING_SETTLE)
        return true;

    //This adds a dither text item to the graph where dithering occurred.
    double time = guideTimer.elapsed() / 1000.0;
    QCPItemText *ditherLabel = new QCPItemText(driftGraph);
    ditherLabel->setPositionAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    ditherLabel->position->setType(QCPItemPosition::ptPlotCoords);
    ditherLabel->position->setCoords(time, 1.5);
    ditherLabel->setColor(Qt::white);
    ditherLabel->setBrush(Qt::NoBrush);
    ditherLabel->setPen(Qt::NoPen);
    ditherLabel->setText("Dither");
    ditherLabel->setFont(QFont(font().family(), 10));

    // Internal guider, multi-pulse dither: drive the dither iterations through
    // setCaptureComplete(), which calls InternalGuider::dither() once per delivered frame
    // while in GUIDE_DITHERING (see the frame-routing note in processData()).
    //
    // Single-frame mode needs an explicit capture() to deliver that first frame. Streaming
    // mode does NOT: frames arrive continuously, so setStatus(GUIDE_DITHERING) alone lets the
    // next stream frame kick off the first iteration.
    //
    // Crucially, do NOT call InternalGuider::dither() synchronously here in streaming mode.
    // This slot is invoked from the capture module's dither request, which can be dispatched
    // inside the nested QEventLoop that StellarSolver::extract() spins while a stream frame is
    // being processed (findStars runs inline on the GUI thread when the pool is busy). A
    // synchronous dither() -> findLocalStarPosition() -> FITSData::findStars() would then wait
    // on the star-detection QFuture of the very frame being processed one level down the same
    // stack — a self-join deadlock that freezes the GUI (observed with normal dither; one-pulse
    // dither is unaffected because it never runs findStars). Deferring keeps the dither's star
    // detection at the top level of the next frame instead.
    if (guiderType == GUIDE_INTERNAL && !Options::ditherWithOnePulse())
    {
        if (m_State != GUIDE_GUIDING && !m_StreamingGuide)
            capture();

        setStatus(GUIDE_DITHERING);

        return true;
    }
    else
        return m_GuiderInstance->dither(Options::ditherPixels());
}

bool Guide::suspend()
{
    if (m_State == GUIDE_SUSPENDED)
        return true;
    else if (m_State >= GUIDE_CAPTURE)
        return m_GuiderInstance->suspend();
    else
        return false;
}

bool Guide::resume()
{
    if (m_State == GUIDE_GUIDING)
        return true;
    else if (m_State == GUIDE_SUSPENDED)
        return m_GuiderInstance->resume();
    else
        return false;
}

void Guide::setCaptureStatus(CaptureState newState)
{
    switch (newState)
    {
        case CAPTURE_DITHERING:
            dither();
            break;
        case CAPTURE_IDLE:
        case CAPTURE_ABORTED:
            // We need to reset the non guided dithering status every time a new capture task is started (and not for every single capture).
            // The non dithering logic is a bit convoluted and controlled by the Capture module,
            // which calls Guide::setCaptureStatus(CAPTURE_DITHERING) when it wants guide to dither.
            // It actually calls newStatus(CAPTURE_DITHERING) in Capture::checkDithering(), but manager.cpp in Manager::connectModules() connects that to Guide::setCaptureStatus()).
            // So the only way to reset the non guided dithering prior to a new capture task is to put it here, when the Capture status moves to IDLE or ABORTED state.
            resetNonGuidedDither();
            break;
        default:
            break;
    }
}

void Guide::setPierSide(ISD::Mount::PierSide newSide)
{
    m_LastPierSide = newSide;
    m_GuiderInstance->setPierSide(newSide);

    // If pier side changes in internal guider
    // and calibration was already done
    // then let's swap
    if (guiderType == GUIDE_INTERNAL &&
            m_State != GUIDE_GUIDING &&
            m_State != GUIDE_CALIBRATING &&
            calibrationComplete)
    {
        // Couldn't restore an old calibration if we call clearCalibration().
        if (Options::reuseGuideCalibration())
            calibrationComplete = false;
        else
        {
            clearCalibration();
            appendLogText(i18n("Pier side change detected. Clearing calibration."));
        }
    }
}

void Guide::setMountStatus(ISD::Mount::Status newState)
{
    m_MountStatus = newState;

    if (newState == ISD::Mount::MOUNT_PARKING || newState == ISD::Mount::MOUNT_SLEWING)
    {
        // reset the calibration if "Always reset calibration" is selected and the mount moves
        if (Options::resetGuideCalibration())
        {
            appendLogText(i18n("Mount is moving. Resetting calibration..."));
            clearCalibration();
        }
        else if (Options::reuseGuideCalibration() && (guiderType == GUIDE_INTERNAL))
        {
            // It will restore it with the reused one, and this way it reselects a guide star.
            calibrationComplete = false;
        }
        // GPG guide algorithm should be reset on any slew.
        if (guiderType == GUIDE_INTERNAL &&
                (Options::rAGuidePulseAlgorithm() == OpsGuide::GPG_ALGORITHM))
            m_GuiderInstance->resetGPG();

        // If we're guiding, and the mount either slews or parks, then we abort.
        if (m_State == GUIDE_GUIDING || m_State == GUIDE_DITHERING)
        {
            if (newState == ISD::Mount::MOUNT_PARKING)
                appendLogText(i18n("Mount is parking. Aborting guide..."));
            else
                appendLogText(i18n("Mount is slewing. Aborting guide..."));

            abort();
        }
    }
    else if ((newState == ISD::Mount::MOUNT_IDLE || newState == ISD::Mount::MOUNT_ERROR) &&
             (m_State == GUIDE_GUIDING || m_State == GUIDE_DITHERING))
    {
        // The mount stopped tracking (or reported an error) on its own while guiding was active.
        // Guide corrections are relative pulses on top of tracking, so they cannot compensate for
        // tracking being off--the guide star will run away at the sidereal rate. Loudly warn instead
        // of silently escalating pulses, since the underlying cause is a mount/driver problem, not guiding.
        const QString message = (newState == ISD::Mount::MOUNT_ERROR)
                                ? i18n("Mount reports an error while guiding is active. Guide corrections may not reach the mount.")
                                : i18n("Mount has stopped tracking while guiding is active. Guide corrections cannot compensate for lost tracking.");
        appendLogText(message);
        KSNotification::event(QLatin1String("GuideFailed"), message, KSNotification::Guide, KSNotification::Alert);
    }

    if (guiderType != GUIDE_INTERNAL)
        return;

    switch (newState)
    {
        case ISD::Mount::MOUNT_SLEWING:
        case ISD::Mount::MOUNT_PARKING:
        case ISD::Mount::MOUNT_MOVING:
            captureB->setEnabled(false);
            loopB->setEnabled(false);
            clearCalibrationB->setEnabled(false);
            manualPulseB->setEnabled(false);
            break;

        default:
            if (m_ProgressIndicator->isAnimated() == false)
            {
                captureB->setEnabled(true);
                loopB->setEnabled(true);
                clearCalibrationB->setEnabled(true);
                manualPulseB->setEnabled(true);
            }
    }
}

void Guide::setMountCoords(const SkyPoint &position, ISD::Mount::PierSide pierSide, const dms &ha)
{
    Q_UNUSED(ha);
    // Track the live pier side from the mount coordinate stream (fires continuously while the mount
    // is connected), not only from pierSideChanged (which fires just on a change). This makes the
    // calibration's baseline pier side reliably known for checkCalibrationRotation()'s flip detection.
    if (pierSide != ISD::Mount::PIER_UNKNOWN)
        m_LastPierSide = pierSide;
    m_GuiderInstance->setMountCoords(position, pierSide);
    m_ManaulPulse->setMountCoords(position);
}

void Guide::setExposure(double value)
{
    guideExposure->setValue(value);
}

void Guide::setSubFrameEnabled(bool enable)
{
    if (guideSubframe->isChecked() != enable)
        guideSubframe->setChecked(enable);
    if(guiderType == GUIDE_PHD2)
        setExternalGuiderBLOBEnabled(!enable);

    // SEP MultiStar never subframes the camera. There the option switches the local star search,
    // which takes effect with the next frame and may change while guiding.
    if (guiderType == GUIDE_INTERNAL && internalGuider->SEPMultiStarEnabled())
    {
        internalGuider->setMultiStarLocalSearch(enable);
        return;
    }

    // When subframe is disabled, immediately reset frameSettings to full frame
    // so the next stream start uses the correct dimensions without needing
    // an extra stop/start cycle.
    if (!enable && guiderType == GUIDE_INTERNAL)
        resetGuideChipFrame();
}

void Guide::resetGuideChipFrame()
{
    if (!m_Camera)
        return;

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    if (targetChip)
    {
        targetChip->resetFrame();
        int x, y, w, h;
        targetChip->getFrame(&x, &y, &w, &h);

        QVariantMap settings      = frameSettings[targetChip];
        settings["x"]             = x;
        settings["y"]             = y;
        settings["w"]             = w;
        settings["h"]             = h;
        frameSettings[targetChip] = settings;

        subFramed = false;
    }
}

void Guide::setAutoStarEnabled(bool enable)
{
    if(guiderType == GUIDE_INTERNAL)
        guideAutoStar->setChecked(enable);
}

void Guide::clearCalibration()
{
    calibrationComplete = false;
    m_CalibrationOpticsMismatch.clear();
    m_SavedCalibrationOpticsMismatch.clear();
    // Drop the rotation baseline; it will be re-established when the next calibration completes.
    m_CalibrationPA = -1000.0;
    m_CalibrationPierSide = ISD::Mount::PIER_UNKNOWN;
    if (m_GuiderInstance->clearCalibration())
    {
        clearCalibrationB->setEnabled(false);
        appendLogText(i18n("Calibration is cleared."));
    }


}

void Guide::checkCalibrationRotation(double orientation, double ra, double dec, double pixscale)
{
    Q_UNUSED(ra)
    Q_UNUSED(dec)
    Q_UNUSED(pixscale)

    // Track the latest plate-solved field orientation so a freshly completed
    // calibration can adopt it as its baseline (see GUIDE_CALIBRATION_SUCCESS).
    m_LastSolvedPA = orientation;

    // Applies to any guider that reports calibration completion. clearCalibration() invalidates the
    // internal guider's stored calibration or, for PHD2, sends clear_calibration so PHD2 recalibrates
    // on the next guide start. calibrationComplete (checked below) is only ever set for guiders that
    // emit GUIDE_CALIBRATION_SUCCESS, so other guider types are simply never triggered.

    // Feature is opt-in and only relevant once a calibration exists.
    if (!Options::resetGuideCalibrationOnRotation() || !calibrationComplete)
        return;

    // Never disturb an active session.
    if (m_State == GUIDE_GUIDING || m_State == GUIDE_CALIBRATING || m_State == GUIDE_DITHERING)
        return;

    // Establish the baseline on the first solve after a calibration.
    if (m_CalibrationPA < -900.0)
    {
        m_CalibrationPA = orientation;
        m_CalibrationPierSide = m_LastPierSide;
        return;
    }

    // A meridian flip is a pier-side change, NOT a field rotation. Detect it by the actual pier side
    // (robust for both "preserve rotator angle" and "preserve position angle" policies, unlike a PA
    // magnitude test). Calibration validity across a flip is owned by the pier-side / reuse-across-
    // meridian path (setPierSide), so don't clear here. Re-baseline to the new side so a genuine
    // rotation AFTER the flip (e.g. a small rotator correction) is still detected on that side.
    if (m_LastPierSide != ISD::Mount::PIER_UNKNOWN &&
            m_CalibrationPierSide != ISD::Mount::PIER_UNKNOWN &&
            m_LastPierSide != m_CalibrationPierSide)
    {
        m_CalibrationPA = orientation;
        m_CalibrationPierSide = m_LastPierSide;
        return;
    }

    // Same pier side: any change in the plate-solved position angle beyond the noise floor is a real
    // field rotation (electronic rotator or manual). Normalise the signed difference to (-180, 180].
    double delta = orientation - m_CalibrationPA;
    while (delta > 180.0)
        delta -= 360.0;
    while (delta <= -180.0)
        delta += 360.0;
    if (delta < 0)
        delta = -delta;

    // Fallback meridian-flip guard: a change near 180° is a field flip, which is owned by the
    // pier-side / reuse-across-meridian path. The pier-side check above is the primary detector, but
    // it can only fire when the pier side is known both at calibration and now. When it is not (mount
    // does not report pier side, or it was unknown at calibration time), this guard still prevents a
    // flip from being mistaken for a rotation. Genuine rotations that degrade guiding are well below
    // this; a small rotation coincident with a flip is negligible and inseparable from PA alone.
    if (delta > 160.0)
        return;

    if (delta >= Options::guideCalibrationRotationThreshold())
    {
        appendLogText(i18n("Field rotated %1° since guide calibration. Clearing calibration.",
                           QString::number(delta, 'f', 1)));
        // clearCalibration() resets the baseline; the next calibration re-baselines.
        clearCalibration();
    }
}

void Guide::reloadAIWeights()
{
    InternalGuider *ig = dynamic_cast<InternalGuider *>(m_GuiderInstance);
    if (!ig)
    {
        qCWarning(KSTARS_EKOS_GUIDE) << "AI weight hot-reload requires the Internal Guider.";
        return;
    }
    ig->reloadAIWeights();
    // Success/failure is already logged by cgmath::reloadAIWeights() via qCWarning + newLog().
}

void Guide::setStatus(Ekos::GuideState newState)
{
    if (newState == m_State)
    {
        // pass through the aborted state
        if (newState == GUIDE_ABORTED)
            Q_EMIT newStatus(m_State);
        return;
    }

    // Blue guide star boxes only belong to guiding frames found by the local star search.
    if (newState != GUIDE_GUIDING && !m_GuideView.isNull())
        m_GuideView->setLocalSearchUsed(false);

    GuideState previousState = m_State;

    // ignore connection states to avoid overwriting guiding activity states
    if (newState != GUIDE_CONNECTED && newState != GUIDE_DISCONNECTED)
    {
        m_State = newState;
        Q_EMIT newStatus(m_State);
    }

    // A failure is an error state with a reason; Stop and other aborts come without one. A guider that aborts from
    // an inactive state reports Idle.
    switch (newState)
    {
        case GUIDE_CALIBRATION_ERROR:
        case GUIDE_ABORTED:
        case GUIDE_DITHERING_ERROR:
        case GUIDE_IDLE:
        {
            const auto info = takeFailInfo();
            if (info.reason != GuideFailReason::None)
                recordFailure(info, newState);
            break;
        }
        case GUIDE_CALIBRATION_SUCCESS:
        case GUIDE_GUIDING:
            // E.g. PHD2 found its lost star again
            clearFailInfo();
            break;
        default:
            break;
    }

    switch (newState)
    {
        case GUIDE_CONNECTED:
            appendLogText(i18n("External guider connected."));
            externalConnectB->setEnabled(false);
            externalDisconnectB->setEnabled(true);
            clearCalibrationB->setEnabled(true);

            if(guiderType == GUIDE_PHD2)
            {
                configurePHD2Camera();
                setExternalGuiderBLOBEnabled(!guideSubframe->isChecked());
                setBusy(isGuiderActive(previousState));
            }
            else
            {
                guideB->setEnabled(true);
            }
            break;

        case GUIDE_DISCONNECTED:
            appendLogText(i18n("External guider disconnected."));
            setBusy(false); //This needs to come before caputureB since it will set it to enabled again.
            externalConnectB->setEnabled(true);
            externalDisconnectB->setEnabled(false);
            clearCalibrationB->setEnabled(false);
            guideB->setEnabled(false);
            captureB->setEnabled(false);
            loopB->setEnabled(false);
            guideAutoStar->setEnabled(false);
            guideSquareSize->setEnabled(false);
            //setExternalGuiderBLOBEnabled(true);
#ifdef Q_OS_MACOS
            repaint(); //This is a band-aid for a bug in QT 5.10.0
#endif
            break;

        case GUIDE_CALIBRATION_SUCCESS:
            appendLogText(i18n("Calibration completed."));
            manualPulseB->setEnabled(true);
            calibrationComplete = true;
            m_CalibrationOpticsMismatch.clear();
            m_SavedCalibrationOpticsMismatch.clear();
            // Remember the field orientation and pier side this calibration was measured at, so a
            // later rotation (electronic or manual) can be detected and the calibration invalidated.
            m_CalibrationPA = m_LastSolvedPA;
            m_CalibrationPierSide = m_LastPierSide;

            if(guiderType !=
                    GUIDE_PHD2) //PHD2 will take care of this.  If this command is executed for PHD2, it might start guiding when it is first connected, if the calibration was completed already.
                guide();
            break;

        case GUIDE_IDLE:
            setBusy(false);
            manualDitherB->setEnabled(false);
            manualPulseB->setEnabled(true);
            break;

        case GUIDE_CALIBRATION_ERROR:
            // Stop streaming if it was running for calibration (or guiding).
            if (m_StreamingGuide)
                stopGuideStreaming();
            setBusy(false);
            manualDitherB->setEnabled(false);
            manualPulseB->setEnabled(true);
            break;

        case GUIDE_CALIBRATING:
            clearCalibrationGraphs();
            appendLogText(i18n("Calibration started."));
            setBusy(true);
            manualPulseB->setEnabled(false);
            // Calibration always runs single-frame (see Guide::calibrate()). Do NOT start
            // streaming here regardless of the streaming checkbox — streaming has no benefit
            // during calibration and desynchronizes pulses from frames. As a safeguard against
            // any path that reaches this state with a stream still active, stop it now.
            if (guiderType == GUIDE_INTERNAL && m_StreamingGuide)
                stopGuideStreaming();
            break;

        case GUIDE_GUIDING:
            if (previousState == GUIDE_SUSPENDED || previousState == GUIDE_DITHERING_SUCCESS)
            {
                appendLogText(i18n("Guiding resumed."));
            }
            else
            {
                appendLogText(i18n("Autoguiding running."));
                setBusy(true);

                clearGuideGraphs();
                guideTimer.start();
                driftGraph->resetTimer();
                driftGraph->refreshColorScheme();

                // Start streaming guide mode if the user enabled it and the camera supports it.
                // Only start on fresh GUIDE_GUIDING entry (not resume from suspend/dither).
                // Guard against double-starting if streaming was already active from calibration.
                if (guiderType == GUIDE_INTERNAL && m_Camera)
                {
                    // Fresh session: drop any lingering stream from a previous session so the
                    // currently selected mode/depth is (re)applied cleanly and the driver's
                    // buffered frame is flushed. Without this, a leftover stream (or a stale
                    // m_StreamingGuide flag) makes the code skip both startGuideStreaming() and
                    // the single-frame capture() below, so no fresh frame is fetched and star
                    // detection runs on stale data after switching the Stream mode.
                    if (m_StreamingGuide)
                        stopGuideStreaming();
                    if (guideStreamMode->currentIndex() > 0 && m_Camera->hasVideoStream())
                        startGuideStreaming();
                }
            }
            manualDitherB->setEnabled(true);
            break;

        case GUIDE_ABORTED:
            appendLogText(i18n("Autoguiding aborted."));
            // Stop streaming guide mode if active
            if (m_StreamingGuide)
                stopGuideStreaming();
            setBusy(false);
            // Calibration disabled manual pulses, aborting it must give them back
            manualDitherB->setEnabled(false);
            manualPulseB->setEnabled(true);
            break;

        case GUIDE_SUSPENDED:
            appendLogText(i18n("Guiding suspended."));
            break;

        case GUIDE_REACQUIRE:
            if (guiderType == GUIDE_INTERNAL)
                capture();
            break;

        case GUIDE_MANUAL_DITHERING:
            appendLogText(i18n("Manual dithering in progress."));
            break;

        case GUIDE_DITHERING:
            appendLogText(i18n("Dithering in progress."));
            break;

        case GUIDE_DITHERING_SETTLE:
            appendLogText(i18np("Post-dither settling for %1 second...", "Post-dither settling for %1 seconds...",
                                Options::ditherSettle()));
            break;

        case GUIDE_DITHERING_ERROR:
            appendLogText(i18n("Dithering failed."));
            // LinGuider guide continue after dithering failure
            if (guiderType != GUIDE_LINGUIDER)
            {
                //state = GUIDE_IDLE;
                m_State = GUIDE_ABORTED;
                setBusy(false);
            }
            break;

        case GUIDE_DITHERING_SUCCESS:
            appendLogText(i18n("Dithering completed successfully."));
            // Go back to guiding state immediately if using regular guider
            if (Options::ditherNoGuiding() == false)
            {
                setStatus(GUIDE_GUIDING);
                // Only capture again if we are using internal guider
                if (guiderType == GUIDE_INTERNAL)
                    capture();
            }
            break;
        case GUIDE_LOOPING:
            setBusy(true);
            break;
        default:
            break;
    }
}

void Guide::updateCCDBin(int index)
{
    if (m_Camera == nullptr || guiderType != GUIDE_INTERNAL)
        return;

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);

    targetChip->setBinning(index + 1, index + 1);
    guideBinIndex = index;

    QVariantMap settings      = frameSettings[targetChip];
    settings["binx"]          = index + 1;
    settings["biny"]          = index + 1;
    frameSettings[targetChip] = settings;

    m_GuiderInstance->setFrameParams(settings["x"].toInt(), settings["y"].toInt(), settings["w"].toInt(), settings["h"].toInt(),
                                     settings["binx"].toInt(), settings["biny"].toInt());

    // If streaming is active, restart to pick up the new binning
    if (m_StreamingGuide)
    {
        stopGuideStreaming();
        startGuideStreaming();
    }
}

void Guide::updateProperty(INDI::Property prop)
{
    if (m_Camera == nullptr || (prop.getDeviceName() != m_Camera->getDeviceName()) || guiderType != GUIDE_INTERNAL)
        return;

    if ((prop.isNameMatch("CCD_BINNING") && useGuideHead == false) ||
            (prop.isNameMatch("GUIDER_BINNING") && useGuideHead))
    {
        auto nvp = prop.getNumber();
        auto maxBin = nvp->at(0)->getMax();

        // Only report "not supported" if desired binning exceeds the driver's max
        if (guideBinIndex > (maxBin - 1))
        {
            appendLogText(i18n("%1x%1 guide binning is not supported. Maximum is %2x%2.",
                               guideBinIndex + 1, static_cast<int>(maxBin)));
            guideBinIndex = static_cast<int>(maxBin) - 1;
            guideBinning->setCurrentIndex(guideBinIndex);
            updateSetting("guideBinning", guideBinning->currentText());
        }
        else
        {
            guideBinning->setCurrentIndex(guideBinIndex);
        }
    }
    // The frame limits come with the frame property, after CCD_INFO
    else if ((prop.isNameMatch("CCD_FRAME") && useGuideHead == false) ||
             (prop.isNameMatch("GUIDER_FRAME") && useGuideHead))
    {
        checkGuideChipFrameLimits();
    }
}

void Guide::checkGuideChipFrameLimits()
{
    if (m_Camera == nullptr)
        return;

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    if (targetChip == nullptr || frameSettings.contains(targetChip) == false)
        return;

    int minX, maxX, minY, maxY, minW, maxW, minH, maxH;
    if (targetChip->getFrameMinMax(&minX, &maxX, &minY, &maxY, &minW, &maxW, &minH, &maxH) == false || maxW <= 0 || maxH <= 0)
        return;

    QVariantMap settings = frameSettings[targetChip];

    // Settings that were not built from the chip size: take the current size as theirs
    if (settings.contains("maxw") == false || settings.contains("maxh") == false)
    {
        settings["maxw"] = maxW;
        settings["maxh"] = maxH;
        frameSettings[targetChip] = settings;
        return;
    }

    if (settings["maxw"].toInt() == maxW && settings["maxh"].toInt() == maxH)
        return;

    // The chip size changed: the saved frame, and a subframe around the guide star, belong to the old size.
    qCInfo(KSTARS_EKOS_GUIDE) << "Guide chip size changed from" << settings["maxw"].toInt() << "x" << settings["maxh"].toInt()
                              << "to" << maxW << "x" << maxH << ", going back to the full frame.";
    settings["x"]    = minX;
    settings["y"]    = minY;
    settings["w"]    = maxW;
    settings["h"]    = maxH;
    settings["maxw"] = maxW;
    settings["maxh"] = maxH;
    frameSettings[targetChip] = settings;
    subFramed = false;

    int binX = settings["binx"].isValid() ? settings["binx"].toInt() : 1;
    int binY = settings["biny"].isValid() ? settings["biny"].toInt() : 1;
    m_GuiderInstance->setFrameParams(minX, minY, maxW, maxH, binX, binY);

    // QString::number: i18n() would add digit grouping (6,224)
    appendLogText(i18n("Guide camera size changed to %1 x %2 pixels, using the full frame.", QString::number(maxW),
                       QString::number(maxH)));

    // The pixel size may have changed with the chip size. This also checks the calibration against the new size.
    syncCameraInfo();
}

void Guide::checkCalibrationOptics()
{
    if (guiderType != GUIDE_INTERNAL || internalGuider == nullptr)
        return;

    // No calibration in use yet: check the saved one as soon as the camera and optics settled
    if (calibrationComplete == false)
    {
        m_SavedCalibrationCheckTimer.start();
        return;
    }

    const QString mismatch = internalGuider->calibrationOpticsMismatch();
    if (mismatch.isEmpty())
        return;

    // Never disturb a running calibration or guiding session: the calibration is cleared when guiding starts again.
    const bool active = m_State == GUIDE_CALIBRATING || m_State == GUIDE_GUIDING || m_State == GUIDE_SUSPENDED ||
                        m_State == GUIDE_REACQUIRE || m_State == GUIDE_DITHERING || m_State == GUIDE_MANUAL_DITHERING ||
                        m_State == GUIDE_DITHERING_SETTLE || m_State == GUIDE_DITHERING_SUCCESS;
    if (active)
    {
        if (m_CalibrationOpticsMismatch != mismatch)
            appendLogText(i18n("The guide calibration was made with other optics (%1). It will be redone when guiding "
                               "starts again.", mismatch));
        m_CalibrationOpticsMismatch = mismatch;
        return;
    }

    appendLogText(i18n("The guide calibration was made with other optics (%1). Clearing calibration.", mismatch));
    clearCalibration();
}

void Guide::checkSavedCalibrationOptics()
{
    if (guiderType != GUIDE_INTERNAL || internalGuider == nullptr || calibrationComplete)
        return;

    // A guide run is underway (the timer may be restarted by camera updates during its captures): it either
    // calibrates and restoreCalibration() reports the mismatch, or a calibration replaces the saved one
    if (m_State == GUIDE_CAPTURE || m_State == GUIDE_DARK || m_State == GUIDE_SUBFRAME || m_State == GUIDE_STAR_SELECT ||
            m_State == GUIDE_CALIBRATING)
        return;

    const QString savedMismatch = internalGuider->savedCalibrationOpticsMismatch();
    if (savedMismatch == m_SavedCalibrationOpticsMismatch)
        return;

    // Only a warning, the saved calibration is kept: the driver may still change its settings (e.g. load the
    // resolution from its config after a connect), and InternalGuider::restoreCalibration() refuses it anyway
    // if it still doesn't match when guiding starts.
    if (!savedMismatch.isEmpty())
        appendLogText(i18n("The saved guide calibration was made with other optics (%1). It will not be reused, "
                           "guiding will calibrate first.", savedMismatch));
    else if (Options::reuseGuideCalibration() && !Options::serializedCalibration().isEmpty())
        appendLogText(i18n("The saved guide calibration matches the guide optics again and will be reused."));
    m_SavedCalibrationOpticsMismatch = savedMismatch;
}

void Guide::checkExposureValue(ISD::CameraChip * targetChip, double exposure, IPState expState)
{
    // Ignore if not using internal guider, or chip belongs to a different camera.
    if (guiderType != GUIDE_INTERNAL || targetChip->getCCD() != m_Camera)
        return;

    INDI_UNUSED(exposure);

    if (expState == IPS_ALERT &&
            ((m_State == GUIDE_GUIDING) || (m_State == GUIDE_DITHERING) || (m_State == GUIDE_CALIBRATING)))
    {
        appendLogText(i18n("Exposure failed. Restarting exposure..."));
        m_Camera->setEncodingFormat("FITS");
        targetChip->capture(guideExposure->value());
    }
}

void Guide::configSEPMultistarOptions()
{
    // SEP MultiStar always uses an automated guide star & doesn't subframe the camera.
    // With the internal guider, the Subframe option enables the local star search instead.
    if (internalGuider->SEPMultiStarEnabled() && guiderType == GUIDE_INTERNAL)
    {
        // The camera may still be subframed from single-star guiding.
        if (subFramed)
            resetGuideChipFrame();

        guideSubframe->setEnabled(true);
        auto subframed = m_Settings["guideSubframe"];
        if (subframed.isValid())
            guideSubframe->setChecked(subframed.toBool());

        guideAutoStar->setChecked(true);
        guideAutoStar->setEnabled(false);
    }
    else if (internalGuider->SEPMultiStarEnabled())
    {
        guideSubframe->setChecked(false);
        guideSubframe->setEnabled(false);
        guideAutoStar->setChecked(true);
        guideAutoStar->setEnabled(false);
    }
    else
    {
        guideAutoStar->setEnabled(true);
        guideSubframe->setEnabled(true);

        auto subframed = m_Settings["guideSubframe"];
        if (subframed.isValid())
            guideSubframe->setChecked(subframed.toBool());

        auto autostar = m_Settings["guideAutoStar"];
        if (autostar.isValid())
            guideAutoStar->setChecked(autostar.toBool());
    }

    internalGuider->setMultiStarLocalSearch(guiderType == GUIDE_INTERNAL && internalGuider->SEPMultiStarEnabled() &&
                                            guideSubframe->isChecked());
}

void Guide::setDarkFrameEnabled(bool enable)
{
    if (guideDarkFrame->isChecked() != enable)
        guideDarkFrame->setChecked(enable);

    // Re-arm the streaming per-frame dark lookup whenever darks are (re-)enabled.
    if (enable)
        m_streamDarkUnavailable = false;
}

void Guide::saveDefaultGuideExposure()
{
    if(guiderType == GUIDE_PHD2)

        phd2Guider->requestSetExposureTime(guideExposure->value() * 1000);
    else if (guiderType == GUIDE_INTERNAL)
    {
        internalGuider->setExposureTime();

        // If streaming is active, restart to pick up the new exposure time.
        // The driver's streaming worker sets exposure once at start, so a
        // simple property update is not sufficient.
        if (m_StreamingGuide)
        {
            stopGuideStreaming();
            startGuideStreaming();
        }
    }
}

void Guide::setStarPosition(const QVector3D &newCenter, bool updateNow)
{
    starCenter.setX(newCenter.x());
    starCenter.setY(newCenter.y());
    if (newCenter.z() > 0)
        starCenter.setZ(newCenter.z());

    if (updateNow)
        syncTrackingBoxPosition();
}

void Guide::syncTrackingBoxPosition()
{
    if(!m_Camera || guiderType == GUIDE_LINGUIDER)
        return;

    if(guiderType == GUIDE_PHD2)
    {
        //This way it won't set the tracking box on the Guide Star Image.
        if(!m_ImageData.isNull())
        {
            if(m_ImageData->width() < 50)
            {
                m_GuideView->setTrackingBoxEnabled(false);
                return;
            }
        }
    }

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    Q_ASSERT(targetChip);

    int subBinX = 1, subBinY = 1;
    targetChip->getBinning(&subBinX, &subBinY);

    if (starCenter.isNull() == false)
    {
        double boxSize = guideSquareSize->currentText().toInt();
        int x, y, w, h;
        targetChip->getFrame(&x, &y, &w, &h);
        // If box size is larger than image size, set it to lower index
        if (boxSize / subBinX >= w || boxSize / subBinY >= h)
        {
            int newIndex = guideSquareSize->currentIndex() - 1;
            if (newIndex >= 0)
                guideSquareSize->setCurrentIndex(newIndex);
            return;
        }

        // If binning changed, update coords accordingly
        if (subBinX != starCenter.z())
        {
            if (starCenter.z() > 0)
            {
                starCenter.setX(starCenter.x() * (starCenter.z() / subBinX));
                starCenter.setY(starCenter.y() * (starCenter.z() / subBinY));
            }

            starCenter.setZ(subBinX);
        }

        QRect starRect = QRect(starCenter.x() - boxSize / (2 * subBinX), starCenter.y() - boxSize / (2 * subBinY),
                               boxSize / subBinX, boxSize / subBinY);
        m_GuideView->setTrackingBoxEnabled(true);
        m_GuideView->setTrackingBox(starRect);
    }
}

bool Guide::setGuiderType(int type)
{
    // Use default guider option
    if (type == -1)
        type = Options::guiderType();
    else if (type == guiderType)
        return true;

    if (m_State == GUIDE_CALIBRATING || m_State == GUIDE_GUIDING || m_State == GUIDE_DITHERING)
    {
        appendLogText(i18n("Cannot change guider type while active."));
        return false;
    }

    // Only the internal guider's local star search draws blue guide star boxes.
    if (!m_GuideView.isNull())
        m_GuideView->setLocalSearchUsed(false);

    if (m_GuiderInstance != nullptr)
    {
        // Disconnect from host
        if (m_GuiderInstance->isConnected())
            m_GuiderInstance->Disconnect();

        // Disconnect signals
        m_GuiderInstance->disconnect();
    }

    guiderType = static_cast<GuiderType>(type);

    switch (type)
    {
        case GUIDE_INTERNAL:
        {
            connect(internalGuider, &InternalGuider::newMultiPulse, this, &Guide::sendMultiPulse);
            connect(internalGuider, &InternalGuider::newSinglePulse, this, &Guide::sendSinglePulse);
            connect(internalGuider, &InternalGuider::DESwapChanged, this, &Guide::setDECSwap);
            connect(internalGuider, &InternalGuider::newStarPixmap, this, &Guide::newStarPixmap);

            m_GuiderInstance = internalGuider;

            internalGuider->setStarDetectionAlgorithm(opsGuide->kcfg_GuideAlgorithm->currentIndex());

            clearCalibrationB->setEnabled(true);
            guideB->setEnabled(true);
            captureB->setEnabled(true);
            loopB->setEnabled(true);

            configSEPMultistarOptions();
            guideDarkFrame->setEnabled(true);

            guideExposure->setEnabled(true);
            guideBinning->setEnabled(true);
            guideSquareSize->setEnabled(true);

            externalConnectB->setEnabled(false);
            externalDisconnectB->setEnabled(false);

            opsGuide->controlGroup->setEnabled(true);
            infoGroup->setEnabled(true);
            l_Aperture->setEnabled(true);
            l_FOV->setEnabled(true);
            l_FbyD->setEnabled(true);
            l_Focal->setEnabled(true);
            driftGraphicsGroup->setEnabled(true);

            updateGuideParams();
        }
        break;

        case GUIDE_PHD2:
            if (phd2Guider.isNull())
                phd2Guider = new PHD2();

            m_GuiderInstance = phd2Guider;
            phd2Guider->setGuideView(m_GuideView);

            connect(phd2Guider, SIGNAL(newStarPixmap(QPixmap &)), this, SIGNAL(newStarPixmap(QPixmap &)));

            clearCalibrationB->setEnabled(true);
            captureB->setEnabled(false);
            loopB->setEnabled(false);
            guideDarkFrame->setEnabled(false);
            guideSubframe->setEnabled(false);
            guideAutoStar->setEnabled(false);
            guideB->setEnabled(false); //This will be enabled later when equipment connects (or not)
            externalConnectB->setEnabled(false);

            guideShowFrame->setEnabled(true);
            displayGuideView(guideShowFrame->isChecked());
            connect(guideShowFrame, &QPushButton::toggled, this, &Guide::displayGuideView);

            rAGuideEnabled->setEnabled(false);
            eastRAGuideEnabled->setEnabled(false);
            westRAGuideEnabled->setEnabled(false);

            opsGuide->controlGroup->setEnabled(false);
            infoGroup->setEnabled(true);
            l_Aperture->setEnabled(false);
            l_FOV->setEnabled(false);
            l_FbyD->setEnabled(false);
            l_Focal->setEnabled(false);
            driftGraphicsGroup->setEnabled(true);

            guideExposure->setEnabled(true);
            guideBinning->setEnabled(false);
            guideSquareSize->setEnabled(false);

            if (Options::resetGuideCalibration())
                appendLogText(i18n("Warning: Reset Guiding Calibration is enabled. It is recommended to turn this option off for PHD2."));

            updateGuideParams();
            break;

        case GUIDE_LINGUIDER:
            if (linGuider.isNull())
                linGuider = new LinGuider();

            m_GuiderInstance = linGuider;

            clearCalibrationB->setEnabled(true);
            captureB->setEnabled(false);
            loopB->setEnabled(false);
            guideDarkFrame->setEnabled(false);
            guideSubframe->setEnabled(false);
            guideAutoStar->setEnabled(false);
            guideB->setEnabled(true);
            externalConnectB->setEnabled(true);

            opsGuide->controlGroup->setEnabled(false);
            infoGroup->setEnabled(false);
            driftGraphicsGroup->setEnabled(false);

            guideExposure->setEnabled(false);
            guideBinning->setEnabled(false);
            guideSquareSize->setEnabled(false);

            updateGuideParams();

            break;
    }

    if (m_GuiderInstance != nullptr)
    {
        connect(m_GuiderInstance, &Ekos::GuideInterface::frameCaptureRequested, this, &Ekos::Guide::capture);
        connect(m_GuiderInstance, &Ekos::GuideInterface::newLog, this, &Ekos::Guide::appendLogText);
        connect(m_GuiderInstance, &Ekos::GuideInterface::newStatus, this, &Ekos::Guide::setStatus);
        connect(m_GuiderInstance, &Ekos::GuideInterface::newStarPosition, this, &Ekos::Guide::setStarPosition);
        connect(m_GuiderInstance, &Ekos::GuideInterface::guideStats, this, &Ekos::Guide::guideStats);

        connect(m_GuiderInstance, &Ekos::GuideInterface::newAxisDelta, this, &Ekos::Guide::setAxisDelta);
        connect(m_GuiderInstance, &Ekos::GuideInterface::newAxisPulse, this, &Ekos::Guide::setAxisPulse);
        connect(m_GuiderInstance, &Ekos::GuideInterface::newAxisSigma, this, &Ekos::Guide::setAxisSigma);
        connect(m_GuiderInstance, &Ekos::GuideInterface::newSNR, this, &Ekos::Guide::setSNR);
        connect(m_GuiderInstance, &Ekos::GuideInterface::guideInfo, this, &Ekos::Guide::guideInfo);
        connect(m_GuiderInstance, &Ekos::GuideInterface::abortExposure, this, &Ekos::Guide::abortExposure);

        driftGraph->connectGuider(m_GuiderInstance);
        targetPlot->connectGuider(m_GuiderInstance);

        connect(m_GuiderInstance, &Ekos::GuideInterface::calibrationUpdate, this, &Ekos::Guide::calibrationUpdate);

        connect(m_GuiderInstance, &Ekos::GuideInterface::guideEquipmentUpdated, this, &Ekos::Guide::configurePHD2Camera);
    }

    externalConnectB->setEnabled(false);
    externalDisconnectB->setEnabled(false);

    if (m_GuiderInstance != nullptr && guiderType != GUIDE_INTERNAL)
    {
        externalConnectB->setEnabled(!m_GuiderInstance->isConnected());
        externalDisconnectB->setEnabled(m_GuiderInstance->isConnected());
    }

    if (m_GuiderInstance != nullptr)
        m_GuiderInstance->Connect();

    return true;
}

void Guide::guideInfo(const QString &info)
{
    if (info.size() == 0)
    {
        guideInfoLabel->setVisible(false);
        guideInfoText->setVisible(false);
        return;
    }
    guideInfoLabel->setVisible(true);
    guideInfoLabel->setText("Detections");
    guideInfoText->setVisible(true);
    guideInfoText->setText(info);
}

void Guide::updateTrackingBoxSize(int currentIndex)
{
    if (currentIndex >= 0)
    {
        if (guiderType == GUIDE_INTERNAL)
            dynamic_cast<InternalGuider *>(m_GuiderInstance)->setGuideBoxSize(guideSquareSize->currentText().toInt());

        syncTrackingBoxPosition();
    }
}

void Guide::onSettingsUpdated(int starDetectionIndex)
{
    switch (guiderType)
    {
        case GUIDE_INTERNAL:
            dynamic_cast<InternalGuider *>(m_GuiderInstance)->setStarDetectionAlgorithm(starDetectionIndex);
            break;

        default:
            break;
    }
}

void Guide::onEnableDirRA()
{
    // If RA guiding is enable or disabled, the GPG should be reset.
    if (guiderType == GUIDE_INTERNAL &&
            (Options::rAGuidePulseAlgorithm() == Ekos::OpsGuide::GPG_ALGORITHM))
        m_GuiderInstance->resetGPG();
}

void Guide::onEnableDirDEC()
{
    onControlDirectionChanged();
}

void Guide::onControlDirectionChanged()
{
    if(guiderType == GUIDE_PHD2)
        phd2Guider -> requestSetDEGuideMode(dECGuideEnabled->isChecked(), northDECGuideEnabled->isChecked(),
                                            southDECGuideEnabled->isChecked());
}

void Guide::updateDirectionsFromPHD2(const QString &mode)
{
    //disable connections
    disconnect(dECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onEnableDirDEC);
    disconnect(northDECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);
    disconnect(southDECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);

    if(mode == "Auto")
    {
        dECGuideEnabled->setChecked(true);
        northDECGuideEnabled->setChecked(true);
        southDECGuideEnabled->setChecked(true);
    }
    else if(mode == "North")
    {
        dECGuideEnabled->setChecked(true);
        northDECGuideEnabled->setChecked(true);
        southDECGuideEnabled->setChecked(false);
    }
    else if(mode == "South")
    {
        dECGuideEnabled->setChecked(true);
        northDECGuideEnabled->setChecked(false);
        southDECGuideEnabled->setChecked(true);
    }
    else //Off
    {
        dECGuideEnabled->setChecked(false);
        northDECGuideEnabled->setChecked(true);
        southDECGuideEnabled->setChecked(true);
    }

    //Re-enable connections
    connect(dECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onEnableDirDEC);
    connect(northDECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);
    connect(southDECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);
}

void Guide::setTrackingStar(int x, int y)
{
    QVector3D newStarPosition(x, y, -1);
    setStarPosition(newStarPosition, true);

    if(guiderType == GUIDE_PHD2)
    {
        //The Guide Star Image is 32 pixels across or less, so this guarantees it isn't that.
        if(!m_ImageData.isNull())
        {
            if(m_ImageData->width() > 50)
                phd2Guider->setLockPosition(starCenter.x(), starCenter.y());
        }
    }

    if (operationStack.isEmpty() == false)
        executeOperationStack();
}

void Guide::setAxisDelta(double ra, double de)
{
    //If PHD2 starts guiding because somebody pusted the button remotely, we want to set the state to guiding.
    //If guide pulses start coming in, it must be guiding.
    // 2020-04-10 sterne-jaeger: Will be resolved inside EKOS phd guiding.
    // if(guiderType == GUIDE_PHD2 && state != GUIDE_GUIDING)
    //     setStatus(GUIDE_GUIDING);

    int currentNumPoints = driftGraph->graph(GuideGraph::G_RA)->dataCount();
    guideSlider->setMaximum(currentNumPoints);
    if(graphOnLatestPt)
    {
        guideSlider->setValue(currentNumPoints);
    }
    l_DeltaRA->setText(QString::number(ra, 'f', 2));
    l_DeltaDEC->setText(QString::number(de, 'f', 2));

    Q_EMIT newAxisDelta(ra, de);
}

void Guide::calibrationUpdate(GuideInterface::CalibrationUpdateType type, const QString &message,
                              double dx, double dy)
{
    switch (type)
    {
        case GuideInterface::RA_OUT:
            calibrationPlot->graph(GuideGraph::G_RA)->addData(dx, dy);
            break;
        case GuideInterface::RA_OUT_OK:
            drawRADECAxis(calRALabel, calRAArrow, dx, dy);
            break;
        case GuideInterface::RA_IN:
            calibrationPlot->graph(GuideGraph::G_DEC)->addData(dx, dy);
            calDecArrowStartX = dx;
            calDecArrowStartY = dy;
            break;
        case GuideInterface::BACKLASH:
            calibrationPlot->graph(GuideGraph::G_RA_HIGHLIGHT)->addData(dx, dy);
            calDecArrowStartX = dx;
            calDecArrowStartY = dy;
            break;
        case GuideInterface::DEC_OUT:
            calibrationPlot->graph(GuideGraph::G_DEC_HIGHLIGHT)->addData(dx, dy);
            break;
        case GuideInterface::DEC_OUT_OK:
            if (Options::assumeDecOrthogonal() && calRAArrow->visible())
            {
                // Draw DEC arrow as RA rotated 90° (orthogonal assumption)
                double raX = calRAArrow->end->coords().x();
                double raY = calRAArrow->end->coords().y();
                double raLen = std::hypot(raX, raY);
                double decDx = dx - calDecArrowStartX;
                double decDy = dy - calDecArrowStartY;
                double decLen = std::hypot(decDx, decDy);
                if (raLen > 0 && decLen > 0)
                {
                    // Rotate RA direction by -90° (CW) and scale to DEC length
                    double scale = decLen / raLen;
                    double orthX = raY * scale;
                    double orthY = -raX * scale;
                    // Pick the sign that matches the measured DEC direction
                    if ((orthX * decDx + orthY * decDy) < 0)
                    {
                        orthX = -orthX;
                        orthY = -orthY;
                    }
                    drawRADECAxis(calDECLabel, calDECArrow, orthX, orthY);
                }
                else
                {
                    drawRADECAxis(calDECLabel, calDECArrow, decDx, decDy);
                }
            }
            else
            {
                drawRADECAxis(calDECLabel, calDECArrow, dx - calDecArrowStartX, dy - calDecArrowStartY);
            }
            break;
        case GuideInterface::DEC_IN:
            calibrationPlot->graph(GuideGraph::G_RA_PULSE)->addData(dx, dy);
            break;
        case GuideInterface::CALIBRATION_MESSAGE_ONLY:
            ;
    }
    calLabel->setText(message);
    calibrationPlot->replot();
}

void Guide::drawRADECAxis(QCPItemText *Label, QCPItemLine *Arrow, const double xEnd, const double yEnd)
{
    // let start coordinate system always from origin (see DEC_OUT_OK vector translation above!)
    Arrow->start->setCoords(0, 0);
    Arrow->end->setCoords(xEnd, yEnd);
    Arrow->setHead(QCPLineEnding::esSpikeArrow);
    Label->position->setCoords(xEnd, yEnd);
    Label->setColor(Qt::white);
    yEnd > 0 ? Label->setPositionAlignment(Qt::AlignHCenter | Qt::AlignBottom) :
    Label->setPositionAlignment(Qt::AlignHCenter | Qt::AlignTop);
    Arrow->setVisible(true);
    Label->setVisible(true);
}

void Guide::setAxisSigma(double ra, double de)
{
    l_ErrRA->setText(QString::number(ra, 'f', 2));
    l_ErrDEC->setText(QString::number(de, 'f', 2));
    const double total = std::hypot(ra, de);
    l_TotalRMS->setText(QString::number(total, 'f', 2));

    Q_EMIT newAxisSigma(ra, de);
}

QList<double> Guide::axisDelta()
{
    QList<double> delta;

    delta << l_DeltaRA->text().toDouble() << l_DeltaDEC->text().toDouble();

    return delta;
}

QList<double> Guide::axisSigma()
{
    QList<double> sigma;

    sigma << l_ErrRA->text().toDouble() << l_ErrDEC->text().toDouble();

    return sigma;
}

void Guide::setAxisPulse(double ra, double de)
{
    static const QPalette kGreyPalette = []()
    {
        QPalette p;
        p.setColor(QPalette::WindowText, Qt::gray);
        return p;
    }
    ();
    static const QPalette kDefaultPalette;

    l_PulseRA->setText(QString::number(static_cast<int>(ra)));
    l_PulseDEC->setText(QString::number(static_cast<int>(de)));

    // Grey out labels when the corresponding axis is disabled so the user
    // can see at a glance that the pulse was suppressed before reaching the mount.
    l_PulseRA->setPalette(Options::rAGuideEnabled() ? kDefaultPalette : kGreyPalette);
    l_PulseDEC->setPalette(Options::dECGuideEnabled() ? kDefaultPalette : kGreyPalette);
}

void Guide::setSNR(double snr)
{
    l_SNR->setText(QString::number(snr, 'f', 1));
}

void Guide::buildOperationStack(GuideState operation)
{
    operationStack.clear();

    switch (operation)
    {
        case GUIDE_CAPTURE:
            // Dark frames are irrelevant in streaming mode — frames arrive continuously
            // and there is no single-capture lifecycle to interleave a dark into.
            if (guideDarkFrame->isChecked() && !m_StreamingGuide)
                operationStack.push(GUIDE_DARK);

            operationStack.push(GUIDE_CAPTURE);
            operationStack.push(GUIDE_SUBFRAME);
            break;

        case GUIDE_CALIBRATING:
            operationStack.push(GUIDE_CALIBRATING);
            if (guiderType == GUIDE_INTERNAL)
            {
                if (guideDarkFrame->isChecked() && !m_StreamingGuide)
                    operationStack.push(GUIDE_DARK);

                // Auto Star Selected Path
                if (guideAutoStar->isChecked() ||
                        // SEP MultiStar always uses an automated guide star.
                        internalGuider->SEPMultiStarEnabled())
                {
                    // If subframe is enabled and we need to auto select a star, then we need to make the final capture
                    // of the subframed image. This is only done if we aren't already subframed.
                    // SEP MultiStar doesn't subframe the camera, so it doesn't need that capture.
                    if (subFramed == false && guideSubframe->isChecked() && !internalGuider->SEPMultiStarEnabled())
                        operationStack.push(GUIDE_CAPTURE);

                    operationStack.push(GUIDE_SUBFRAME);
                    operationStack.push(GUIDE_STAR_SELECT);


                    operationStack.push(GUIDE_CAPTURE);

                    // If we are being ask to go full frame, let's do that first
                    if (subFramed == true && guideSubframe->isChecked() == false)
                        operationStack.push(GUIDE_SUBFRAME);
                }
                // Manual Star Selection Path
                else
                {
                    // Final capture before we start calibrating
                    if (subFramed == false && guideSubframe->isChecked())
                        operationStack.push(GUIDE_CAPTURE);

                    // Subframe if required
                    operationStack.push(GUIDE_SUBFRAME);

                    // First capture an image
                    operationStack.push(GUIDE_CAPTURE);
                }

            }
            break;

        default:
            break;
    }
}

bool Guide::executeOperationStack()
{
    if (operationStack.isEmpty())
        return false;

    GuideState nextOperation = operationStack.pop();
    // qCDebug(KSTARS_EKOS_GUIDE) << "Executing operation " << getGuideStatusString(nextOperation);

    bool actionRequired = false;

    switch (nextOperation)
    {
        case GUIDE_SUBFRAME:
            actionRequired = executeOneOperation(nextOperation);
            break;

        case GUIDE_DARK:
            actionRequired = executeOneOperation(nextOperation);
            break;

        case GUIDE_CAPTURE:
            actionRequired = captureOneFrame();
            break;

        case GUIDE_STAR_SELECT:
            actionRequired = executeOneOperation(nextOperation);
            break;

        case GUIDE_CALIBRATING:
            if (guiderType == GUIDE_INTERNAL)
            {
                m_GuiderInstance->setStarPosition(starCenter);

                // Tracking must be engaged
                if (m_Mount && m_Mount->canControlTrack() && m_Mount->isTracking() == false)
                    m_Mount->setTrackEnabled(true);
            }

            if (m_GuiderInstance->calibrate())
            {
                if (guiderType == GUIDE_INTERNAL)
                    disconnect(m_GuideView.get(), &FITSView::trackingStarSelected, this, &Guide::setTrackingStar);
                setBusy(true);
            }
            else
            {
                Q_EMIT newStatus(GUIDE_CALIBRATION_ERROR);
                m_State = GUIDE_IDLE;
                appendLogText(i18n("Calibration failed to start."));
                setBusy(false);
                // This error state does not go through setStatus(). The internal guider refuses to start without the
                // optics or the frame; PHD2 and LinGuider report their own reasons.
                if (guiderType == GUIDE_INTERNAL)
                {
                    GuideInterface::FailInfo info;
                    info.reason = GuideFailReason::CalibrationStartFailed;
                    recordFailure(info, GUIDE_CALIBRATION_ERROR);
                }
            }
            break;

        default:
            break;
    }

    // If an additional action is required, return return and continue later
    if (actionRequired)
        return true;
    // Otherwise, continue processing the stack
    else
        return executeOperationStack();
}

bool Guide::executeOneOperation(GuideState operation)
{
    bool actionRequired = false;

    if (m_Camera == nullptr)
        return actionRequired;

    ISD::CameraChip *targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    if (targetChip == nullptr)
        return false;

    int subBinX, subBinY;
    targetChip->getBinning(&subBinX, &subBinY);

    switch (operation)
    {
        case GUIDE_SUBFRAME:
        {
            // SEP MultiStar doesn't subframe.
            if ((guiderType == GUIDE_INTERNAL) && internalGuider->SEPMultiStarEnabled())
                break;
            // Check if we need and can subframe
            if (subFramed == false && guideSubframe->isChecked() == true && targetChip->canSubframe())
            {
                int minX, maxX, minY, maxY, minW, maxW, minH, maxH;
                targetChip->getFrameMinMax(&minX, &maxX, &minY, &maxY, &minW, &maxW, &minH, &maxH);

                int offset = guideSquareSize->currentText().toInt() / subBinX;

                int x = starCenter.x();
                int y = starCenter.y();

                x     = (x - offset * 2) * subBinX;
                y     = (y - offset * 2) * subBinY;
                int w = offset * 4 * subBinX;
                int h = offset * 4 * subBinY;

                if (x < minX)
                    x = minX;
                if (y < minY)
                    y = minY;
                if ((x + w) > maxW)
                    w = maxW - x;
                if ((y + h) > maxH)
                    h = maxH - y;

                targetChip->setFrame(x, y, w, h);

                subFramed            = true;
                QVariantMap settings = frameSettings[targetChip];
                settings["x"]        = x;
                settings["y"]        = y;
                settings["w"]        = w;
                settings["h"]        = h;
                settings["binx"]     = subBinX;
                settings["biny"]     = subBinY;

                frameSettings[targetChip] = settings;

                starCenter.setX(w / (2 * subBinX));
                starCenter.setY(h / (2 * subBinX));
            }
            // Otherwise check if we are already subframed
            // and we need to go back to full frame
            // or if we need to go back to full frame since we need
            // to reacquire a star
            else if (subFramed &&
                     (guideSubframe->isChecked() == false ||
                      m_State == GUIDE_REACQUIRE))
            {
                targetChip->resetFrame();

                int x, y, w, h;
                targetChip->getFrame(&x, &y, &w, &h);

                QVariantMap settings;
                settings["x"]             = x;
                settings["y"]             = y;
                settings["w"]             = w;
                settings["h"]             = h;
                settings["binx"]          = subBinX;
                settings["biny"]          = subBinY;
                frameSettings[targetChip] = settings;

                subFramed = false;

                starCenter.setX(w / (2 * subBinX));
                starCenter.setY(h / (2 * subBinX));

                //starCenter.setX(0);
                //starCenter.setY(0);
            }
        }
        break;

        case GUIDE_DARK:
        {
            // Do we need to take a dark frame?
            if (m_ImageData && guideDarkFrame->isChecked())
            {
                QVariantMap settings = frameSettings[targetChip];
                uint16_t offsetX = 0;
                uint16_t offsetY = 0;

                if (settings["x"].isValid() &&
                        settings["y"].isValid() &&
                        settings["binx"].isValid() &&
                        settings["biny"].isValid())
                {
                    offsetX = settings["x"].toInt() / settings["binx"].toInt();
                    offsetY = settings["y"].toInt() / settings["biny"].toInt();
                }

                actionRequired = true;
                targetChip->setCaptureFilter(FITS_NONE);
                m_DarkProcessor->denoise(OpticalTrainManager::Instance()->id(opticalTrainCombo->currentText()),
                                         targetChip, m_ImageData, guideExposure->value(), offsetX, offsetY);
            }
        }
        break;

        case GUIDE_STAR_SELECT:
        {
            m_State = GUIDE_STAR_SELECT;
            Q_EMIT newStatus(m_State);

            if (guideAutoStar->isChecked() ||
                    // SEP MultiStar always uses an automated guide star.
                    ((guiderType == GUIDE_INTERNAL) &&
                     internalGuider->SEPMultiStarEnabled()))
            {
                bool autoStarCaptured = internalGuider->selectAutoStar();
                if (autoStarCaptured)
                {
                    appendLogText(i18n("Auto star selected."));
                }
                else
                {
                    appendLogText(i18n("Failed to select an auto star."));
                    actionRequired = true;
                    m_State = GUIDE_CALIBRATION_ERROR;
                    Q_EMIT newStatus(m_State);
                    setBusy(false);
                    // This error state does not go through setStatus()
                    GuideInterface::FailInfo info;
                    info.reason = GuideFailReason::NoGuideStar;
                    recordFailure(info, GUIDE_CALIBRATION_ERROR);
                }
            }
            else
            {
                appendLogText(i18n("Select a guide star to calibrate."));
                actionRequired = true;
            }
        }
        break;

        default:
            break;
    }

    return actionRequired;
}

void Guide::processGuideOptions()
{
    if (Options::guiderType() != guiderType)
    {
        guiderType = static_cast<GuiderType>(Options::guiderType());
        setGuiderType(Options::guiderType());
    }
}

void Guide::showFITSViewer()
{
    static int lastFVTabID = -1;
    if (m_ImageData)
    {
        QUrl url = QUrl::fromLocalFile("guide.fits");
        if (fv.isNull())
        {
            fv = KStars::Instance()->createFITSViewer();
            fv->loadData(m_ImageData, url, &lastFVTabID);
            connect(fv.get(), &FITSViewer::terminated, this, [this]()
            {
                fv.clear();
            });
        }
        else if (fv->updateData(m_ImageData, url, lastFVTabID, &lastFVTabID) == false)
            fv->loadData(m_ImageData, url, &lastFVTabID);

        fv->show();
    }
}

void Guide::displayGuideView(bool enabled)
{
    if (!m_GuideView.isNull() && !enabled)
        m_GuideView->clearData();

    if (enabled)
        connect(m_Camera, &ISD::Camera::newImage, this, &Ekos::Guide::processData, Qt::UniqueConnection);
    else
        disconnect(m_Camera, &ISD::Camera::newImage, this, &Ekos::Guide::processData);

}

void Guide::setExternalGuiderBLOBEnabled(bool enable)
{
    // Nothing to do if guider is internal
    if (guiderType == GUIDE_INTERNAL)
        return;

    if(!m_Camera)
        return;

    m_Camera->setBLOBEnabled(enable);

    if(m_Camera->isBLOBEnabled())
    {
        checkUseGuideHead();

        auto targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
        if (targetChip)
            targetChip->setCaptureMode(FITS_GUIDE);
        syncCameraInfo();
    }

}

void Guide::resetNonGuidedDither()
{
    // reset non guided dither total drift
    nonGuidedDitherRaOffsetMsec = 0;
    nonGuidedDitherDecOffsetMsec = 0;
    qCDebug(KSTARS_EKOS_GUIDE) << "Reset non guiding dithering position";

    // initialize random generator if not done before
    if (!isNonGuidedDitherInitialized)
    {
        auto seed = std::chrono::system_clock::now().time_since_epoch().count();
        nonGuidedPulseGenerator.seed(seed);
        isNonGuidedDitherInitialized = true;
        qCDebug(KSTARS_EKOS_GUIDE) << "Initialize non guiding dithering random generator";
    }
}

void Guide::nonGuidedDither()
{
    double ditherPulse = Options::ditherNoGuidingPulse();

    // Randomize dithering position up to +/-dithePulse distance from original
    std::uniform_int_distribution<int> newPos(-ditherPulse, +ditherPulse);

    // Calculate the pulse needed to move to the new position, then save the new position and apply the pulse

    // for ra
    const int newRaOffsetMsec = newPos(nonGuidedPulseGenerator);
    const int raPulse = nonGuidedDitherRaOffsetMsec - newRaOffsetMsec;
    nonGuidedDitherRaOffsetMsec = newRaOffsetMsec;
    const int raMsec  = std::abs(raPulse);
    const int raPolarity = (raPulse >= 0 ? 1 : -1);

    // and for dec
    const int newDecOffsetMsec = newPos(nonGuidedPulseGenerator);
    const int decPulse = nonGuidedDitherDecOffsetMsec - newDecOffsetMsec;
    nonGuidedDitherDecOffsetMsec = newDecOffsetMsec;
    const int decMsec  = std::abs(decPulse);
    const int decPolarity = (decPulse >= 0 ? 1 : -1);

    qCInfo(KSTARS_EKOS_GUIDE) << "Starting non-guiding dither...";
    qCDebug(KSTARS_EKOS_GUIDE) << "dither ra_msec:" << raMsec << "ra_polarity:" << raPolarity << "de_msec:" << decMsec <<
                                  "de_polarity:" << decPolarity;

    bool rc = sendMultiPulse(raPolarity > 0 ? RA_INC_DIR : RA_DEC_DIR, raMsec, decPolarity > 0 ? DEC_INC_DIR : DEC_DEC_DIR,
                             decMsec, DontCaptureAfterPulses);

    if (rc)
    {
        qCInfo(KSTARS_EKOS_GUIDE) << "Non-guiding dither successful.";
        QTimer::singleShot( (raMsec > decMsec ? raMsec : decMsec) + Options::ditherSettle() * 1000 + 100, this, [this]()
        {
            Q_EMIT newStatus(GUIDE_DITHERING_SUCCESS);
            m_State = GUIDE_IDLE;
        });
    }
    else
    {
        qCWarning(KSTARS_EKOS_GUIDE) << "Non-guiding dither failed.";
        Q_EMIT newStatus(GUIDE_DITHERING_ERROR);
        m_State = GUIDE_IDLE;
    }
}

void Guide::handleManualDither()
{
    // External guiders (PHD2, LinGuider) can guide without a camera in the guide train. They dither
    // by a magnitude only, so the frame limits of the camera are needed by the internal guider alone.
    ISD::CameraChip *targetChip = nullptr;
    if (m_Camera)
        targetChip = m_Camera->getChip(useGuideHead ? ISD::CameraChip::GUIDE_CCD : ISD::CameraChip::PRIMARY_CCD);
    if (targetChip == nullptr && guiderType == GUIDE_INTERNAL)
        return;

    Ui::ManualDither ditherDialog;
    QDialog container(this);
    ditherDialog.setupUi(&container);

    if (guiderType != GUIDE_INTERNAL)
    {
        ditherDialog.coordinatesR->setEnabled(false);
        ditherDialog.x->setEnabled(false);
        ditherDialog.y->setEnabled(false);
    }

    if (targetChip)
    {
        int minX, maxX, minY, maxY, minW, maxW, minH, maxH;
        targetChip->getFrameMinMax(&minX, &maxX, &minY, &maxY, &minW, &maxW, &minH, &maxH);

        ditherDialog.x->setMinimum(minX);
        ditherDialog.x->setMaximum(maxX);
        ditherDialog.y->setMinimum(minY);
        ditherDialog.y->setMaximum(maxY);
    }

    ditherDialog.x->setValue(starCenter.x());
    ditherDialog.y->setValue(starCenter.y());

    if (container.exec() == QDialog::Accepted)
    {
        if (ditherDialog.magnitudeR->isChecked())
            m_GuiderInstance->dither(ditherDialog.magnitude->value());
        else
        {
            InternalGuider * const ig = dynamic_cast<InternalGuider *>(m_GuiderInstance);
            if (ig)
                ig->ditherXY(ditherDialog.x->value(), ditherDialog.y->value());
        }
    }
}

bool Guide::connectGuider()
{
    setStatus(GUIDE_IDLE);
    return m_GuiderInstance->Connect();
}

bool Guide::disconnectGuider()
{
    return m_GuiderInstance->Disconnect();
}

void Guide::initPlots()
{
    initDriftGraph();
    initCalibrationPlot();

    connect(rightLayout, &QSplitter::splitterMoved, this, &Ekos::Guide::handleVerticalPlotSizeChange);
    connect(driftSplitter, &QSplitter::splitterMoved, this, &Ekos::Guide::handleHorizontalPlotSizeChange);

    buildTarget();
}

void Guide::initDriftGraph()
{
    //Dragging and zooming settings
    // make bottom axis transfer its range to the top axis if the graph gets zoomed:
    connect(driftGraph->xAxis,  static_cast<void(QCPAxis::*)(const QCPRange &)>(&QCPAxis::rangeChanged),
            driftGraph->xAxis2, static_cast<void(QCPAxis::*)(const QCPRange &)>(&QCPAxis::setRange));
    // update the second vertical axis properly if the graph gets zoomed.
    connect(driftGraph->yAxis, static_cast<void(QCPAxis::*)(const QCPRange &)>(&QCPAxis::rangeChanged),
            [this]()
    {
        driftGraph->setCorrectionGraphScale(correctionSlider->value());
    });

    connect(driftGraph, &QCustomPlot::mouseMove, driftGraph, &GuideDriftGraph::mouseOverLine);
    connect(driftGraph, &QCustomPlot::mousePress, driftGraph, &GuideDriftGraph::mouseClicked);

    int scale =
        50;  //This is a scaling value between the left and the right axes of the driftGraph, it could be stored in kstars kcfg
    correctionSlider->setValue(scale);
}

void Guide::initCalibrationPlot()
{
    calibrationPlot->setBackground(QBrush(Qt::black));
    calibrationPlot->setSelectionTolerance(10);

    calibrationPlot->xAxis->setBasePen(QPen(Qt::white, 1));
    calibrationPlot->yAxis->setBasePen(QPen(Qt::white, 1));

    calibrationPlot->xAxis->setTickPen(QPen(Qt::white, 1));
    calibrationPlot->yAxis->setTickPen(QPen(Qt::white, 1));

    calibrationPlot->xAxis->setSubTickPen(QPen(Qt::white, 1));
    calibrationPlot->yAxis->setSubTickPen(QPen(Qt::white, 1));

    calibrationPlot->xAxis->setTickLabelColor(Qt::white);
    calibrationPlot->yAxis->setTickLabelColor(Qt::white);

    calibrationPlot->xAxis->setLabelColor(Qt::white);
    calibrationPlot->yAxis->setLabelColor(Qt::white);

    calibrationPlot->xAxis->setLabelFont(QFont(font().family(), 10));
    calibrationPlot->yAxis->setLabelFont(QFont(font().family(), 10));
    calibrationPlot->xAxis->setTickLabelFont(QFont(font().family(), 9));
    calibrationPlot->yAxis->setTickLabelFont(QFont(font().family(), 9));

    calibrationPlot->xAxis->setLabelPadding(2);
    calibrationPlot->yAxis->setLabelPadding(2);

    calibrationPlot->xAxis->grid()->setPen(QPen(QColor(140, 140, 140), 1, Qt::DotLine));
    calibrationPlot->yAxis->grid()->setPen(QPen(QColor(140, 140, 140), 1, Qt::DotLine));
    calibrationPlot->xAxis->grid()->setSubGridPen(QPen(QColor(80, 80, 80), 1, Qt::DotLine));
    calibrationPlot->yAxis->grid()->setSubGridPen(QPen(QColor(80, 80, 80), 1, Qt::DotLine));
    calibrationPlot->xAxis->grid()->setZeroLinePen(QPen(Qt::gray));
    calibrationPlot->yAxis->grid()->setZeroLinePen(QPen(Qt::gray));

    calibrationPlot->xAxis->setLabel(i18n("dx (pixels)"));
    calibrationPlot->yAxis->setLabel(i18n("dy (pixels)"));

    calibrationPlot->xAxis->setRange(-20, 20);
    calibrationPlot->yAxis->setRange(-20, 20);

    calibrationPlot->setInteractions(QCP::iRangeZoom);
    calibrationPlot->setInteraction(QCP::iRangeDrag, true);

    calibrationPlot->addGraph();
    calibrationPlot->graph(GuideGraph::G_RA)->setLineStyle(QCPGraph::lsNone);
    calibrationPlot->graph(GuideGraph::G_RA)->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssDisc,
            QPen(KStarsData::Instance()->colorScheme()->colorNamed("RAGuideError"), 2),
            QBrush(), 6));
    calibrationPlot->graph(GuideGraph::G_RA)->setName("RA+");

    calibrationPlot->addGraph();
    calibrationPlot->graph(GuideGraph::G_DEC)->setLineStyle(QCPGraph::lsNone);
    calibrationPlot->graph(GuideGraph::G_DEC)->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssCircle,
            QPen(Qt::white, 2),
            QBrush(), 4));
    calibrationPlot->graph(GuideGraph::G_DEC)->setName("RA-");

    calibrationPlot->addGraph();
    calibrationPlot->graph(GuideGraph::G_RA_HIGHLIGHT)->setLineStyle(QCPGraph::lsNone);
    calibrationPlot->graph(GuideGraph::G_RA_HIGHLIGHT)->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssPlus,
            QPen(Qt::white, 2),
            QBrush(), 6));
    calibrationPlot->graph(GuideGraph::G_RA_HIGHLIGHT)->setName("Backlash");

    calibrationPlot->addGraph();
    calibrationPlot->graph(GuideGraph::G_DEC_HIGHLIGHT)->setLineStyle(QCPGraph::lsNone);
    calibrationPlot->graph(GuideGraph::G_DEC_HIGHLIGHT)->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssDisc,
            QPen(KStarsData::Instance()->colorScheme()->colorNamed("DEGuideError"), 2),
            QBrush(), 6));
    calibrationPlot->graph(GuideGraph::G_DEC_HIGHLIGHT)->setName("DEC+");

    calibrationPlot->addGraph();
    calibrationPlot->graph(GuideGraph::G_RA_PULSE)->setLineStyle(QCPGraph::lsNone);
    calibrationPlot->graph(GuideGraph::G_RA_PULSE)->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssCircle,
            QPen(Qt::yellow, 2),
            QBrush(), 4));
    calibrationPlot->graph(GuideGraph::G_RA_PULSE)->setName("DEC-");

    calLabel = new QCPItemText(calibrationPlot);
    calLabel->setColor(QColor(255, 255, 255));
    calLabel->setPositionAlignment(Qt::AlignTop | Qt::AlignHCenter);
    calLabel->position->setType(QCPItemPosition::ptAxisRectRatio);
    calLabel->position->setCoords(0.5, 0);
    calLabel->setText("");
    calLabel->setFont(QFont(font().family(), 10));
    calLabel->setVisible(true);

    calRALabel = new QCPItemText(calibrationPlot);
    calRALabel->setText("RA");
    calRALabel->setColor(Qt::white);
    calRALabel->setPen(QPen(Qt::white, 1)); // Draw frame
    calRALabel->setVisible(false);
    calRAArrow = new QCPItemLine(calibrationPlot);
    calRAArrow->setPen(QPen(Qt::white, 1));
    calRAArrow->setHead(QCPLineEnding::esSpikeArrow);
    calRAArrow->setVisible(false);

    calDECLabel = new QCPItemText(calibrationPlot);
    calDECLabel->setText("DEC");
    calDECLabel->setColor(Qt::white); // Draw frame
    calDECLabel->setPen(QPen(Qt::white, 1));
    calDECLabel->setVisible(false);
    calDECArrow = new QCPItemLine(calibrationPlot);
    calDECArrow->setPen(QPen(Qt::white, 1));
    calDECArrow->setHead(QCPLineEnding::esSpikeArrow);
    calDECArrow->setVisible(false);

    calDecArrowStartX = 0;
    calDecArrowStartY = 0;

    calibrationPlot->resize(190, 190);
    calibrationPlot->replot();
}

void Guide::initView()
{
    guideStateWidget = new GuideStateWidget();
    guideInfoLayout->insertWidget(-1, guideStateWidget);

    m_GuideView.reset(new GuideView(guideWidget, FITS_GUIDE));
    m_GuideView->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_GuideView->setBaseSize(guideWidget->size());
    m_GuideView->createFloatingToolBar();
    QVBoxLayout *vlayout = new QVBoxLayout();
    vlayout->addWidget(m_GuideView.get());
    guideWidget->setLayout(vlayout);
    connect(m_GuideView.get(), &FITSView::trackingStarSelected, this, &Ekos::Guide::setTrackingStar);
    guideInfoLabel->setVisible(false);
    guideInfoText->setVisible(false);
}

void Guide::initConnections()
{
    // Exposure Timeout
    captureTimeout.setSingleShot(true);
    connect(&captureTimeout, &QTimer::timeout, this, &Ekos::Guide::processCaptureTimeout);

    // Setup Debounce timer to limit over-activation of settings changes
    m_DebounceTimer.setInterval(500);
    m_DebounceTimer.setSingleShot(true);
    connect(&m_DebounceTimer, &QTimer::timeout, this, &Guide::settleSettings);

    // A train switch or a connect updates the camera and optics in several steps: check the saved calibration
    // once they settled, see checkCalibrationOptics()
    m_SavedCalibrationCheckTimer.setInterval(2000);
    m_SavedCalibrationCheckTimer.setSingleShot(true);
    connect(&m_SavedCalibrationCheckTimer, &QTimer::timeout, this, &Guide::checkSavedCalibrationOptics);

    // Guiding Box Size
    connect(guideSquareSize, static_cast<void(QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this,
            &Ekos::Guide::updateTrackingBoxSize);

    // Dark Frame Check
    connect(guideDarkFrame, &QCheckBox::toggled, this, &Ekos::Guide::setDarkFrameEnabled);
    // Subframe check
    if(guiderType != GUIDE_PHD2) //For PHD2, this is handled in the configurePHD2Camera method
        connect(guideSubframe, &QCheckBox::toggled, this, &Ekos::Guide::setSubFrameEnabled);

    // Binning Combo Selection
    connect(guideBinning, static_cast<void(QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this,
            &Ekos::Guide::updateCCDBin);

    // RA/DEC Enable directions
    connect(rAGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onEnableDirRA);
    connect(dECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onEnableDirDEC);

    // N/W and W/E direction enable
    connect(northDECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);
    connect(southDECGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);
    connect(westRAGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);
    connect(eastRAGuideEnabled, &QCheckBox::toggled, this, &Ekos::Guide::onControlDirectionChanged);

    // Capture
    connect(captureB, &QPushButton::clicked, this, [this]()
    {
        m_State = GUIDE_CAPTURE;
        Q_EMIT newStatus(m_State);
        setBusy(true);

        if(guiderType == GUIDE_PHD2)
        {
            configurePHD2Camera();
            if(phd2Guider->isCurrentCameraNotInEkos())
                appendLogText(
                    i18n("The PHD2 camera is not available to Ekos, so you cannot see the captured images.  But you will still see the Guide Star Image when you guide."));
            else if(guideSubframe->isChecked())
            {
                appendLogText(
                    i18n("To receive PHD2 images other than the Guide Star Image, SubFrame must be unchecked.  Unchecking it now to enable your image captures.  You can re-enable it before Guiding"));
                guideSubframe->setChecked(false);
            }
            phd2Guider->captureSingleFrame();
        }
        else if (guiderType == GUIDE_INTERNAL)
            capture();
    });

    // Framing
    connect(loopB, &QPushButton::clicked, this, &Guide::loop);

    // Stop
    connect(stopB, &QPushButton::clicked, this, &Ekos::Guide::abort);

    // Clear Calibrate
    //connect(calibrateB, &QPushButton::clicked, this, &Ekos::Guide::calibrate()));
    connect(clearCalibrationB, &QPushButton::clicked, this, &Ekos::Guide::clearCalibration);

    // Guide
    connect(guideB, &QPushButton::clicked, this, &Ekos::Guide::guide);

    // Connect External Guide
    connect(externalConnectB, &QPushButton::clicked, this, [&]()
    {
        //setExternalGuiderBLOBEnabled(false);
        m_GuiderInstance->Connect();
    });
    connect(externalDisconnectB, &QPushButton::clicked, this, [&]()
    {
        //setExternalGuiderBLOBEnabled(true);
        m_GuiderInstance->Disconnect();
    });

    // Pulse Timer — fires after a pulse + delay in single-capture mode to trigger the next exposure.
    m_PulseTimer.setSingleShot(true);
    connect(&m_PulseTimer, &QTimer::timeout, this, &Ekos::Guide::capture);

    // Streaming pulse guard — single-shot timer used as an "in-flight" flag.
    // While active, processData() discards incoming stream frames so we never
    // compute a new guide correction before the previous pulse has completed.
    // No timeout slot is connected; the timer is used purely as an isActive() flag.
    m_streamingPulseGuard.setSingleShot(true);

    //This connects all the buttons and slider below the guide plots.
    connect(guiderAccuracyThreshold, static_cast<void(QDoubleSpinBox::*)(double)>(&QDoubleSpinBox::valueChanged), this,
            &Ekos::Guide::buildTarget);
    connect(guideSlider, &QSlider::sliderMoved, this, &Ekos::Guide::guideHistory);
    connect(latestCheck, &QCheckBox::toggled, this, &Ekos::Guide::setLatestGuidePoint);
    connect(rADisplayedOnGuideGraph, &QCheckBox::toggled, [this](bool isChecked)
    {
        driftGraph->toggleShowPlot(GuideGraph::G_RA, isChecked);
    });
    connect(dEDisplayedOnGuideGraph, &QCheckBox::toggled,  this, [this](bool isChecked)
    {
        driftGraph->toggleShowPlot(GuideGraph::G_DEC, isChecked);
    });
    connect(rACorrDisplayedOnGuideGraph, &QCheckBox::toggled,  this, [this](bool isChecked)
    {
        driftGraph->toggleShowPlot(GuideGraph::G_RA_PULSE, isChecked);
    });
    connect(dECorrDisplayedOnGuideGraph, &QCheckBox::toggled,  this, [this](bool isChecked)
    {
        driftGraph->toggleShowPlot(GuideGraph::G_DEC_PULSE, isChecked);
    });
    connect(sNRDisplayedOnGuideGraph, &QCheckBox::toggled,  this, [this](bool isChecked)
    {
        driftGraph->toggleShowPlot(GuideGraph::G_SNR, isChecked);
    });
    connect(rMSDisplayedOnGuideGraph, &QCheckBox::toggled,  this, [this](bool isChecked)
    {
        driftGraph->toggleShowPlot(GuideGraph::G_RMS, isChecked);
    });
    connect(correctionSlider, &QSlider::sliderMoved, driftGraph, &GuideDriftGraph::setCorrectionGraphScale);

    connect(manualDitherB, &QPushButton::clicked, this, &Guide::handleManualDither);

    connect(this, &Ekos::Guide::newStatus, guideStateWidget, &Ekos::GuideStateWidget::updateGuideStatus);

    // AI Guiding (Experimental): dropdown button below Clear Calibration.
    QMenu *aiMenu = new QMenu(this);
    connect(aiMenu->addAction(QIcon::fromTheme("tools-wizard"), i18n("AI Guiding Assistant...")),
            &QAction::triggered, this, [this]()
    {
        AIGuideWizard *wizard = getAIGuide();
        wizard->show();
        wizard->raise();  // for MacOS
        wizard->activateWindow(); // for Windows
    });
    connect(aiMenu->addAction(QIcon::fromTheme("document-open"), i18n("Load Weights...")),
            &QAction::triggered, this, &Ekos::Guide::loadAIWeights);
    aiAssistantB->setMenu(aiMenu);
    aiAssistantB->setAttribute(Qt::WA_LayoutUsesWidgetRect);

    // Mirror the AI feed-forward lifecycle onto the guide-state strip while AI-guiding.
    connect(internalGuider, &InternalGuider::newAIState, guideStateWidget, &Ekos::GuideStateWidget::updateAIStatus);
}

void Guide::removeDevice(const QSharedPointer<ISD::GenericDevice> &device)
{
    auto name = device->getDeviceName();

    device->disconnect(this);

    // Mounts
    if (m_Mount && m_Mount->getDeviceName() == name)
    {
        m_Mount->disconnect(this);
        m_Mount = nullptr;
    }


    // Cameras
    if (m_Camera && m_Camera->getDeviceName() == name)
    {
        m_Camera->disconnect(this);
        m_Camera = nullptr;
    }


    // Guiders
    if (m_Guider && m_Guider->getDeviceName() == name)
    {
        m_Guider->disconnect(this);
        m_Guider = nullptr;
    }

    // Adaptive Optics
    // FIXME AO are not yet utilized property in Guide module
    if (m_AO && m_AO->getDeviceName() == name)
    {
        m_AO->disconnect(this);
        m_AO = nullptr;
    }
}

void Guide::loop()
{
    m_State = GUIDE_LOOPING;
    Q_EMIT newStatus(m_State);

    setBusy(true);

    if(guiderType == GUIDE_PHD2)
    {
        configurePHD2Camera();
        if(phd2Guider->isCurrentCameraNotInEkos())
            appendLogText(
                i18n("The PHD2 camera is not available to Ekos, so you cannot see the captured images.  But you will still see the Guide Star Image when you guide."));
        else if(guideSubframe->isChecked())
        {
            appendLogText(
                i18n("To receive PHD2 images other than the Guide Star Image, SubFrame must be unchecked.  Unchecking it now to enable your image captures.  You can re-enable it before Guiding"));
            guideSubframe->setChecked(false);
        }
        phd2Guider->loop();
        stopB->setEnabled(true);
    }
    else if (guiderType == GUIDE_INTERNAL)
    {
        // Fresh loop: drop any lingering stream from a previous session so the selected
        // mode/depth applies cleanly and the driver's buffered frame is flushed.
        if (m_StreamingGuide)
            stopGuideStreaming();
        // Start streaming if enabled and camera supports it; otherwise fall back to single-frame captures.
        if (guideStreamMode->currentIndex() > 0 && m_Camera && m_Camera->hasVideoStream())
            startGuideStreaming();
        // In streaming mode frames arrive automatically — no initial capture needed.
        // In single-capture mode an explicit capture is required to start the loop.
        if (!m_StreamingGuide)
            capture();
    }
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
Ekos::AIGuideWizard *Guide::getAIGuide()
{
    if (!aIGuideWizard)
    {
        aIGuideWizard = new AIGuideWizard(m_AIGuideProtocol, this);
        connect(aIGuideWizard, &AIGuideWizard::trainInEkosLiveRequested, this, &Guide::newTrainingData);
        // Forward AI Guider progress/log/complete signals for EkosLive streaming
        connect(aIGuideWizard, &AIGuideWizard::aiGuideProgress, this, &Guide::newAIGuideProgress);
        connect(aIGuideWizard, &AIGuideWizard::aiGuideLog,      this, &Guide::newAIGuideLog);
        connect(aIGuideWizard, &AIGuideWizard::aiGuideComplete, this, &Guide::newAIGuideComplete);
    }
    return aIGuideWizard;
}

void Guide::updateTrainingWeight(bool success, const QJsonObject &result)
{
    if (!success)
    {
        appendLogText(i18n("EkosLive AI training failed: %1",
                           result.value("message").toString(i18n("unknown error"))));
        if (aIGuideWizard)
            aIGuideWizard->onTrainingResult(false, result);
        if (m_AIGuideProtocol)
            m_AIGuideProtocol->onTrainingResult(false, i18n("EkosLive AI training failed: %1",
                                                result.value("message").toString(i18n("unknown error"))));
        return;
    }

    // Cloud contract (confirmed against staging): success responses carry the trained weights under "weights".
    const QJsonObject weights = result.value("weights").isObject() ? result.value("weights").toObject() : result;

    const QString dir = KSPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(dir);
    const QString path = QDir(dir).filePath("ai_guider_weights.json");

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        appendLogText(i18n("Failed to save AI weights to %1", path));
        if (aIGuideWizard)
            aIGuideWizard->onTrainingResult(false, result);
        return;
    }
    file.write(QJsonDocument(weights).toJson(QJsonDocument::Indented));
    file.close();

    // Point the AI guider at the new weights; they load automatically the next time guiding starts.
    Options::setAIGuiderWeightsFile(QUrl::fromLocalFile(path));
    appendLogText(i18n("AI training complete. Weights saved to %1 and set as the active AI weights.", path));
    if (aIGuideWizard)
        aIGuideWizard->onTrainingResult(true, result);
    if (m_AIGuideProtocol)
        m_AIGuideProtocol->onTrainingResult(true, i18n("AI training complete. Weights saved to %1.", path));
}

void Guide::loadAIWeights()
{
    const QString startDir = Options::aIGuiderWeightsFile().toLocalFile();
    const QString path = QFileDialog::getOpenFileName(this, i18nc("@title:window", "Load AI Guider Weights"),
                         startDir, i18n("AI Weights (*.json)"));
    if (path.isEmpty())
        return;
    Options::setAIGuiderWeightsFile(QUrl::fromLocalFile(path));
    appendLogText(i18n("AI Guider weights set to %1. They will be applied the next time guiding starts.", path));
}

QVariantMap Guide::getAllSettings() const
{
    QVariantMap settings;

    // All Combo Boxes
    for (auto &oneWidget : findChildren<QComboBox * >())
        settings.insert(oneWidget->objectName(), KSUtils::comboSettingName(oneWidget));

    // All Double Spin Boxes
    for (auto &oneWidget : findChildren<QDoubleSpinBox * >())
        settings.insert(oneWidget->objectName(), oneWidget->value());

    // All Spin Boxes
    for (auto &oneWidget : findChildren<QSpinBox * >())
        settings.insert(oneWidget->objectName(), oneWidget->value());

    // All Checkboxes
    for (auto &oneWidget : findChildren<QCheckBox * >())
        settings.insert(oneWidget->objectName(), oneWidget->isChecked());

    return settings;
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Guide::setAllSettings(const QVariantMap &settings)
{
    // Disconnect settings that we don't end up calling syncSettings while
    // performing the changes.
    disconnectSettings();

    QSet<QString> comboKeys;

    for (auto &name : settings.keys())
    {
        // Combo
        auto comboBox = findChild<QComboBox*>(name);
        if (comboBox)
        {
            comboKeys.insert(name);
            syncControl(settings, name, comboBox);
            continue;
        }

        // Double spinbox
        auto doubleSpinBox = findChild<QDoubleSpinBox*>(name);
        if (doubleSpinBox)
        {
            syncControl(settings, name, doubleSpinBox);
            continue;
        }

        // spinbox
        auto spinBox = findChild<QSpinBox*>(name);
        if (spinBox)
        {
            syncControl(settings, name, spinBox);
            continue;
        }

        // checkbox
        auto checkbox = findChild<QCheckBox*>(name);
        if (checkbox)
        {
            syncControl(settings, name, checkbox);
            continue;
        }
    }

    // Sync to options. KSUtils::comboValueForGlobalSettings() stores the combo index
    // for integer-backed kcfg entries and the displayed text for String/Double entries
    // (e.g. timeSource/locationSource/focusBinning/guideBinning/alignISO), so a
    // text-valued option is never overwritten with a bare index.
    QVariantMap optionValues = settings;
    for (auto &key : comboKeys)
    {
        auto cb = findChild<QComboBox*>(key);
        // Skip combos that aren't populated yet (e.g. device-dependent combos
        // before the device connects). currentIndex() would be -1 in that
        // case, which must not overwrite the persisted option.
        if (!cb || cb->count() == 0 || cb->currentIndex() < 0)
        {
            optionValues.remove(key);
            continue;
        }
        optionValues[key] = KSUtils::comboValueForGlobalSettings(cb);
    }
    // The GPG period is restored in refreshOpticalTrain(), and only while it is estimated.
    optionValues.remove("gPGPeriod");
    KSUtils::setGlobalSettings(optionValues);

    // m_Settings and m_GlobalSettings keep the original string values, untranslated
    for (auto &key : settings.keys())
    {
        const auto value = KSUtils::comboSettingValue(key, settings[key]);
        m_Settings[key] = value;
        m_GlobalSettings[key] = value;
    }

    Q_EMIT settingsUpdated(getAllSettings());

    // Save to optical train specific settings as well
    OpticalTrainSettings::Instance()->setOpticalTrainID(OpticalTrainManager::Instance()->id(opticalTrainCombo->currentText()));
    OpticalTrainSettings::Instance()->setOneSetting(OpticalTrainSettings::Guide, m_Settings);

    // Restablish connections
    connectSettings();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
bool Guide::syncControl(const QVariantMap &settings, const QString &key, QWidget * widget)
{
    QSpinBox *pSB = nullptr;
    QDoubleSpinBox *pDSB = nullptr;
    QCheckBox *pCB = nullptr;
    QComboBox *pComboBox = nullptr;
    QRadioButton *pRadioButton = nullptr;
    bool ok = false;

    if ((pSB = qobject_cast<QSpinBox *>(widget)))
    {
        const int value = settings[key].toInt(&ok);
        if (ok)
        {
            pSB->setValue(value);
            return true;
        }
    }
    else if ((pDSB = qobject_cast<QDoubleSpinBox *>(widget)))
    {
        const double value = settings[key].toDouble(&ok);
        if (ok)
        {
            pDSB->setValue(value);
            return true;
        }
    }
    else if ((pCB = qobject_cast<QCheckBox *>(widget)))
    {
        const bool value = settings[key].toBool();
        if (value != pCB->isChecked())
            pCB->setChecked(value);
        return true;
    }
    else if ((pRadioButton = qobject_cast<QRadioButton *>(widget)))
    {
        const bool value = settings[key].toBool();
        if (value)
            pRadioButton->setChecked(true);
        return true;
    }
    // ONLY FOR STRINGS, not INDEX
    else if ((pComboBox = qobject_cast<QComboBox *>(widget)))
    {
        const QString value = settings[key].toString();
        KSUtils::setComboSetting(pComboBox, value);
        return true;
    }

    return false;
};

void Guide::setupOpticalTrainManager()
{
    connect(OpticalTrainManager::Instance(), &OpticalTrainManager::updated, this, &Guide::refreshOpticalTrain);
    connect(trainB, &QPushButton::clicked, this, [this]()
    {
        OpticalTrainManager::Instance()->openEditor(opticalTrainCombo->currentText());
    });
    connect(opticalTrainCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index)
    {
        if (guiderType == GUIDE_PHD2 && m_GuiderInstance->isConnected())
        {
            appendLogText(i18n("Cannot change active optical train while PHD2 is connected"));
            return;
        }

        ProfileSettings::Instance()->setOneSetting(ProfileSettings::GuideOpticalTrain,
                OpticalTrainManager::Instance()->id(opticalTrainCombo->itemText(index)));
        refreshOpticalTrain();
        Q_EMIT trainChanged();
    });
}

void Guide::refreshOpticalTrain()
{
    opticalTrainCombo->blockSignals(true);
    opticalTrainCombo->clear();
    opticalTrainCombo->addItems(OpticalTrainManager::Instance()->getTrainNames());
    trainB->setEnabled(true);

    QVariant trainID = ProfileSettings::Instance()->getOneSetting(ProfileSettings::GuideOpticalTrain);

    if (trainID.isValid())
    {
        auto id = trainID.toUInt();

        // If train not found, select the first one available.
        if (OpticalTrainManager::Instance()->exists(id) == false)
        {
            qCWarning(KSTARS_EKOS_GUIDE) << "Optical train doesn't exist for id" << id;
            id = OpticalTrainManager::Instance()->id(opticalTrainCombo->itemText(0));
        }

        auto name = OpticalTrainManager::Instance()->name(id);

        opticalTrainCombo->setCurrentText(name);

        auto scope = OpticalTrainManager::Instance()->getScope(name);
        m_FocalLength = scope["focal_length"].toDouble(-1);
        m_Aperture = scope["aperture"].toDouble(-1);
        m_FocalRatio = scope["focal_ratio"].toDouble(-1);
        m_Reducer = OpticalTrainManager::Instance()->getReducer(name);

        // DSLR Lens Aperture
        if (m_Aperture < 0 && m_FocalRatio > 0)
            m_Aperture = m_FocalLength / m_FocalRatio;

        auto mount = OpticalTrainManager::Instance()->getMount(name);
        setMount(mount);

        auto camera = OpticalTrainManager::Instance()->getCamera(name);
        if (camera)
        {
            if (guiderType == GUIDE_INTERNAL)
                starCenter = QVector3D();

            camera->setScopeInfo(m_FocalLength * m_Reducer, m_Aperture);
            opticalTrainCombo->setToolTip(QString("%1 @ %2").arg(camera->getDeviceName(), scope["name"].toString()));
        }
        setCamera(camera);

        syncTelescopeInfo();

        auto guider = OpticalTrainManager::Instance()->getGuider(name);
        setGuider(guider);

        auto ao = OpticalTrainManager::Instance()->getAdaptiveOptics(name);
        setAdaptiveOptics(ao);

        // Load train settings
        OpticalTrainSettings::Instance()->setOpticalTrainID(id);
        auto settings = OpticalTrainSettings::Instance()->getOneSetting(OpticalTrainSettings::Guide);
        bool reported = false;
        if (settings.isValid())
        {
            auto map = settings.toJsonObject().toVariantMap();
            if (map != m_Settings)
            {
                m_Settings.clear();
                setAllSettings(map);
                reported = true;
            }
        }
        else
            m_Settings = m_GlobalSettings;

        // setAllSettings() reports the settings. Without it, report them here: the train itself has changed.
        if (!reported)
            Q_EMIT settingsUpdated(getAllSettings());

        // Restore the periodic-error period length used by Predictive Guiding (GPG) that was
        // learned and stored for this optical train. Storing it per train lets a worm-gear
        // mount and a harmonic-drive mount (which have very different periodic-error periods)
        // each keep their own value instead of sharing a single global setting.
        // The value is only stored while the period is estimated (see saveGPGPeriod()), so only
        // restore it then: with the estimation off the user's own period must not be overwritten
        // by a period learned earlier, e.g. with another mount.
        if (m_Settings.contains("gPGPeriod") && Options::gPGEstimatePeriod())
            Options::setGPGPeriod(m_Settings["gPGPeriod"].toDouble());
    }

    opticalTrainCombo->blockSignals(false);
}

void Guide::loadGlobalSettings()
{
    QString key;
    QVariant value;

    QVariantMap settings;
    // All Combo Boxes
    for (auto &oneWidget : findChildren<QComboBox * >())
    {
        if (oneWidget->objectName() == "opticalTrainCombo")
            continue;

        key = oneWidget->objectName();
        value = Options::self()->property(key.toLatin1());
        if (value.isValid() && oneWidget->count() > 0)
        {
            KSUtils::setComboSetting(oneWidget, value.toString());
            settings[key] = value;
        }
    }

    // All Double Spin Boxes
    for (auto &oneWidget : findChildren<QDoubleSpinBox * >())
    {
        key = oneWidget->objectName();
        value = Options::self()->property(key.toLatin1());
        if (value.isValid())
        {
            oneWidget->setValue(value.toDouble());
            settings[key] = value;
        }
    }

    // All Spin Boxes
    for (auto &oneWidget : findChildren<QSpinBox * >())
    {
        key = oneWidget->objectName();
        value = Options::self()->property(key.toLatin1());
        if (value.isValid())
        {
            oneWidget->setValue(value.toInt());
            settings[key] = value;
        }
    }

    // All Checkboxes
    for (auto &oneWidget : findChildren<QCheckBox * >())
    {
        key = oneWidget->objectName();
        value = Options::self()->property(key.toLatin1());
        if (value.isValid())
        {
            oneWidget->setChecked(value.toBool());
            settings[key] = value;
        }
    }
    // All checkable Push Buttons
    for (auto &oneWidget : findChildren<QPushButton * >())
    {
        if (!oneWidget->isCheckable())
            continue;

        key = oneWidget->objectName();
        value = Options::self()->property(key.toLatin1());
        if (value.isValid())
        {
            oneWidget->setChecked(value.toBool());
            settings[key] = value;
        }
    }

    m_GlobalSettings = m_Settings = settings;
}

void Guide::connectSettings()
{
    // All Combo Boxes
    for (auto &oneWidget : findChildren<QComboBox * >())
        connect(oneWidget, QOverload<int>::of(&QComboBox::activated), this, &Ekos::Guide::syncSettings);

    // All Double Spin Boxes
    for (auto &oneWidget : findChildren<QDoubleSpinBox * >())
        connect(oneWidget, &QDoubleSpinBox::editingFinished, this, &Ekos::Guide::syncSettings);

    // All Spin Boxes
    for (auto &oneWidget : findChildren<QSpinBox * >())
        connect(oneWidget, &QSpinBox::editingFinished, this, &Ekos::Guide::syncSettings);

    // All Checkboxes
    for (auto &oneWidget : findChildren<QCheckBox * >())
        connect(oneWidget, &QCheckBox::toggled, this, &Ekos::Guide::syncSettings);

    // All Radio buttons
    for (auto &oneWidget : findChildren<QRadioButton * >())
        connect(oneWidget, &QRadioButton::toggled, this, &Ekos::Guide::syncSettings);

    // All checkable Push buttons
    for (auto &oneWidget : findChildren<QPushButton * >())
        if (oneWidget->isCheckable())
            connect(oneWidget, &QRadioButton::toggled, this, &Ekos::Guide::syncSettings);

    // Train combo box should NOT be synced.
    disconnect(opticalTrainCombo, QOverload<int>::of(&QComboBox::activated), this, &Ekos::Guide::syncSettings);
}

void Guide::disconnectSettings()
{
    // All Combo Boxes
    for (auto &oneWidget : findChildren<QComboBox * >())
        disconnect(oneWidget, QOverload<int>::of(&QComboBox::activated), this, &Ekos::Guide::syncSettings);

    // All Double Spin Boxes
    for (auto &oneWidget : findChildren<QDoubleSpinBox * >())
        disconnect(oneWidget, &QDoubleSpinBox::editingFinished, this, &Ekos::Guide::syncSettings);

    // All Spin Boxes
    for (auto &oneWidget : findChildren<QSpinBox * >())
        disconnect(oneWidget, &QSpinBox::editingFinished, this, &Ekos::Guide::syncSettings);

    // All Checkboxes
    for (auto &oneWidget : findChildren<QCheckBox * >())
        disconnect(oneWidget, &QCheckBox::toggled, this, &Ekos::Guide::syncSettings);

    // All Radio buttons
    for (auto &oneWidget : findChildren<QRadioButton * >())
        disconnect(oneWidget, &QRadioButton::toggled, this, &Ekos::Guide::syncSettings);

    // All checkable Push buttons
    for (auto &oneWidget : findChildren<QPushButton * >())
        if (oneWidget->isCheckable())
            disconnect(oneWidget, &QRadioButton::toggled, this, &Ekos::Guide::syncSettings);
}

void Guide::updateSetting(const QString &key, const QVariant &value)
{
    // Save immediately
    Options::self()->setProperty(key.toLatin1(), value);
    m_Settings[key] = value;
    m_GlobalSettings[key] = value;

    m_DebounceTimer.start();
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Guide::saveGPGPeriod()
{
    // Predictive Guiding (GPG) learns the mount's periodic-error period length while guiding
    // and keeps the current estimate in Options::gPGPeriod(). Persist it into the active
    // optical train so that the value is retained per mount/gear across sessions. This is
    // what allows very different mounts (e.g. worm-gear vs. harmonic-drive) to each keep an
    // appropriate period rather than overwriting a single shared global value.
    if (guiderType != GUIDE_INTERNAL)
        return;
    if (Options::rAGuidePulseAlgorithm() != OpsGuide::GPG_ALGORITHM || !Options::gPGEstimatePeriod())
        return;

    updateSetting("gPGPeriod", Options::gPGPeriod());
}

///////////////////////////////////////////////////////////////////////////////////////////
///
///////////////////////////////////////////////////////////////////////////////////////////
void Guide::settleSettings()
{
    Options::self()->save();
    Q_EMIT settingsUpdated(getAllSettings());
    // Save to optical train specific settings as well
    OpticalTrainSettings::Instance()->setOpticalTrainID(OpticalTrainManager::Instance()->id(opticalTrainCombo->currentText()));
    OpticalTrainSettings::Instance()->setOneSetting(OpticalTrainSettings::Guide, m_Settings);
}

void Guide::syncSettings()
{
    QDoubleSpinBox *dsb = nullptr;
    QSpinBox *sb = nullptr;
    QCheckBox *cb = nullptr;
    QComboBox *cbox = nullptr;
    QRadioButton *rb = nullptr;
    QPushButton *pb = nullptr;

    QString key;
    QVariant value;

    if ( (dsb = qobject_cast<QDoubleSpinBox * >(sender())))
    {
        key = dsb->objectName();
        value = dsb->value();

    }
    else if ( (sb = qobject_cast<QSpinBox * >(sender())))
    {
        key = sb->objectName();
        value = sb->value();
    }
    else if ( (cb = qobject_cast<QCheckBox * >(sender())))
    {
        key = cb->objectName();
        value = cb->isChecked();
    }
    else if ( (cbox = qobject_cast<QComboBox * >(sender())))
    {
        key = cbox->objectName();
        value = KSUtils::comboSettingName(cbox);
    }
    else if ( (rb = qobject_cast<QRadioButton * >(sender())))
    {
        key = rb->objectName();
        if (rb->isChecked() == false)
        {
            m_Settings.remove(key);
            return;
        }
        value = true;
    }
    else if (((pb = qobject_cast<QPushButton * >(sender())) && pb->isCheckable()))
    {
        key = pb->objectName();
        value = pb->isChecked();
    }

    updateSetting(key, value);
}


}
