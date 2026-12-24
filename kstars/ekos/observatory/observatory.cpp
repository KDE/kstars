/*  Ekos Observatory Module
    SPDX-FileCopyrightText: Wolfgang Reissenberger <sterne-jaeger@t-online.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "observatory.h"
#include "Options.h"

#include "ekos_observatory_debug.h"

#include <QToolTip>
#include "qtcompat.h"
#include <QButtonGroup>
#include <QSignalBlocker>

namespace Ekos
{
Observatory::Observatory()
{
    m_Process = new ObservatoryProcess(this);
    connect(m_Process, &ObservatoryProcess::newLog, this, &Observatory::newLog);
    connect(m_Process, &ObservatoryProcess::newStatus, this, &Observatory::showWeatherStatus);
    connect(m_Process, &ObservatoryProcess::newStatus, this, &Observatory::newStatus);
    connect(m_Process, &ObservatoryProcess::newWeatherData, this, &Observatory::newWeatherData);
    connect(m_Process, &ObservatoryProcess::newWeatherData, this, &Observatory::updateSensorData);
    // The list shows the process's sources. Choosing one in the list makes it the default.
    connect(m_Process, &ObservatoryProcess::weatherSourceAdded, this, [this](const QString & name)
    {
        QSignalBlocker blocker(weatherSourceCombo);
        weatherSourceCombo->addItem(name);
    });
    connect(m_Process, &ObservatoryProcess::weatherSourceRemoved, this, [this](const QString & name)
    {
        QSignalBlocker blocker(weatherSourceCombo);
        weatherSourceCombo->removeItem(weatherSourceCombo->findText(name));
    });
    connect(m_Process, &ObservatoryProcess::weatherSourceChanged, this, &Observatory::initWeather);
    connect(m_Process, &ObservatoryProcess::weatherSourceReady, this, &Observatory::startupWeather);
    connect(m_Process, &ObservatoryProcess::weatherSourceDisconnected, this, &Observatory::shutdownWeather);
    connect(m_Process, &ObservatoryProcess::sensorHistoryCleared, this, [this]()
    {
        if (selectedSensorID.isEmpty())
            return;
        // the last reading kept, then the graph rebuilt from the history
        if (!m_Process->sensorHistory(selectedSensorID).isEmpty())
            showSensorReading(selectedSensorID);
        selectedSensorChanged(selectedSensorID);
    });

    setupUi(this);

    // status control
    //setObseratoryStatusControl(m_StatusControl);
    // update UI for status control
    connect(useDomeCB, &QCheckBox::clicked, this, &Ekos::Observatory::statusControlSettingsChanged);
    connect(useShutterCB, &QCheckBox::clicked, this, &Ekos::Observatory::statusControlSettingsChanged);
    connect(useWeatherCB, &QCheckBox::clicked, this, &Ekos::Observatory::statusControlSettingsChanged);
    // ready button deactivated
    statusReadyButton->setEnabled(false);

    // weather controls
    // stopping the scheduler on a warning or an alert is not implemented yet
    weatherWarningSchedulerCB->setVisible(false);
    weatherAlertSchedulerCB->setVisible(false);
    connect(weatherWarningShutterCB, &QCheckBox::clicked, this, &Observatory::weatherWarningSettingsChanged);
    connect(weatherWarningDomeCB, &QCheckBox::clicked, this, &Observatory::weatherWarningSettingsChanged);
    connect(weatherWarningDelaySB, static_cast<void (QSpinBox::*)(int)>(&QSpinBox::valueChanged), [this](int i)
    {
        Q_UNUSED(i)
        weatherWarningSettingsChanged();
    });

    connect(weatherAlertShutterCB, &QCheckBox::clicked, this, &Observatory::weatherAlertSettingsChanged);
    connect(weatherAlertDomeCB, &QCheckBox::clicked, this, &Observatory::weatherAlertSettingsChanged);
    connect(weatherAlertDelaySB, static_cast<void (QSpinBox::*)(int)>(&QSpinBox::valueChanged), [this](int i)
    {
        Q_UNUSED(i)
        weatherAlertSettingsChanged();
    });

    // read the default values
    m_autoScaleValues = Options::weatherAutoScaleValues();

    connect(weatherSourceCombo, &QComboBox::currentTextChanged, this, &Observatory::setWeatherDefaultSource);

    // initialize the weather sensor data group box
    sensorDataBoxLayout = new QGridLayout();
    sensorData->setLayout(sensorDataBoxLayout);

    initSensorGraphs();

    connect(weatherWarningBox, &QGroupBox::clicked, m_Process, &ObservatoryProcess::setWarningActionsActive);
    connect(weatherAlertBox, &QGroupBox::clicked, m_Process, &ObservatoryProcess::setAlertActionsActive);

    connect(clearGraphHistory, &QPushButton::clicked, m_Process, &ObservatoryProcess::clearSensorHistory);
    connect(autoscaleValuesCB, &QCheckBox::clicked, [this](bool checked)
    {
        setAutoScaleValues(checked);
        refreshSensorGraph();
    });
    connect(&weatherStatusTimer, &QTimer::timeout, [this]()
    {
        weatherWarningStatusLabel->setText(getWarningActionsStatus());
        weatherAlertStatusLabel->setText(getAlertActionsStatus());
    });

    connectDomeButtons();


}

bool Observatory::setDome(ISD::Dome *device)
{
    if (m_Dome == device)
        return false;

    if (m_Dome)
        m_Dome->disconnect(this);

    m_Dome = device;
    m_DomeDisconnected = false;
    m_Process->setDome(device);

    // No dome: forget it, as when it is removed
    if (!m_Dome)
    {
        shutdownDome();
        return true;
    }

    // Connect signals
    connectDomeSignals();

    initDomeControls();

    return true;
}

void Observatory::initDomeControls()
{
    domeBox->setEnabled(true);

    if (m_Dome->canPark())
    {
        domePark->setEnabled(true);
        domeUnpark->setEnabled(true);
    }
    else
    {
        domePark->setEnabled(false);
        domeUnpark->setEnabled(false);
    }

    enableMotionControl(true);

    if (m_Dome->isRolloffRoof())
    {
        SlavingBox->setVisible(false);
        domeAzimuthPosition->setText(i18nc("Not Applicable", "N/A"));
    }
    else
    {
        // initialize the dome motion controls
        domeAzimuthChanged(m_Dome->position());

        // slaving
        showAutoSync(m_Dome->isAutoSync());
    }

    // shutter handling
    if (m_Dome->hasShutter())
    {
        shutterBox->setVisible(true);
        shutterBox->setEnabled(true);
        shutterClosed->setEnabled(true);
        shutterOpen->setEnabled(true);
        setShutterStatus(m_Dome->shutterStatus());
        useShutterCB->setVisible(true);
    }
    else
    {
        shutterBox->setVisible(false);
        weatherWarningShutterCB->setVisible(false);
        weatherAlertShutterCB->setVisible(false);
        useShutterCB->setVisible(false);
    }

    // abort button should always be available
    motionAbortButton->setEnabled(true);

    statusDefinitionBox->setVisible(true);
    statusDefinitionBox->setEnabled(true);

    // update the dome parking status
    setDomeParkStatus(m_Dome->parkStatus());

    // enable the UI controls for dome weather actions
    initWeatherActions(m_Dome && m_Process->weatherSource());
}

void Observatory::shutdownDome()
{
    m_DomeDisconnected = true;

    shutterBox->setEnabled(false);
    shutterBox->setVisible(false);
    domePark->setEnabled(false);
    domeUnpark->setEnabled(false);
    shutterClosed->setEnabled(false);
    shutterOpen->setEnabled(false);

    if (m_Dome)
        disconnect(m_Dome);

    // disable the UI controls for dome weather actions
    initWeatherActions(false);
    statusDefinitionBox->setVisible(false);
    domeBox->setEnabled(false);
}

void Observatory::startupDome()
{
    // A driver defines its properties again only after it reports the connection, and ISD::Dome forgets that the
    // dome can park when it disconnects. Once the dome is ready, the controls can be shown as setDome() shows them.
    if (m_Dome == nullptr || !m_DomeDisconnected)
        return;

    m_DomeDisconnected = false;
    initDomeControls();
}

void Observatory::connectDomeSignals()
{
    if (!m_Dome)
        return;

    // Disconnect first to avoid duplicate connections if called multiple times
    disconnect(m_Dome, nullptr, this, nullptr);

    // The properties of a dome that connects again are only known once it is ready
    connect(m_Dome, &ISD::Dome::ready, this, &Ekos::Observatory::startupDome);
    connect(m_Dome, &ISD::Dome::Disconnected, this, &Ekos::Observatory::shutdownDome);

    connect(m_Dome, &ISD::Dome::newStatus, this, &Ekos::Observatory::setDomeStatus);
    connect(m_Dome, &ISD::Dome::newParkStatus, this, &Ekos::Observatory::setDomeParkStatus);
    connect(m_Dome, &ISD::Dome::newShutterStatus, this, &Ekos::Observatory::setShutterStatus);
    connect(m_Dome, &ISD::Dome::positionChanged, this, &Ekos::Observatory::domeAzimuthChanged);
    connect(m_Dome, &ISD::Dome::newAutoSyncStatus, this, &Ekos::Observatory::showAutoSync);
}

void Observatory::connectDomeButtons()
{
    // Connected once, for whichever dome is current. Connecting them each time a dome connects made every click send
    // its command again for each connection.

    // motion controls
    connect(motionMoveAbsButton, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome)
            m_Dome->setPosition(absoluteMotionSB->value());
    });
    connect(motionMoveRelButton, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome)
            m_Dome->setRelativePosition(relativeMotionSB->value());
    });

    // abort button
    connect(motionAbortButton, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome)
            m_Dome->abort();
    });

    // dome motion buttons
    connect(motionCWButton, &QPushButton::clicked, this, [this](bool checked)
    {
        if (m_Dome)
            m_Dome->moveDome(ISD::Dome::DOME_CW, checked ? ISD::Dome::MOTION_START : ISD::Dome::MOTION_STOP);
    });
    connect(motionCCWButton, &QPushButton::clicked, this, [this](bool checked)
    {
        if (m_Dome)
            m_Dome->moveDome(ISD::Dome::DOME_CCW, checked ? ISD::Dome::MOTION_START : ISD::Dome::MOTION_STOP);
    });

    // Park/Unpark buttons
    connect(domePark, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome && m_Dome->canPark())
            m_Dome->park();
    });
    connect(domeUnpark, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome && m_Dome->canPark())
            m_Dome->unpark();
    });

    // Slaving buttons (only if not rolloff)
    connect(slavingEnableButton, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome && !m_Dome->isRolloffRoof())
            enableAutoSync(true);
    });
    connect(slavingDisableButton, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome && !m_Dome->isRolloffRoof())
            enableAutoSync(false);
    });

    // Shutter buttons (only if has shutter)
    connect(shutterOpen, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome && m_Dome->hasShutter())
            m_Dome->openShutter();
    });
    connect(shutterClosed, &QPushButton::clicked, this, [this]()
    {
        if (m_Dome && m_Dome->hasShutter())
            m_Dome->closeShutter();
    });
}

void Observatory::setDomeStatus(ISD::Dome::Status status)
{
    qCDebug(KSTARS_EKOS_OBSERVATORY) << "Setting dome status to " << status;

    switch (status)
    {
        case ISD::Dome::DOME_ERROR:
            appendLogText(i18n("%1 error. See INDI log for details.",
                               m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome")));
            motionCWButton->setChecked(false);
            motionCCWButton->setChecked(false);
            break;

        case ISD::Dome::DOME_IDLE:
            motionCWButton->setChecked(false);
            motionCWButton->setEnabled(true);
            motionCCWButton->setChecked(false);
            motionCCWButton->setEnabled(true);

            appendLogText(i18n("%1 is idle.", m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome")));
            break;

        case ISD::Dome::DOME_MOVING_CW:
            motionCWButton->setChecked(true);
            motionCWButton->setEnabled(false);
            motionCCWButton->setChecked(false);
            motionCCWButton->setEnabled(true);
            if (m_Dome->isRolloffRoof())
            {
                domeAzimuthPosition->setText(i18n("Opening"));
                toggleButtons(domeUnpark, i18n("Unparking"), domePark, i18n("Park"));
                appendLogText(i18n("Rolloff roof opening..."));
            }
            else
            {
                appendLogText(i18n("Dome is moving clockwise..."));
            }
            break;

        case ISD::Dome::DOME_MOVING_CCW:
            motionCWButton->setChecked(false);
            motionCWButton->setEnabled(true);
            motionCCWButton->setChecked(true);
            motionCCWButton->setEnabled(false);
            if (m_Dome->isRolloffRoof())
            {
                domeAzimuthPosition->setText(i18n("Closing"));
                toggleButtons(domePark, i18n("Parking"), domeUnpark, i18n("Unpark"));
                appendLogText(i18n("Rolloff roof is closing..."));
            }
            else
            {
                appendLogText(i18n("Dome is moving counter clockwise..."));
            }
            break;

        case ISD::Dome::DOME_PARKED:
            setDomeParkStatus(ISD::PARK_PARKED);

            appendLogText(i18n("%1 is parked.", m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome")));
            break;

        case ISD::Dome::DOME_PARKING:
            toggleButtons(domePark, i18n("Parking"), domeUnpark, i18n("Unpark"));
            motionCWButton->setEnabled(true);

            if (m_Dome->isRolloffRoof())
                domeAzimuthPosition->setText(i18n("Closing"));
            else
                enableMotionControl(false);

            motionCWButton->setChecked(false);
            motionCCWButton->setChecked(true);

            appendLogText(i18n("%1 is parking...", m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome")));
            break;

        case ISD::Dome::DOME_UNPARKING:
            toggleButtons(domeUnpark, i18n("Unparking"), domePark, i18n("Park"));
            motionCCWButton->setEnabled(true);

            if (m_Dome->isRolloffRoof())
                domeAzimuthPosition->setText(i18n("Opening"));
            else
                enableMotionControl(false);

            motionCWButton->setChecked(true);
            motionCCWButton->setChecked(false);

            appendLogText(i18n("%1 is unparking...", m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome")));
            break;

        case ISD::Dome::DOME_TRACKING:
            // The motion has ended: a checked button would send a stop on its next click
            enableMotionControl(true);
            motionCWButton->setEnabled(true);
            motionCWButton->setChecked(false);
            motionCCWButton->setChecked(false);
            appendLogText(i18n("%1 is tracking.", m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome")));
            break;
    }
}

void Observatory::setDomeParkStatus(ISD::ParkStatus status)
{
    qCDebug(KSTARS_EKOS_OBSERVATORY) << "Setting dome park status to " << status;
    switch (status)
    {
        case ISD::PARK_UNPARKED:
            activateButton(domePark, i18n("Park"));
            buttonPressed(domeUnpark, i18n("Unparked"));
            motionCWButton->setChecked(false);
            motionCWButton->setEnabled(true);
            motionCCWButton->setChecked(false);

            if (m_Dome->isRolloffRoof())
                domeAzimuthPosition->setText(i18nc("Rolloff roof state", "Open"));
            else
                enableMotionControl(true);
            break;

        case ISD::PARK_PARKED:
            buttonPressed(domePark, i18n("Parked"));
            activateButton(domeUnpark, i18n("Unpark"));
            motionCWButton->setChecked(false);
            motionCCWButton->setChecked(false);
            motionCCWButton->setEnabled(false);

            if (m_Dome->isRolloffRoof())
                domeAzimuthPosition->setText(i18n("Closed"));
            else
                enableMotionControl(false);
            break;

        case ISD::PARK_ERROR:
            // Parking or unparking failed: offer both again. ISD::Dome does not say which one failed.
            activateButton(domePark, i18n("Park"));
            activateButton(domeUnpark, i18n("Unpark"));
            motionCWButton->setChecked(false);
            motionCCWButton->setChecked(false);

            if (m_Dome->isRolloffRoof())
                // the roof may have stopped part-way
                domeAzimuthPosition->setText(i18nc("Rolloff roof state", "Unknown"));
            enableMotionControl(true);

            appendLogText(i18n("%1 parking or unparking failed. See INDI log for details.",
                               m_Dome->isRolloffRoof() ? i18n("Rolloff roof") : i18n("Dome")));
            break;

        default:
            break;
    }
}


void Observatory::setShutterStatus(ISD::Dome::ShutterStatus status)
{
    qCDebug(KSTARS_EKOS_OBSERVATORY) << "Setting shutter status to " << status;

    switch (status)
    {
        case ISD::Dome::SHUTTER_OPEN:
            buttonPressed(shutterOpen, i18n("Opened"));
            activateButton(shutterClosed, i18n("Close"));
            appendLogText(i18n("Shutter is open."));
            break;

        case ISD::Dome::SHUTTER_OPENING:
            toggleButtons(shutterOpen, i18n("Opening"), shutterClosed, i18n("Close"));
            appendLogText(i18n("Shutter is opening..."));
            break;

        case ISD::Dome::SHUTTER_CLOSED:
            buttonPressed(shutterClosed, i18n("Closed"));
            activateButton(shutterOpen, i18nc("Shutter action", "Open"));
            appendLogText(i18n("Shutter is closed."));
            break;
        case ISD::Dome::SHUTTER_CLOSING:
            toggleButtons(shutterClosed, i18n("Closing"), shutterOpen, i18nc("Shutter action", "Open"));
            appendLogText(i18n("Shutter is closing..."));
            break;
        default:
            break;
    }
}

void Observatory::enableWeather(bool enable)
{
    weatherBox->setEnabled(enable);
    clearGraphHistory->setVisible(enable);
    clearGraphHistory->setEnabled(enable);
    autoscaleValuesCB->setVisible(enable);
    sensorData->setVisible(enable);
    sensorGraphs->setVisible(enable);
}

bool Observatory::addWeatherSource(ISD::Weather *device)
{
    return m_Process->addWeatherSource(device);
}

void Observatory::enableMotionControl(bool enabled)
{
    MotionBox->setEnabled(enabled);

    // absolute motion controls
    if (m_Dome->canAbsoluteMove())
    {
        motionMoveAbsButton->setEnabled(enabled);
        absoluteMotionSB->setEnabled(enabled);
    }
    else
    {
        motionMoveAbsButton->setEnabled(false);
        absoluteMotionSB->setEnabled(false);
    }

    // relative motion controls
    if (m_Dome->canRelativeMove())
    {
        motionMoveRelButton->setEnabled(enabled);
        relativeMotionSB->setEnabled(enabled);
        motionCWButton->setEnabled(enabled);
        motionCCWButton->setEnabled(enabled);
    }
    else
    {
        motionMoveRelButton->setEnabled(false);
        relativeMotionSB->setEnabled(false);
        motionCWButton->setEnabled(false);
        motionCCWButton->setEnabled(false);
    }

    // special case for rolloff roofs
    if (m_Dome->isRolloffRoof())
    {
        motionCWButton->setText(i18nc("Rolloff roof action", "Open"));
        motionCWButton->setToolTip(QString());
        motionCCWButton->setText(i18n("Close"));
        motionCCWButton->setToolTip(QString());
        motionCWButton->setEnabled(enabled);
        motionCCWButton->setEnabled(enabled);
        motionMoveAbsButton->setVisible(false);
        motionMoveRelButton->setVisible(false);
        absoluteMotionSB->setVisible(false);
        relativeMotionSB->setVisible(false);
    }
}

void Observatory::enableAutoSync(bool enabled)
{
    if (m_Dome == nullptr)
        showAutoSync(false);
    else
    {
        m_Dome->setAutoSync(enabled);
        showAutoSync(enabled);
    }
}

void Observatory::showAutoSync(bool enabled)
{
    slavingEnableButton->setChecked(enabled);
    slavingDisableButton->setChecked(! enabled);
}

void Observatory::initWeather()
{
    {
        QSignalBlocker blocker(weatherSourceCombo);
        weatherSourceCombo->setCurrentText(m_Process->weatherSource()->getDeviceName());
    }

    // Must delete all the Buttons and Line-edits
    for (auto &oneWidget : sensorDataWidgets)
    {
        auto pair = oneWidget.second;
        sensorDataBoxLayout->removeWidget(pair->first);
        sensorDataBoxLayout->removeWidget(pair->second);
        pair->first->deleteLater();
        pair->second->deleteLater();
        delete pair;
    }
    sensorDataWidgets.clear();

    // The process forgot the readings of the previous source
    selectedSensorID.clear();
    sensorGraphs->graph()->data()->clear();
    sensorGraphs->replot();

    autoscaleValuesCB->setChecked(autoScaleValues());
    weatherWarningBox->setChecked(m_Process->warningActionsActive());
    weatherAlertBox->setChecked(m_Process->alertActionsActive());
    startupWeather();
    setWarningActions(m_Process->warningActions());
    setAlertActions(m_Process->alertActions());
}

void Observatory::startupWeather()
{
    enableWeather(true);
    initWeatherActions(true);
    weatherStatusTimer.start(1000);
}

void Observatory::shutdownWeather()
{
    weatherStatusTimer.stop();
    enableWeather(false);
    // disable the UI controls for weather actions
    initWeatherActions(false);
}

void Observatory::initWeatherActions(bool enabled)
{
    if (enabled && m_Dome != nullptr && m_Dome->isConnected())
    {
        // make the entire box visible
        weatherActionsBox->setVisible(true);
        weatherActionsBox->setEnabled(true);

        // enable warning and alert action control
        weatherAlertDomeCB->setEnabled(true);
        weatherWarningDomeCB->setEnabled(true);

        // only domes with shutters need shutter action controls
        if (m_Dome->hasShutter())
        {
            weatherAlertShutterCB->setEnabled(true);
            weatherWarningShutterCB->setEnabled(true);
        }
        else
        {
            weatherAlertShutterCB->setEnabled(false);
            weatherWarningShutterCB->setEnabled(false);
        }
    }
    else
    {
        weatherActionsBox->setVisible(false);
        weatherActionsBox->setEnabled(false);
    }
}


void Observatory::showSensorReading(const QString &id)
{
    // add data for the graphs we display
    if (selectedSensorID != id)
        return;

    const QVector<SensorReading> history = m_Process->sensorHistory(id);

    // display first point in scattered style
    if (history.size() == 1)
        sensorGraphs->graph()->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssCircle, QPen(Qt::black, 0), QBrush(Qt::green),
                                               5));
    else
        sensorGraphs->graph()->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssNone));

    // display data point
    sensorGraphs->graph()->addData(static_cast<double>(history.last().time), history.last().value);

    refreshSensorGraph();
}

void Observatory::updateSensorData(const QJsonArray &data)
{
    if (data.empty())
        return;

    for (const auto &oneEntry : std::as_const(data))
    {
        auto label = oneEntry[QString("label")].toString();
        auto value = oneEntry[QString("value")].toDouble();

        auto id = oneEntry[QString("label")].toString();

        if (sensorDataWidgets[id] == nullptr)
        {
            QPushButton* labelWidget = new QPushButton(label, this);
            labelWidget->setSizePolicy(QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed));
            labelWidget->setCheckable(true);
            labelWidget->setStyleSheet("QPushButton:checked\n{\nbackground-color: maroon;\nborder: 1px outset;\nfont-weight:bold;\n}");
            // we need the object name since the label may contain '&' for keyboard shortcuts
            labelWidget->setObjectName(label);

            QLineEdit* valueWidget = new QLineEdit(QString().setNum(value, 'f', 2), this);
            // fix width to enable stretching of the graph
            valueWidget->setMinimumWidth(96);
            valueWidget->setMaximumWidth(96);
            valueWidget->setReadOnly(true);
            valueWidget->setAlignment(Qt::AlignRight);

            sensorDataWidgets[id] = new QPair<QAbstractButton*, QLineEdit*>(labelWidget, valueWidget);

            sensorDataBoxLayout->addWidget(labelWidget, sensorDataBoxLayout->rowCount(), 0);
            sensorDataBoxLayout->addWidget(valueWidget, sensorDataBoxLayout->rowCount() - 1, 1);

            // initial graph selection: the first sensor with a unit, until one is clicked
            if (selectedSensorID.isEmpty() && id.indexOf('(') > 0 && id.indexOf('(') < id.indexOf(')'))
            {
                selectedSensorID = id;
                labelWidget->setChecked(true);
            }

            sensorDataNamesGroup->addButton(labelWidget);
        }
        else
        {
            sensorDataWidgets[id]->first->setText(label);
            sensorDataWidgets[id]->second->setText(QString().setNum(value, 'f', 2));
        }

        // the process has stored the reading
        showSensorReading(label);
    }
}

void Observatory::mouseOverLine(QMouseEvent *event)
{
    double key = sensorGraphs->xAxis->pixelToCoord(QtCompat::mousePos(event).x());
    QCPGraph *graph = qobject_cast<QCPGraph *>(sensorGraphs->plottableAt(event->pos(), false));

    if (graph)
    {
        int index = sensorGraphs->graph(0)->findBegin(key);
        double value   = sensorGraphs->graph(0)->dataMainValue(index);
        QDateTime when = QDateTime::fromSecsSinceEpoch(sensorGraphs->graph(0)->dataMainKey(index));

        QToolTip::showText(
            QtCompat::mouseGlobalPos(event).toPoint(),
            i18n("%1 = %2 @ %3", selectedSensorID, value, when.toString("hh:mm")));
    }
    else
    {
        QToolTip::hideText();
    }
}


void Observatory::refreshSensorGraph()
{
    sensorGraphs->rescaleAxes();

    // restrict the y-Axis to the values range
    if (autoScaleValues() == false)
    {
        const SensorRange range = m_Process->sensorRange(selectedSensorID);
        if (range == SensorRange::AboveZero)
            sensorGraphs->yAxis->setRangeLower(0);
        else if (range == SensorRange::BelowZero)
            sensorGraphs->yAxis->setRangeUpper(0);
    }

    sensorGraphs->replot();
}

void Observatory::selectedSensorChanged(QString id)
{
    if (m_Process->hasSensorHistory(id))
    {
        // copy the graph data to the graph container
        QCPGraphDataContainer *container = new QCPGraphDataContainer();
        for (const auto &oneReading : m_Process->sensorHistory(id))
            container->add(QCPGraphData(static_cast<double>(oneReading.time), oneReading.value));

        sensorGraphs->graph()->setData(QSharedPointer<QCPGraphDataContainer>(container));
        selectedSensorID = id;
        refreshSensorGraph();
    }
}

void Observatory::showWeatherStatus(ISD::Weather::Status status)
{
    QString label;
    switch (status)
    {
        case ISD::Weather::WEATHER_OK:
            label = "security-high";
            break;
        case ISD::Weather::WEATHER_WARNING:
            label = "security-medium";
            break;
        case ISD::Weather::WEATHER_ALERT:
            label = "security-low";
            break;
        default:
            label = QString();
            break;
    }

    weatherStatusLabel->setPixmap(QIcon::fromTheme(label).pixmap(QSize(28, 28)));
}

void Observatory::initSensorGraphs()
{
    // set some pens, brushes and backgrounds:
    sensorGraphs->xAxis->setBasePen(QPen(Qt::white, 1));
    sensorGraphs->yAxis->setBasePen(QPen(Qt::white, 1));
    sensorGraphs->xAxis->setTickPen(QPen(Qt::white, 1));
    sensorGraphs->yAxis->setTickPen(QPen(Qt::white, 1));
    sensorGraphs->xAxis->setSubTickPen(QPen(Qt::white, 1));
    sensorGraphs->yAxis->setSubTickPen(QPen(Qt::white, 1));
    sensorGraphs->xAxis->setTickLabelColor(Qt::white);
    sensorGraphs->yAxis->setTickLabelColor(Qt::white);
    sensorGraphs->xAxis->grid()->setPen(QPen(QColor(140, 140, 140), 1, Qt::DotLine));
    sensorGraphs->yAxis->grid()->setPen(QPen(QColor(140, 140, 140), 1, Qt::DotLine));
    sensorGraphs->xAxis->grid()->setSubGridPen(QPen(QColor(80, 80, 80), 1, Qt::DotLine));
    sensorGraphs->yAxis->grid()->setSubGridPen(QPen(QColor(80, 80, 80), 1, Qt::DotLine));
    sensorGraphs->xAxis->grid()->setSubGridVisible(true);
    sensorGraphs->yAxis->grid()->setSubGridVisible(true);
    sensorGraphs->xAxis->grid()->setZeroLinePen(Qt::NoPen);
    sensorGraphs->yAxis->grid()->setZeroLinePen(Qt::NoPen);
    sensorGraphs->xAxis->setUpperEnding(QCPLineEnding::esSpikeArrow);
    sensorGraphs->yAxis->setUpperEnding(QCPLineEnding::esSpikeArrow);
    QLinearGradient plotGradient;
    plotGradient.setStart(0, 0);
    plotGradient.setFinalStop(0, 350);
    plotGradient.setColorAt(0, QColor(80, 80, 80));
    plotGradient.setColorAt(1, QColor(50, 50, 50));
    sensorGraphs->setBackground(plotGradient);
    QLinearGradient axisRectGradient;
    axisRectGradient.setStart(0, 0);
    axisRectGradient.setFinalStop(0, 350);
    axisRectGradient.setColorAt(0, QColor(80, 80, 80));
    axisRectGradient.setColorAt(1, QColor(30, 30, 30));
    sensorGraphs->axisRect()->setBackground(axisRectGradient);

    QSharedPointer<QCPAxisTickerDateTime> dateTicker(new QCPAxisTickerDateTime);
    dateTicker->setDateTimeFormat("hh:mm");
    dateTicker->setTickCount(2);
    sensorGraphs->xAxis->setTicker(dateTicker);

    // allow dragging in all directions
    sensorGraphs->setInteraction(QCP::iRangeDrag, true);
    sensorGraphs->setInteraction(QCP::iRangeZoom);

    // create the universal graph
    QCPGraph *graph = sensorGraphs->addGraph();
    graph->setPen(QPen(Qt::darkGreen, 2));
    graph->setBrush(QColor(10, 100, 50, 70));

    // ensure that the 0-line is visible
    sensorGraphs->yAxis->setRangeLower(0);

    sensorDataNamesGroup = new QButtonGroup();
    // enable changing the displayed sensor
    connect(sensorDataNamesGroup, static_cast<void (QButtonGroup::*)(QAbstractButton*)>(&QButtonGroup::buttonClicked), [this](
                QAbstractButton * button)
    {
        selectedSensorChanged(button->objectName());
    });

    // show current temperature below the mouse
    connect(sensorGraphs, &QCustomPlot::mouseMove, this, &Ekos::Observatory::mouseOverLine);

}

void Observatory::weatherWarningSettingsChanged()
{
    struct WeatherActions actions;
    actions.parkDome = weatherWarningDomeCB->isChecked();
    actions.closeShutter = weatherWarningShutterCB->isChecked();
    // Fixme: not implemented yet
    actions.stopScheduler = false;
    actions.delay = static_cast<unsigned int>(weatherWarningDelaySB->value());

    setWarningActions(actions);
}

void Observatory::weatherAlertSettingsChanged()
{
    struct WeatherActions actions;
    actions.parkDome = weatherAlertDomeCB->isChecked();
    actions.closeShutter = weatherAlertShutterCB->isChecked();
    // Fixme: not implemented yet
    actions.stopScheduler = false;
    actions.delay = static_cast<unsigned int>(weatherAlertDelaySB->value());

    setAlertActions(actions);
}

void Observatory::domeAzimuthChanged(double position)
{
    domeAzimuthPosition->setText(QString::number(position, 'f', 2));
}

void Observatory::setWarningActions(WeatherActions actions)
{
    if (m_Dome != nullptr)
        weatherWarningDomeCB->setChecked(actions.parkDome);
    else
        weatherWarningDomeCB->setChecked(actions.parkDome);

    if (m_Dome != nullptr && m_Dome->hasShutter())
        weatherWarningShutterCB->setChecked(actions.closeShutter);
    else
        weatherWarningShutterCB->setChecked(actions.closeShutter);

    weatherWarningDelaySB->setValue(static_cast<int>(actions.delay));

    m_Process->setWarningActions(actions);
}

void Observatory::setAlertActions(WeatherActions actions)
{
    // Show the saved actions even if the dome is not known yet: any later change saves what the boxes show
    weatherAlertDomeCB->setChecked(actions.parkDome);
    weatherAlertShutterCB->setChecked(actions.closeShutter);

    weatherAlertDelaySB->setValue(static_cast<int>(actions.delay));

    m_Process->setAlertActions(actions);
}

void Observatory::toggleButtons(QPushButton *buttonPressed, QString titlePressed, QPushButton *buttonCounterpart,
                                QString titleCounterpart)
{
    buttonPressed->setEnabled(false);
    buttonPressed->setText(titlePressed);

    buttonCounterpart->setEnabled(true);
    buttonCounterpart->setChecked(false);
    buttonCounterpart->setCheckable(false);
    buttonCounterpart->setText(titleCounterpart);
}

void Observatory::activateButton(QPushButton *button, QString title)
{
    button->setEnabled(true);
    button->setCheckable(false);
    button->setText(title);
}

void Observatory::buttonPressed(QPushButton *button, QString title)
{
    button->setEnabled(false);
    button->setCheckable(true);
    button->setChecked(true);
    button->setText(title);

}

void Observatory::statusControlSettingsChanged()
{
    ObservatoryStatusControl control;
    control.useDome = useDomeCB->isChecked();
    control.useShutter = useShutterCB->isChecked();
    control.useWeather = useWeatherCB->isChecked();
    setStatusControl(control);
}


void Observatory::appendLogText(const QString &text)
{
    m_Process->appendLogText(text);
}

void Observatory::clearLog()
{
    m_Process->clearLog();
}

void Observatory::setAutoScaleValues(bool value)
{
    m_autoScaleValues = value;
    Options::setWeatherAutoScaleValues(value);
}

QString Observatory::getWarningActionsStatus()
{
    const int remaining = m_Process->warningCountdown();
    if (remaining >= 0)
        return i18np("%1 second remaining", "%1 seconds remaining", remaining);

    return i18n("Status: inactive");
}

QString Observatory::getAlertActionsStatus()
{
    const int remaining = m_Process->alertCountdown();
    if (remaining >= 0)
        return i18np("%1 second remaining", "%1 seconds remaining", remaining);

    return i18n("Status: inactive");
}

void Observatory::removeDevice(const QSharedPointer<ISD::GenericDevice> &deviceRemoved)
{
    auto name = deviceRemoved->getDeviceName();

    // Check in Dome

    if (m_Dome && m_Dome->getDeviceName() == name)
    {
        m_Dome->disconnect(this);
        m_Dome = nullptr;
        shutdownDome();
    }

    // Check in Weather Sources
    m_Process->removeDevice(deviceRemoved);
}

void Observatory::setWeatherSource(const QString &name)
{
    m_Process->setWeatherSource(name);
}

void Observatory::setWeatherDefaultSource()
{
    m_Process->setDefaultWeatherSource(weatherSourceCombo->currentText());
}

}
