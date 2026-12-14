/*
 * This file is part of the AbracaDABra project
 *
 * MIT License
 *
 * Copyright (c) 2019-2026 Petr Kopecký <xkejpi (at) gmail (dot) com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include <QQmlContext>
#include <algorithm>
#include <cmath>

#include "androidfilehelper.h"
#include "linechartitem.h"
#if QT_CONFIG(permissions)
#include <QPermissions>
#endif
#include <QCoreApplication>
#include <QDir>
#include <QLoggingCategory>

#include "tiibackend.h"

Q_LOGGING_CATEGORY(tii, "TII", QtInfoMsg)

TIIBackend::TIIBackend(Settings *settings, QObject *parent) : TxMapBackend(settings, true, parent)
{
    m_columnProxyModel = new TxTableColumnProxyModel(this);
    m_columnProxyModel->setSourceModel(m_sortedFilteredModel);
    m_tableModel = m_columnProxyModel;
    setupSelectionModel();

    loadSettings();
    connect(this, &TxMapBackend::centerToCurrentPositionChanged, this,
            [this]() { m_settings->tii.centerMapToCurrentPosition = centerToCurrentPosition(); });
    connect(this, &TxMapBackend::mapCenterChanged, this, [this]() { m_settings->tii.mapCenter = mapCenter(); });
    connect(this, &TxMapBackend::zoomLevelChanged, this, [this]() { m_settings->tii.mapZoom = zoomLevel(); });
}

TIIBackend::~TIIBackend()
{
    if (m_logFile)
    {
        m_logFile->close();
        delete m_logFile;
    }
    if (m_inactiveCleanupTimer)
    {
        m_inactiveCleanupTimer->stop();
        delete m_inactiveCleanupTimer;
    }
}

void TIIBackend::onTiiData(const RadioControlTIIData &data)
{
    ServiceListId ensId = ServiceListId(m_currentEnsemble.frequency, m_currentEnsemble.ueid);
    if (!m_currentEnsemble.isValid())
    {  // when we receive data without valid ensemble
        reset();
        return;
    }

    m_model->updateTiiData(data.idList, ensId, m_currentEnsemble.label, 0, m_snr);

    // forcing update of UI
    onSelectionChanged(QItemSelection(), QItemSelection());

    emit ensembleInfoChanged();

    addToPlot(data);
    logTiiData();
}

void TIIBackend::logTiiData() const
{
    if (m_logFile)
    {
        QTextStream out(m_logFile);

        int lastCol = m_exportCoordinates ? (TxTableModel::LastColumn) : (TxTableModel::LastColumnWithoutCoordinates);

        // Body
        int activeRows = 0;
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            if (m_model->data(m_model->index(row, TxTableModel::ColLevel), TxTableModel::IsActiveRole).toBool() == false)
            {  // inactive transmitters are not logged
                continue;
            }

            activeRows += 1;
            for (int col = 0; col < lastCol; ++col)
            {
                if (col != TxTableModel::ColNumServices && col != TxTableModel::ColRfLevel)
                {  // num services and RF level are not logged in TII mode
                    out << m_model->data(m_model->index(row, col), m_exportRole).toString() << ";";
                }
            }
            out << m_model->data(m_model->index(row, lastCol), m_exportRole).toString() << Qt::endl;
        }

        if (activeRows == 0 && m_exportNoTii)
        {  // no active rows ==>  monitor at least signal quality
            for (int col = 0; col <= lastCol; ++col)
            {
                QString dataToWrite = "";
                switch (static_cast<TxTableModel::TxTableCols>(col))
                {
                    case TxTableModel::ColTime:
                        if (m_exportUTC)
                        {
                            dataToWrite = QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd hh:mm:ss");
                        }
                        else
                        {
                            dataToWrite = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
                        }
                        break;
                    case TxTableModel::ColChannel:
                        dataToWrite = DabTables::channelList.value(m_currentEnsemble.frequency, 0);
                        break;
                    case TxTableModel::ColFreq:
                        dataToWrite = QString::number(m_currentEnsemble.frequency);
                        break;
                    case TxTableModel::ColEnsId:
                        dataToWrite = QString("%1").arg(m_currentEnsemble.ueid, 6, 16, QChar(' ')).toUpper();
                        break;
                    case TxTableModel::ColEnsLabel:
                        dataToWrite = m_currentEnsemble.label;
                        break;
                    case TxTableModel::ColSnr:
                        dataToWrite = QString("%1").arg(static_cast<double>(m_snr), 0, 'f', 1);
                        break;
                    case TxTableModel::ColRfLevel:
                        // RF level is not available in TII mode, skip
                        continue;
                    case TxTableModel::ColMainId:
                    case TxTableModel::ColSubId:
                    case TxTableModel::ColLevel:
                    case TxTableModel::ColLocation:
                    case TxTableModel::ColPower:
                    case TxTableModel::ColDist:
                    case TxTableModel::ColAzimuth:
                    case TxTableModel::ColTxCoordinatesLat:
                    case TxTableModel::ColTxCoordinatesLon:
                        // empty
                        break;
                    case TxTableModel::ColRxCoordinatesLat:
                        dataToWrite = QString("%1").arg(static_cast<double>(m_currentPosition.latitude()), 0, 'f');
                        break;
                    case TxTableModel::ColRxCoordinatesLon:
                        dataToWrite = QString("%1").arg(static_cast<double>(m_currentPosition.longitude()), 0, 'f');
                        break;
                    default:
                        // skip
                        continue;
                }
                out << dataToWrite;
                if (col < lastCol)
                {
                    out << ";";
                }
                else
                {
                    out << Qt::endl;
                }
            }
        }
        out.flush();
    }
}

void TIIBackend::onChannelSelection()
{
    onEnsembleInformation(RadioControlEnsemble());
    // clear spectrum plot
    if (m_tiiSpectrumPlot)
    {
        m_tiiSpectrumPlot->replaceBuffer(m_sSpect, {QPointF(0, 0), QPointF(192, 0)});
        m_tiiSpectrumPlot->clear(m_sTii);
    }
    resetCirPlot();
    // reset backend
    reset();
}

void TIIBackend::onEnsembleInformation(const RadioControlEnsemble &ens)
{
    if (ens.ueid != m_currentEnsemble.ueid)
    {
        m_model->clear();
        m_currentEnsemble = ens;
        emit ensembleInfoChanged();
    }
}

void TIIBackend::loadSettings()
{
    TIIBackend::onSettingsChanged();
    m_columnProxyModel->setColumns(m_settings->tii.txTable);
    setZoomLevel(m_settings->tii.mapZoom);
    if (m_settings->tii.mapCenter.isValid())
    {
        setMapCenter(m_settings->tii.mapCenter);
    }
    setCenterToCurrentPosition(m_settings->tii.centerMapToCurrentPosition);
}

void TIIBackend::onSettingsChanged()
{
    TxMapBackend::onSettingsChanged();

    if (m_settings->tii.showInactiveTx && m_settings->tii.inactiveTxTimeoutEna)
    {
        if (m_inactiveCleanupTimer == nullptr)
        {
            m_inactiveCleanupTimer = new QTimer(this);
            m_inactiveCleanupTimer->setTimerType(Qt::VeryCoarseTimer);
            m_inactiveCleanupTimer->setInterval(10 * 1000);  // 10 seconds interval
            connect(m_inactiveCleanupTimer, &QTimer::timeout, this, [this]() { m_model->removeInactive(m_settings->tii.inactiveTxTimeout * 60); });
            m_inactiveCleanupTimer->start();
        }
        else
        {
            // do nothing, timer is already running
        }
    }
    else
    {
        if (m_inactiveCleanupTimer)
        {
            m_inactiveCleanupTimer->stop();
            delete m_inactiveCleanupTimer;
            m_inactiveCleanupTimer = nullptr;
        }
    }
    emit ensembleInfoChanged();
    setShowSpetrumPlot(m_settings->tii.showSpectumPlot);
    if (m_showCirPlot != m_settings->tii.showCirPlot)
    {
        m_showCirPlot = m_settings->tii.showCirPlot;
        // enable CIR processing in dabsdr only if CIR plot is enabled and registered
        if (m_showCirPlot)
        {
            if (m_cirPlot)
            {
                emit setCir(true);
            }
        }
        else
        {
            resetCirPlot();
            emit setCir(false);
        }
        emit showCirPlotChanged();
    }
    showCirDistances(m_settings->tii.showCirDistances);
    if (m_cirPlot && !m_settings->tii.showCirDistances)
    {
        for (const auto &marker : std::as_const(m_cirDistanceMarkers))
        {
            m_cirPlot->removeMarkerLine(marker);
        }
        m_cirDistanceMarkers.clear();
    }
}

void TIIBackend::onTxTableSettingsChanged()
{
    m_columnProxyModel->setColumns(m_settings->tii.txTable);
    emit txTableColChanged();
}

QString TIIBackend::selectedTiiLabel() const
{
    if (selectedRow() < 0 || selectedRow() >= m_model->rowCount())
    {
        return QString();
    }
    const auto &item = m_model->itemAt(selectedRow());
    return QString("%1-%2").arg(item.mainId()).arg(item.subId());
}

void TIIBackend::selectTxByLabel(const QString &label)
{
    if (label.isEmpty() || label == selectedTiiLabel())
    {  // clicking selected label deselects it
        selectTx(-1);
        return;
    }
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const auto &item = m_model->itemAt(row);
        if (QString("%1-%2").arg(item.mainId()).arg(item.subId()) == label)
        {
            const QModelIndex idx = mapFromSourceModel(m_model->index(row, 0));
            if (idx.isValid())
            {
                selectTx(idx.row());
            }
            return;
        }
    }
}

void TIIBackend::onSelectedRowChanged()
{
    emit selectedTiiLabelChanged();
    m_txInfo.clear();
    if (selectedRow() < 0)
    {  // reset info
        emit txInfoChanged();
        updateTiiPlot();
        return;
    }

    TxTableModelItem item = m_model->data(m_model->index(selectedRow(), 0), TxTableModel::TxTableModelRoles::ItemRole).value<TxTableModelItem>();
    if (item.hasTxData())
    {
        m_txInfo.append(QString("<b>%1</b>").arg(item.transmitterData().location()));
        QGeoCoordinate coord = QGeoCoordinate(item.transmitterData().coordinates().latitude(), item.transmitterData().coordinates().longitude());
        m_txInfo.append(QString(tr("ERP: <b>%1 kW</b>")).arg(static_cast<double>(item.transmitterData().power()), 3, 'f', 1));
        float alt = item.transmitterData().coordinates().altitude();
        if (alt)
        {
            int antHeight = item.transmitterData().antHeight();
            if (antHeight)
            {
                m_txInfo.append(QString(tr("Altitude: <b>%1 m</b> + <b>%2 m</b>")).arg(static_cast<int>(alt)).arg(static_cast<int>(antHeight)));
            }
            else
            {
                m_txInfo.append(QString(tr("Altitude: <b>%1 m</b>")).arg(static_cast<int>(alt)));
            }
        }
        m_txInfo.append(QString("GPS: <b>%1</b>").arg(coord.toString(QGeoCoordinate::DegreesWithHemisphere)));
    }
    emit txInfoChanged();
    updateTiiPlot();
}

void TIIBackend::startStopLog()
{
    if (isRecordingLog() == false)
    {
#if ASK_FOR_PERMISSION_IF_NEEDED

        std::function<void(const QString &)> callback = [=](const QString &tiiPath)
        {
            if (tiiPath.isEmpty())
            {
                qCCritical(tii) << "Error creating TII log directory:" << AndroidFileHelper::instance().lastError();
                emit showInfoMessage(tr("Failed to create TII log directory"), -1);
                return;
            }

            QString fileName = QString("%1_TII.csv").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd_hhmmss"));
            if (m_logFile)
            {
                m_logFile->close();
                delete m_logFile;
            }

            m_logFile = AndroidFileHelper::instance().openFileForWriting(tiiPath, fileName, "text/csv");
            if (m_logFile)
            {
                qCInfo(tii) << "Recording TII log to:" << QString("%1/%2").arg(tiiPath, fileName);
                emit showInfoMessage(tr("TII log started"), 0);

                setIsRecordingLog(true);

                // write header
                QTextStream out(m_logFile);

                // need to keep local copy to avoid changing this settings during logging
                m_exportCoordinates = m_settings->tii.saveCoordinates;
                m_exportNoTii = m_settings->tii.saveNoTii;
                m_exportUTC = m_settings->tii.timestampInUTC;
                if (m_settings->tii.headersInEnglish)
                {
                    m_exportRole = m_settings->tii.timestampInUTC ? TxTableModel::TxTableModelRoles::ExportRoleUTCEnglish
                                                                  : TxTableModel::TxTableModelRoles::ExportRoleEnglish;
                }
                else
                {
                    m_exportRole =
                        m_settings->tii.timestampInUTC ? TxTableModel::TxTableModelRoles::ExportRoleUTC : TxTableModel::TxTableModelRoles::ExportRole;
                }

                // Header
                int lastCol = m_exportCoordinates ? (TxTableModel::LastColumn) : (TxTableModel::LastColumnWithoutCoordinates);
                for (int col = 0; col < lastCol; ++col)
                {
                    if (col != TxTableModel::ColNumServices && col != TxTableModel::ColRfLevel)
                    {  // num services and RF level are not logged in TII mode
                        out << m_model->headerData(col, Qt::Horizontal, m_exportRole).toString() << ";";
                    }
                }
                out << m_model->headerData(lastCol, Qt::Horizontal, m_exportRole).toString() << Qt::endl;
            }
            else
            {
                qCCritical(tii) << "Unable to write TII log:" << AndroidFileHelper::instance().lastError();
                emit showInfoMessage(tr("Failed to write TII log"), -1);
                setIsRecordingLog(false);
            }
        };
        AndroidFileHelper::instance().accessPath(m_settings->dataStoragePath, TII_DIR_NAME, callback);
#else
        const QString tiiPath = AndroidFileHelper::instance().getPath(m_settings->dataStoragePath, TII_DIR_NAME);
        if (tiiPath.isEmpty())
        {
            qCCritical(tii) << "Error creating TII log directory:" << AndroidFileHelper::instance().lastError();
            emit showInfoMessage(tr("Failed to create TII log directory"), -1);
            return;
        }

        QString fileName = QString("%1_TII.csv").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd_hhmmss"));
        if (m_logFile)
        {
            m_logFile->close();
            delete m_logFile;
        }

        m_logFile = AndroidFileHelper::instance().openFileForWriting(tiiPath, fileName, "text/csv");
        if (m_logFile)
        {
            qCInfo(tii) << "Recording TII log to:" << QString("%1/%2").arg(tiiPath, fileName);
            emit showInfoMessage(tr("TII log started"), 0);

            setIsRecordingLog(true);

            // write header
            QTextStream out(m_logFile);

            // need to keep local copy to avoid changing this settings during logging
            m_exportCoordinates = m_settings->tii.saveCoordinates;
            m_exportNoTii = m_settings->tii.saveNoTii;
            m_exportUTC = m_settings->tii.timestampInUTC;
            if (m_settings->tii.headersInEnglish)
            {
                m_exportRole = m_settings->tii.timestampInUTC ? TxTableModel::TxTableModelRoles::ExportRoleUTCEnglish
                                                              : TxTableModel::TxTableModelRoles::ExportRoleEnglish;
            }
            else
            {
                m_exportRole =
                    m_settings->tii.timestampInUTC ? TxTableModel::TxTableModelRoles::ExportRoleUTC : TxTableModel::TxTableModelRoles::ExportRole;
            }

            // Header
            int lastCol = m_exportCoordinates ? (TxTableModel::LastColumn) : (TxTableModel::LastColumnWithoutCoordinates);
            for (int col = 0; col < lastCol; ++col)
            {
                if (col != TxTableModel::ColNumServices && col != TxTableModel::ColRfLevel)
                {  // num services and RF level are not logged in TII mode
                    out << m_model->headerData(col, Qt::Horizontal, m_exportRole).toString() << ";";
                }
            }
            out << m_model->headerData(lastCol, Qt::Horizontal, m_exportRole).toString() << Qt::endl;
        }
        else
        {
            qCCritical(tii) << "Unable to write TII log:" << AndroidFileHelper::instance().lastError();
            emit showInfoMessage(tr("Failed to write TII log"), -1);
            setIsRecordingLog(false);
        }
#endif
    }
    else
    {
        if (m_logFile)
        {
            m_logFile->close();
            qCInfo(tii) << "TII log finished";
            delete m_logFile;
            m_logFile = nullptr;
        }
        setIsRecordingLog(false);
    }
}

void TIIBackend::registerTiiSpectrumPlot(QQuickItem *item)
{
    if (item == nullptr)
    {
        m_tiiSpectrumPlot = nullptr;
        return;
    }

    LineChartItem *tiiSpectrum = dynamic_cast<LineChartItem *>(item);
    if (tiiSpectrum)
    {
        m_tiiSpectrumPlot = tiiSpectrum;
        m_tiiSpectrumPlot->setDecimationEnabled(false);
        m_tiiSpectrumPlot->setXLabelDecimals(0);
        m_tiiSpectrumPlot->setYLabelDecimals(1);
        m_tiiSpectrumPlot->setXMin(MinX);
        m_tiiSpectrumPlot->setXMax(MaxX);
        m_tiiSpectrumPlot->setYMin(MinY);
        m_tiiSpectrumPlot->setYMax(MaxY);

        m_tiiSpectrumPlot->setXAxisTitle(tr("Carrier pairs"));

        // m_tiiSpectrumPlot->setDefaultYMin(0.0);
        // m_tiiSpectrumPlot->setDefaultYMax(1.0);
        m_sSpect = m_tiiSpectrumPlot->addSeries("spectrum", QColor(0x66bb6a), 1.0);
        m_tiiSpectrumPlot->setSeriesStyle(m_sSpect, (int)LineSeries::FilledWithStroke);
        m_tiiSpectrumPlot->setSeriesBaseline(m_sSpect, 0.0);
        m_tiiSpectrumPlot->setSeriesBrush(m_sSpect, QBrush(QColor(120, 120, 120, 100)));
        m_tiiSpectrumPlot->setSeriesPen(m_sSpect, QPen(Qt::lightGray, 1.0));

        m_sTii = m_tiiSpectrumPlot->addSeries("tii", Qt::cyan, 1.0);
        m_tiiSpectrumPlot->setSeriesStyle(m_sTii, (int)LineSeries::Impulse);
        m_tiiSpectrumPlot->setSeriesWidth(m_sTii, 2.0);  // impulse bar thickness
        m_tiiSpectrumPlot->setSeriesColor(m_sTii, Qt::cyan);

        m_tiiSpectrumPlot->setDefaultXMin(MinX);
        m_tiiSpectrumPlot->setDefaultXMax(MaxX);
        m_tiiSpectrumPlot->setDefaultYMin(MinY);
        m_tiiSpectrumPlot->setDefaultYMax(MaxY);

        for (int n = 24; n < 192; n += 24)
        {
            m_tiiSpectrumPlot->addMarkerLine(true, n, "", QColor(255, 84, 84), 1.0);
        }

        connect(m_tiiSpectrumPlot, &QObject::destroyed, this, [this]() { m_tiiSpectrumPlot = nullptr; });
    }
}

void TIIBackend::registerCirPlot(QQuickItem *item)
{
    if (item == nullptr)
    {
        m_cirPlot = nullptr;
        return;
    }

    LineChartItem *cirPlot = dynamic_cast<LineChartItem *>(item);
    if (cirPlot)
    {
        m_cirPlot = cirPlot;
        const double minX = -CirZeroIndex * CirKmPerSample;
        const double maxX = (CirNumSamples - 1 - CirZeroIndex) * CirKmPerSample;

        m_cirPlot->setDecimationEnabled(false);
        m_cirPlot->setXLabelDecimals(0);
        m_cirPlot->setYLabelDecimals(0);
        m_cirPlot->setXMin(minX);
        m_cirPlot->setXMax(maxX);
        m_cirPlot->setYMin(CirMinDb);
        m_cirPlot->setYMax(0.0);
        m_cirPlot->setDefaultXMin(minX);
        m_cirPlot->setDefaultXMax(maxX);
        m_cirPlot->setDefaultYMin(CirMinDb);
        m_cirPlot->setDefaultYMax(0.0);

        // autorange flags are needed for tracking of user zoom (userModifiedX/Y)
        m_cirPlot->setAutoRangeX(true);
        m_cirPlot->setAutoRangeY(true);
        m_cirYViewMin = CirMinDb;

        m_cirPlot->setXAxisTitle(tr("Distance [km]"));
        m_cirPlot->setYAxisTitle(tr("CIR [dB]"));

        m_sCir = m_cirPlot->addSeries("cir", QColor(0x66bb6a), 1.0);
        // m_cirPlot->setSeriesStyle(m_sCir, (int)LineSeries::FilledWithStroke);
        m_cirPlot->setSeriesStyle(m_sCir, (int)LineSeries::Normal);
        m_cirPlot->setSeriesBaseline(m_sCir, CirMinDb);
        // m_cirPlot->setSeriesBrush(m_sCir, QBrush(QColor(0, 255, 255, 100)));
        m_cirPlot->setSeriesPen(m_sCir, QPen(Qt::cyan, 1.0));

        // m_cirPlot->addMarkerLine(true, 0.0, "", QColor(255, 84, 84), 1.0);
        m_cirGiRegion = m_cirPlot->addHighlightRegion(0.0, CirGuardSamples * CirKmPerSample, QColor(80, 140, 255, 45), "GuardInterval");

        connect(m_cirPlot, &LineChartItem::autoRangeYChanged, this,
                [this]()
                {  // reset button
                    if (m_cirPlot && m_cirPlot->autoRangeY())
                    {
                        m_cirPlot->setProgrammaticYRange(m_cirYViewMin, 0.0);
                    }
                });
        connect(m_cirPlot, &QObject::destroyed, this,
                [this]()
                {
                    m_cirPlot = nullptr;
                    emit setCir(false);  // disable CIR processing in dabsdr if CIR plot is destroyed
                });
        if (m_showCirPlot)
        {
            emit setCir(true);  // enable CIR processing in dabsdr if CIR plot is registered and enabled
        }
    }
}

void TIIBackend::updateCirPlot(const RadioControlTIIData &tiiData, int cirFrameStart)
{
    const auto &data = tiiData.cir;
    const float norm = 1.0f / (*std::max_element(data.cbegin(), data.cend()));

    // m_cirPlot->addMarkerLine(true, 0.0, "CirZero", QColor(255, 84, 84), 1.0);
    for (const auto &marker : std::as_const(m_cirDistanceMarkers))
    {
        m_cirPlot->removeMarkerLine(marker);
    }
    m_cirDistanceMarkers.clear();

    QVector<QPointF> bins;
    bins.reserve(CirNumSamples);
    double minDb = 0.0;
    for (int n = 0; n < CirNumSamples; ++n)
    {
        // limit to -200 dB to avoid -inf for zero samples
        const double dB = 20.0 * std::log10(std::max(static_cast<double>(data.at(n) * norm), 1e-20));
        minDb = std::min(minDb, dB);
        bins.append(QPointF((n - CirZeroIndex) * CirKmPerSample, dB));
    }
    m_cirPlot->replaceBuffer(m_sCir, bins);

    // plot minimum is CIR minimum floored to multiple of 5 dB, limited to CirMinDb
    m_cirYViewMin = std::clamp(std::floor(minDb / 5.0) * 5.0, CirMinDb, -5.0);
    m_cirPlot->setSeriesBaseline(m_sCir, m_cirYViewMin);
    if (!m_cirPlot->userModifiedY())
    {
        m_cirPlot->setProgrammaticYRange(m_cirYViewMin, 0.0);
    }
    m_cirPlot->setHighlightRegionRange(m_cirGiRegion, (cirFrameStart - CirZeroIndex) * CirKmPerSample,
                                       (cirFrameStart - CirZeroIndex + CirGuardSamples) * CirKmPerSample);

    if (showCirDistances())
    {
        for (const auto &tii : tiiData.idList)
        {
            if (std::isnan(tii.dist) == false)  // && tii.level > -20.0)  // only plot distance markers for valid TII codes with level > -10 dB
            {
                // qDebug() << "TII code" << tii.main << "-" << tii.sub << "distance" << (tii.dist - CirZeroIndex) * CirKmPerSample << "km" << "bin"
                //          << tii.dist << "level" << tii.level << "dB";
                if (m_settings->tii.cirDistLevelThrEna == false || tii.level > m_settings->tii.cirDistLevelThr)
                {
                    const QColor color = tii.level > -6 ? Qt::green : (tii.level > -12.0 ? QColor(0xff, 0xb5, 0x27) : QColor(0xff, 0x4b, 0x4b));
                    const int markerId = m_cirPlot->addMarkerLine(true, (tii.dist - CirZeroIndex) * CirKmPerSample,
                                                                  QString("%1-%2").arg(tii.main).arg(tii.sub), color, 1.0);
                    m_cirPlot->setMarkerLineStyle(markerId, MarkerLine::LineStyle::DotLine);
                    m_cirDistanceMarkers.append(markerId);
                }
            }
        }
    }
}

void TIIBackend::setIsActive(bool isActive)
{
    if (isRecordingLog() == false)
    {
        TxMapBackend::setIsActive(isActive);
        if (isActive)
        {
            reset();
        }
        emit setTii(isActive);
    }
    else
    {
        // do nothing, recording is ongoing
    }
}

void TIIBackend::resetCirPlot()
{
    if (m_cirPlot)
    {
        m_cirPlot->clear(m_sCir);
        for (const auto &marker : std::as_const(m_cirDistanceMarkers))
        {
            m_cirPlot->removeMarkerLine(marker);
        }
        m_cirDistanceMarkers.clear();
        m_cirPlot->setHighlightRegionRange(m_cirGiRegion, 0, CirGuardSamples * CirKmPerSample);
    }
}

void TIIBackend::registerMap()
{
    if (m_mapCntr == 0)
    {
        setIsActive(true);
    }
    m_mapCntr += 1;
}

void TIIBackend::unregisterMap()
{
    m_mapCntr = qMax(0, m_mapCntr - 1);
    if (m_mapCntr == 0)
    {
        setIsActive(false);
    }
}

void TIIBackend::addToPlot(const RadioControlTIIData &data)
{
    float norm = 1.0 / (*std::max_element(data.spectrum.begin(), data.spectrum.end()));

    QVector<QPointF> bins;
    bins.reserve(2 * 192);
    for (int n = 0; n < 2 * 192; ++n)
    {
        double x = n * 0.5;
        double y = data.spectrum.at(n) * norm;
        bins.append(QPointF(x, y));
    }
    // Replace snapshot in one call
    if (m_tiiSpectrumPlot)
    {
        m_tiiSpectrumPlot->replaceBuffer(m_sSpect, bins);

        updateTiiPlot();
    }
    if (m_cirPlot)
    {
        updateCirPlot(data, data.cirFrameStart);
    }
}

void TIIBackend::updateTiiPlot()
{
    if (m_tiiSpectrumPlot == nullptr)
    {
        return;
    }

    QVector<QPointF> bins;
    if (selectedRow() < 0)
    {  // draw all
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const auto &item = m_model->itemAt(row);
            if (item.isActive())
            {
                QList<int> subcar = DabTables::getTiiSubcarriers(item.mainId(), item.subId());
                for (const auto &c : std::as_const(subcar))
                {
                    float val = m_tiiSpectrumPlot->bufferValueAt(m_sSpect, 2 * c);
                    bins.append(QPointF(c, val));
                    val = m_tiiSpectrumPlot->bufferValueAt(m_sSpect, 2 * c + 1);
                    bins.append(QPointF(c + 0.5, val));
                }
            }
        }
        std::sort(bins.begin(), bins.end(), [](const QPointF &a, const QPointF &b) { return a.x() < b.x(); });
    }
    else
    {  // draw only selected TII item
        if (selectedRow() < m_model->rowCount())
        {
            const auto &item = m_model->itemAt(selectedRow());
            QList<int> subcar = DabTables::getTiiSubcarriers(item.mainId(), item.subId());
            for (const auto &c : std::as_const(subcar))
            {
                float val = m_tiiSpectrumPlot->bufferValueAt(m_sSpect, 2 * c);
                bins.append(QPointF(c, val));
                val = m_tiiSpectrumPlot->bufferValueAt(m_sSpect, 2 * c + 1);
                bins.append(QPointF(c + 0.5, val));
            }
        }
    }
    m_tiiSpectrumPlot->replaceBuffer(m_sTii, bins);
}
