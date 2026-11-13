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

#include "inputdevicerecorder.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QTimer>

#include "androidfilehelper.h"
#include "config.h"
#include "dabtables.h"
#include "settings.h"

Q_LOGGING_CATEGORY(inputDeviceRecorder, "InputDeviceRecorder", QtInfoMsg)

InputDeviceRecorder::InputDeviceRecorder(Settings *settings) : m_settings(settings)
{
    m_file = nullptr;
}

InputDeviceRecorder::~InputDeviceRecorder()
{
    stop();
    delete m_geolocationArray;
}

void InputDeviceRecorder::setDeviceDescription(const InputDevice::Description &desc)
{
    m_deviceDescription = desc;

    // 1 / (2 channels(IQ) * channel containerBits/8.0 * sampleRate/1000.0)
    m_bytes2ms = 8 * 1000.0 / (2 * m_deviceDescription.sample.containerBits * m_deviceDescription.sample.sampleRate);
    m_bytesPerSec = (2 * m_deviceDescription.sample.containerBits * m_deviceDescription.sample.sampleRate) / 8;

    qCDebug(inputDeviceRecorder) << "name:" << m_deviceDescription.device.name;
    qCDebug(inputDeviceRecorder) << "model:" << m_deviceDescription.device.model;
    qCDebug(inputDeviceRecorder) << "sampleRate:" << m_deviceDescription.sample.sampleRate;
    qCDebug(inputDeviceRecorder) << "channelBits:" << m_deviceDescription.sample.channelBits;
    qCDebug(inputDeviceRecorder) << "channelContainer:" << m_deviceDescription.sample.channelContainer;
}

void InputDeviceRecorder::start(int timeoutSec)
{
    std::lock_guard<std::mutex> guard(m_fileMutex);
    if (nullptr == m_file)
    {
#if ASK_FOR_PERMISSION_IF_NEEDED
        std::function<void(const QString &)> callback = [=](const QString &rawPath)
        {
            if (rawPath.isEmpty())
            {
                qCCritical(inputDeviceRecorder) << "Error creating raw recording directory:" << AndroidFileHelper::instance().lastError();
                emit recording(false);
                return;
            }

            QString fileName;
            if (m_xmlHeaderEna)
            {
                fileName =
                    QString("%1_%2.uff").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd_hhmmss"), DabTables::channelList.value(m_frequency));
            }
            else
            {
                fileName =
                    QString("%1_%2.raw").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd_hhmmss"), DabTables::channelList.value(m_frequency));
            }

            m_bytesRecorded = 0;
            m_bytesToRecord = timeoutSec * m_bytesPerSec;
            m_xmlHeader.clear();                // reset XML header
            m_nextLocationUpdate = 0;           // reset next location update timestamp
            if (m_geolocationArray != nullptr)  // reset geolocation JSON document
            {
                delete m_geolocationArray;
                m_geolocationArray = nullptr;
            }

            m_file = AndroidFileHelper::instance().openFileForWritingRaw(rawPath, fileName, "application/octet-stream");
            if (nullptr != m_file)
            {
                if (m_xmlHeaderEna)
                {
                    int paddingBytes = INPUTDEVICERECORDER_XML_PADDING;
                    if (m_geolocationEna)
                    {
                        m_geolocationArray = new QJsonArray();
                        paddingBytes = INPUTDEVICERECORDER_GPS_PADDING;
                        emit doLocationUpdate(true);
                    }
                    startXmlHeader();
                    char *padding = new char[paddingBytes];
                    memset(padding, 0, paddingBytes);
                    fwrite(padding, 1, paddingBytes, m_file);
                    delete[] padding;
                }
                m_recordingFrequency = m_frequency;
                qCInfo(inputDeviceRecorder) << "IQ recording starts, timeout:" << timeoutSec
                                            << "sec, file:" << QString("%1/%2").arg(rawPath, fileName);
                emit recording(true);
            }
            else
            {  // error
                emit recording(false);
            }
        };
        AndroidFileHelper::instance().accessPath(m_settings->dataStoragePath, RAW_DIR_NAME, callback);
#else
        const QString rawPath = AndroidFileHelper::instance().getPath(m_settings->dataStoragePath, RAW_DIR_NAME);
        if (rawPath.isEmpty())
        {
            qCCritical(inputDeviceRecorder) << "Error creating raw recording directory:" << AndroidFileHelper::instance().lastError();
            emit recording(false);
            return;
        }

        QString fileName;
        if (m_xmlHeaderEna)
        {
            fileName =
                QString("%1_%2.uff").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd_hhmmss"), DabTables::channelList.value(m_frequency));
        }
        else
        {
            fileName =
                QString("%1_%2.raw").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd_hhmmss"), DabTables::channelList.value(m_frequency));
        }

        m_bytesRecorded = 0;
        m_bytesToRecord = timeoutSec * m_bytesPerSec;
        m_xmlHeader.clear();                // reset XML header
        if (m_geolocationArray != nullptr)  // reset geolocation JSON document
        {
            delete m_geolocationArray;
            m_geolocationArray = nullptr;
        }

        m_file = AndroidFileHelper::instance().openFileForWritingRaw(rawPath, fileName, "application/octet-stream");
        if (nullptr != m_file)
        {
            if (m_xmlHeaderEna)
            {
                int paddingBytes = INPUTDEVICERECORDER_XML_PADDING;
                if (m_geolocationEna)
                {
                    m_geolocationArray = new QJsonArray();
                    paddingBytes = INPUTDEVICERECORDER_GPS_PADDING;
                    emit doLocationUpdate(true);
                }
                startXmlHeader();
                char *padding = new char[paddingBytes];
                memset(padding, 0, paddingBytes);
                fwrite(padding, 1, paddingBytes, m_file);
                delete[] padding;
            }
            qCInfo(inputDeviceRecorder) << "IQ recording starts, timeout:" << timeoutSec << "sec, file:" << QString("%1/%2").arg(rawPath, fileName);
            emit recording(true);
        }
        else
        {  // error
            emit recording(false);
        }
#endif
    }
    else
    { /* file is already opened */
    }

    return;
}

void InputDeviceRecorder::stop()
{
    std::lock_guard<std::mutex> guard(m_fileMutex);
    if (nullptr != m_file)
    {
        if (m_xmlHeaderEna && m_xmlHeader.isNull() == false)
        {
            finishXmlHeader();

            // write xml header
            QByteArray bytearray = m_xmlHeader.toByteArray();
            fseek(m_file, 0, SEEK_SET);
            fwrite(bytearray.data(), 1, bytearray.size(), m_file);

            if (m_geolocationArray != nullptr)
            {
                // write geolocation JSON document
                QJsonDocument geoDoc(*m_geolocationArray);
                QByteArray geoByteArray = geoDoc.toJson(QJsonDocument::Compact);
                if (geoByteArray.size() < INPUTDEVICERECORDER_GPS_PADDING - INPUTDEVICERECORDER_XML_PADDING)
                {
                    fseek(m_file, INPUTDEVICERECORDER_XML_PADDING, SEEK_SET);
                    fwrite(geoByteArray.data(), 1, geoByteArray.size(), m_file);
                }
                else
                {
                    qCWarning(inputDeviceRecorder) << "Geolocation JSON document is too large to fit into the reserved space, size:"
                                                   << geoByteArray.size();
                }
            }
        }
        else
        { /* XML header is not enabled */
        }
        fflush(m_file);
        fclose(m_file);
        m_file = nullptr;
        if (m_geolocationArray != nullptr)
        {
            delete m_geolocationArray;
            m_geolocationArray = nullptr;
        }
        emit doLocationUpdate(false);

        qCInfo(inputDeviceRecorder) << "IQ recording stopped";
        emit recording(false);
    }
}

void InputDeviceRecorder::writeBuffer(const uint8_t *buf, uint32_t len)
{
    std::lock_guard<std::mutex> guard(m_fileMutex);

    if (nullptr != m_file)
    {
        if (m_bytesToRecord == 0)
        {
            saveLocationToJson();

            ssize_t bytes = fwrite(buf, 1, len, m_file);
            m_bytesRecorded += bytes;
            // const uint64_t ms = m_bytesRecorded * m_bytes2ms;
            emit bytesRecorded(m_bytesRecorded, m_bytesRecorded * m_bytes2ms);
            return;
        }

        // else some timeout was set
        {
            if ((m_bytesRecorded + len) < m_bytesToRecord)
            {  // no timeout yet
                saveLocationToJson();

                ssize_t bytes = fwrite(buf, 1, len, m_file);
                m_bytesRecorded += bytes;
                emit bytesRecorded(m_bytesRecorded, m_bytesRecorded * m_bytes2ms);
                return;
            }
            // else timeout
            {
                saveLocationToJson();

                ssize_t bytes = fwrite(buf, 1, m_bytesToRecord - m_bytesRecorded, m_file);
                m_bytesRecorded += bytes;
                emit bytesRecorded(m_bytesRecorded, m_bytesRecorded * m_bytes2ms);
                if (m_bytesRecorded >= m_bytesToRecord)
                {
                    qCInfo(inputDeviceRecorder) << "IQ recording timeout reached";

                    // this is to avoid deadlock due to mutex
                    QTimer::singleShot(1, this, [this]() { stop(); });
                }
            }
        }
    }
}

void InputDeviceRecorder::setCurrentPosition(const QGeoPositionInfo &position)
{
    m_currentPosition = position.coordinate();
}

void InputDeviceRecorder::startXmlHeader()
{
    QDomDocument xmlHeader;
    QDomProcessingInstruction header = xmlHeader.createProcessingInstruction("xml", "version=\"1.0\" encoding=\"utf-8\"");
    xmlHeader.appendChild(header);
    QDomElement root = xmlHeader.createElement("SDR");
    xmlHeader.appendChild(root);

    QDomElement recorder = xmlHeader.createElement("Recorder");
    recorder.setAttribute("Name", "AbracaDABra");
    recorder.setAttribute("Version", QString("%1").arg(PROJECT_VER));
    root.appendChild(recorder);

    QDomElement device = xmlHeader.createElement("Device");
    device.setAttribute("Name", m_deviceDescription.device.name);
    device.setAttribute("Model", m_deviceDescription.device.model);
    root.appendChild(device);

    QDomElement time = xmlHeader.createElement("Time");
    time.setAttribute("Value", QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd hh:mm:ss"));
    time.setAttribute("Unit", "UTC");
    root.appendChild(time);

    if (m_geolocationArray != nullptr)
    {
        QDomElement geolocation = xmlHeader.createElement("Geolocation");
        geolocation.setAttribute("Offset", QString("%1").arg(INPUTDEVICERECORDER_XML_PADDING));
        root.appendChild(geolocation);
    }

    QDomElement sample = xmlHeader.createElement("Sample");
    QDomElement sampleRate = xmlHeader.createElement("Samplerate");
    sampleRate.setAttribute("Value", QString("%1").arg(m_deviceDescription.sample.sampleRate));
    sampleRate.setAttribute("Unit", "Hz");
    sample.appendChild(sampleRate);

    QDomElement channels = xmlHeader.createElement("Channels");
    channels.setAttribute("Bits", QString("%1").arg(m_deviceDescription.sample.channelBits));
    channels.setAttribute("Container", m_deviceDescription.sample.channelContainer);
#if (Q_BYTE_ORDER == Q_LITTLE_ENDIAN)
    channels.setAttribute("Ordering", "LSB");
#else
    channels.setAttribute("Ordering", "MSB");
#endif

    QDomElement channelI = xmlHeader.createElement("Channel");
    channelI.setAttribute("Value", "I");
    channels.appendChild(channelI);
    QDomElement channelQ = xmlHeader.createElement("Channel");
    channelQ.setAttribute("Value", "Q");
    channels.appendChild(channelQ);
    sample.appendChild(channels);
    root.appendChild(sample);

    m_xmlHeader = xmlHeader;
}

void InputDeviceRecorder::finishXmlHeader()
{
    QDomElement datablocks = m_xmlHeader.createElement("Datablocks");
    QDomElement datablock = m_xmlHeader.createElement("Datablock");
    datablock.setAttribute("Number", "1");
    datablock.setAttribute("Count", QString("%1").arg(8 * m_bytesRecorded / m_deviceDescription.sample.containerBits));
    datablock.setAttribute("Unit", "Channel");
    datablock.setAttribute("Offset", QString("%1").arg(m_geolocationArray ? INPUTDEVICERECORDER_GPS_PADDING : INPUTDEVICERECORDER_XML_PADDING));

    QDomElement frequency = m_xmlHeader.createElement("Frequency");
    frequency.setAttribute("Value", QString("%1").arg(m_recordingFrequency));
    frequency.setAttribute("Unit", "kHz");
    datablock.appendChild(frequency);
    QDomElement modulation = m_xmlHeader.createElement("Modulation");
    modulation.setAttribute("Value", "DAB");
    datablock.appendChild(modulation);
    datablocks.appendChild(datablock);
    m_xmlHeader.childNodes().at(1).appendChild(datablocks);
}

void InputDeviceRecorder::saveLocationToJson()
{
    if (m_geolocationArray != nullptr)
    {
        if (m_nextLocationUpdate <= m_bytesRecorded)
        {
            if (m_currentPosition.isValid())
            {
                QJsonObject geoObj;
                geoObj.insert("ms", m_bytesRecorded * m_bytes2ms);
                geoObj.insert("lon", m_currentPosition.longitude());
                geoObj.insert("lat", m_currentPosition.latitude());
                geoObj.insert("alt", m_currentPosition.altitude());
                m_geolocationArray->append(geoObj);
                qCDebug(inputDeviceRecorder) << "Geolocation update: ms" << m_bytesRecorded * m_bytes2ms << "| lon" << m_currentPosition.longitude()
                                             << "| lat" << m_currentPosition.latitude() << "| alt" << m_currentPosition.altitude();
            }
            m_nextLocationUpdate += m_bytesPerSec;
        }
    }
}
