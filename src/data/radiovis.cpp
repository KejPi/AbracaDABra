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

#include "radiovis.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpSocket>
#include <algorithm>
#include <limits>

Q_LOGGING_CATEGORY(radioVis, "RadioVIS", QtInfoMsg)

namespace
{
constexpr qsizetype maxFrameSize = 64 * 1024;
constexpr qsizetype maxImageSize = 5 * 1024 * 1024;

bool validHttpUrl(const QUrl &url)
{
    return url.isValid() && !url.host().isEmpty() && (url.scheme() == "http" || url.scheme() == "https");
}

QString endpointKey(const RadioDNS::Record &record, bool sse)
{
    return QString("%1|%2|%3").arg(sse).arg(record.target).arg(record.port);
}

bool hasCacheDirective(const QByteArray &header, const QByteArray &directive)
{
    for (const QByteArray &part : header.split(','))
    {
        if (part.split('=').first().trimmed().toLower() == directive)
        {
            return true;
        }
    }
    return false;
}

QDateTime imageExpiry(const QNetworkReply *reply)
{
    const QString header = QString::fromLatin1(reply->rawHeader("Expires")).trimmed();
    return QDateTime::fromString(header, "ddd, dd MMM yyyy HH:mm:ss t").toUTC();
}
}  // namespace

RadioVis::RadioVis(RadioDNS *dns, QObject *parent) : RadioVis(dns, nullptr, parent)
{}

RadioVis::RadioVis(RadioDNS *dns, QNetworkAccessManager *network, QObject *parent)
    : QObject(parent), m_dns(dns), m_network(network ? network : new QNetworkAccessManager(this)), m_socket(new QTcpSocket(this))
{
    Q_ASSERT(m_dns);
    m_watchdog.setParent(this);
    m_retry.setParent(this);
    m_expiry.setParent(this);
    m_watchdog.setSingleShot(true);
    m_retry.setSingleShot(true);
    m_expiry.setSingleShot(true);
    connect(&m_watchdog, &QTimer::timeout, this, [this]() { transportFailed(QStringLiteral("transport timed out"), m_waitingReceipt); });
    connect(&m_retry, &QTimer::timeout, this,
            [this]()
            {
                m_failedEndpoints.clear();
                chooseEndpoint();
            });
    connect(&m_expiry, &QTimer::timeout, this, &RadioVis::restartDiscovery);
    connect(m_socket, &QTcpSocket::connected, this,
            [this]()
            {
                m_socket->write("CONNECT\n\n\0", 10);
                m_watchdog.start(10000);
            });
    connect(m_socket, &QTcpSocket::readyRead, this, &RadioVis::readStomp);
    connect(m_socket, &QTcpSocket::disconnected, this,
            [this]()
            {
                if (!m_endpoint.sse && m_enabled && m_socket->property("radiovisConnected").toBool())
                {
                    transportFailed(QStringLiteral("STOMP disconnected"), m_waitingReceipt);
                }
            });
    connect(m_socket, &QTcpSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError)
            {
                if (!m_endpoint.sse && m_socket->property("radiovisConnected").toBool())
                {
                    transportFailed(m_socket->errorString(), m_waitingReceipt);
                }
            });
}

QString RadioVis::serviceIdentifier(const ServiceListId &service, uint32_t ueid)
{
    const DabSId sid(service.sid());
    return QString("dab/%1/%2/%3/%4")
        .arg(sid.gcc(), 3, 16, QLatin1Char('0'))
        .arg(uint16_t(ueid), 4, 16, QLatin1Char('0'))
        .arg(sid.progSId(), 4, 16, QLatin1Char('0'))
        .arg(service.scids(), 1, 16);
}

void RadioVis::setSettings(bool enabled, bool force)
{
    if (m_enabled == enabled && m_force == force)
    {
        return;
    }
    m_enabled = enabled;
    m_force = force;
    restartDiscovery();
}

void RadioVis::setEnsemble(const RadioControlEnsemble &ensemble)
{
    if (m_ueid != ensemble.ueid)
    {
        m_ueid = ensemble.ueid;
        m_service = ServiceListId();
        m_stompRejected = false;
        restartDiscovery();
    }
}

void RadioVis::setService(const RadioControlServiceComponent &service)
{
    ServiceListId id(service);
    if (m_service.value() != id.value())
    {
        m_service = id;
        m_broadcastKnown = false;
        m_broadcastAvailable = false;
        m_stompRejected = false;
        m_lastEventId.clear();
        m_sseEndpointKey.clear();
        restartDiscovery();
    }
}

void RadioVis::setBroadcastAvailability(bool known, bool available)
{
    if (m_broadcastKnown != known || m_broadcastAvailable != available)
    {
        m_broadcastKnown = known;
        m_broadcastAvailable = available;
        if (m_pendingLookups == 0)
        {
            disconnectTransport();
            setActive(false);
            m_failedEndpoints.clear();
            chooseEndpoint();
        }
    }
}

void RadioVis::stop()
{
    m_service = ServiceListId();
    m_stompRejected = false;
    restartDiscovery();
}

void RadioVis::restartDiscovery()
{
    ++m_generation;
    m_dns->cancel(m_pushRequest);
    m_dns->cancel(m_visRequest);
    m_pushRequest.reset();
    m_visRequest.reset();
    m_retry.stop();
    m_expiry.stop();
    disconnectTransport();
    setActive(false);
    m_endpoints.clear();
    m_failedEndpoints.clear();
    m_pendingLookups = 0;
    if (!m_enabled || !m_service.isValid() || m_ueid == 0 || m_ueid == RADIO_CONTROL_UEID_INVALID)
    {
        return;
    }
    const QString fqdn = RadioDNS::dabFqdn(m_service, m_ueid);
    const quint64 generation = m_generation;
    m_pendingLookups = 2;
    m_pushRequest = m_dns->resolve(fqdn, RadioDNS::Service::RadioPush, this,
                                   [this, generation](const RadioDNS::Result &result) { discoveryResult(true, result, generation); });
    m_visRequest = m_dns->resolve(fqdn, RadioDNS::Service::RadioVis, this,
                                  [this, generation](const RadioDNS::Result &result) { discoveryResult(false, result, generation); });
}

void RadioVis::discoveryResult(bool sse, const RadioDNS::Result &result, quint64 generation)
{
    if (generation != m_generation)
    {
        return;
    }
    if (result.status == RadioDNS::Status::Success)
    {
        for (const auto &record : result.records)
        {
            if (!record.target.isEmpty() && record.target != "." && record.port != 0)
            {
                m_endpoints.append({record, sse});
            }
        }
        if (result.expiresAt > 0)
        {
            const qint64 delay = std::max<qint64>(1000, result.expiresAt - QDateTime::currentMSecsSinceEpoch());
            const int interval = int(std::min<qint64>(delay, std::numeric_limits<int>::max()));
            if (!m_expiry.isActive() || interval < m_expiry.remainingTime())
            {
                m_expiry.start(interval);
            }
        }
    }
    else
    {
        qCDebug(radioVis) << "Discovery unavailable:" << result.error;
    }
    if (--m_pendingLookups == 0)
    {
        if (!m_expiry.isActive())
        {
            m_expiry.start(60000);
        }
        chooseEndpoint();
    }
}

void RadioVis::chooseEndpoint()
{
    if (!m_enabled || !m_service.isValid() || m_pendingLookups != 0)
    {
        return;
    }
    const bool broadcast = m_broadcastKnown && m_broadcastAvailable;
    QVector<Endpoint> candidates;
    quint16 best = std::numeric_limits<quint16>::max();
    for (const Endpoint &endpoint : std::as_const(m_endpoints))
    {
        if ((!endpoint.sse && m_stompRejected) || m_failedEndpoints.contains(endpointKey(endpoint.record, endpoint.sse)) ||
            (!m_force && broadcast && endpoint.record.priority > 100))
        {
            continue;
        }
        if (endpoint.record.priority < best)
        {
            best = endpoint.record.priority;
            candidates.clear();
        }
        if (endpoint.record.priority == best)
        {
            candidates.append(endpoint);
        }
    }
    if (candidates.isEmpty())
    {
        setActive(false);
        if (!m_failedEndpoints.isEmpty())
        {
            m_retry.start(m_sseRetryMs);
        }
        return;
    }
    const bool hasSse = std::any_of(candidates.cbegin(), candidates.cend(), [](const Endpoint &endpoint) { return endpoint.sse; });
    if (hasSse)
    {
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [](const Endpoint &endpoint) { return !endpoint.sse; }),
                         candidates.end());
    }
    QVector<RadioDNS::Record> records;
    for (const auto &candidate : std::as_const(candidates))
    {
        records.append(candidate.record);
    }
    const auto selected = RadioDNS::selectRecord(records);
    for (const auto &candidate : std::as_const(candidates))
    {
        if (candidate.record.target == selected.target && candidate.record.port == selected.port && candidate.record.weight == selected.weight)
        {
            connectEndpoint(candidate);
            return;
        }
    }
}

void RadioVis::connectEndpoint(const Endpoint &endpoint)
{
    disconnectTransport();
    m_endpoint = endpoint;
    m_topic = serviceIdentifier(m_service, m_ueid);
    if (endpoint.sse)
    {
        const QString key = endpointKey(endpoint.record, true);
        if (m_sseEndpointKey != key)
        {
            m_lastEventId.clear();
            m_sseEndpointKey = key;
        }
        QUrl url;
        url.setScheme("https");
        url.setHost(endpoint.record.target);
        url.setPort(endpoint.record.port);
        url.setPath("/radiodns/push/3/" + m_topic + "/image");
        QNetworkRequest request(url);
        request.setRawHeader("Accept", "text/event-stream");
        request.setRawHeader("User-Agent", "AbracaDABra");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setMaximumRedirectsAllowed(5);
        if (!m_lastEventId.isEmpty())
        {
            request.setRawHeader("Last-Event-ID", m_lastEventId);
        }
        m_stream = m_network->get(request);
        QNetworkReply *reply = m_stream.data();
        connect(reply, &QNetworkReply::readyRead, this, &RadioVis::readSse);
        connect(reply, &QNetworkReply::metaDataChanged, this,
                [this, reply]()
                {
                    if (m_stream != reply)
                    {
                        return;
                    }
                    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    const QByteArray type = reply->rawHeader("Content-Type").toLower();
                    if (status == 200 && !type.startsWith("text/event-stream"))
                    {
                        transportFailed(QStringLiteral("Invalid SSE response"));
                    }
                });
        connect(reply, &QNetworkReply::finished, this,
                [this, reply]()
                {
                    if (m_stream == reply)
                    {
                        transportFailed(reply->errorString());
                    }
                    reply->deleteLater();
                });
        m_watchdog.start(30000);
    }
    else
    {
        m_socket->setProperty("radiovisConnected", true);
        m_socket->connectToHost(endpoint.record.target, endpoint.record.port);
        m_watchdog.start(10000);
    }
}

void RadioVis::disconnectTransport()
{
    m_watchdog.stop();
    ++m_imageGeneration;
    m_imageMetadata = {};
    if (m_stream)
    {
        auto reply = m_stream;
        m_stream.clear();
        reply->abort();
        reply->deleteLater();
    }
    if (m_download)
    {
        auto reply = m_download;
        m_download.clear();
        reply->abort();
        reply->deleteLater();
    }
    m_socket->setProperty("radiovisConnected", false);
    m_socket->abort();
    m_buffer.clear();
    m_sseData.clear();
    m_sseEvent.clear();
    m_pendingEventId.clear();
    m_hasPendingEventId = false;
    m_waitingReceipt = false;
    m_stompSubscribed = false;
}

void RadioVis::transportFailed(const QString &reason, bool rejectStomp)
{
    qCDebug(radioVis) << "Transport unavailable:" << reason;
    m_failedEndpoints.insert(endpointKey(m_endpoint.record, m_endpoint.sse));
    if (rejectStomp)
    {
        m_stompRejected = true;
    }
    disconnectTransport();
    setActive(false);
    chooseEndpoint();
}

void RadioVis::setActive(bool active)
{
    if (m_active != active)
    {
        m_active = active;
        emit activeChanged(active);
    }
}

void RadioVis::readSse()
{
    if (!m_stream)
    {
        return;
    }
    m_buffer += m_stream->readAll();
    if (m_buffer.size() > maxFrameSize)
    {
        transportFailed(QStringLiteral("SSE frame too large"));
        return;
    }
    for (;;)
    {
        qsizetype end = 0;
        while (end < m_buffer.size() && m_buffer.at(end) != '\r' && m_buffer.at(end) != '\n')
        {
            ++end;
        }
        if (end == m_buffer.size() || (m_buffer.at(end) == '\r' && end + 1 == m_buffer.size()))
        {
            return;
        }
        const QByteArray line = m_buffer.left(end);
        const qsizetype terminator = m_buffer.at(end) == '\r' && m_buffer.at(end + 1) == '\n' ? 2 : 1;
        m_buffer.remove(0, end + terminator);
        m_watchdog.start(30000);
        processSseLine(line);
        if (!m_stream)
        {
            return;
        }
    }
}

void RadioVis::processSseLine(const QByteArray &line)
{
    if (line.isEmpty())
    {
        if (m_hasPendingEventId)
        {
            m_lastEventId = m_pendingEventId;
            m_hasPendingEventId = false;
        }
        dispatchSse();
        m_sseData.clear();
        m_sseEvent.clear();
        return;
    }
    if (line.startsWith(':'))
    {
        return;
    }
    const qsizetype colon = line.indexOf(':');
    const QByteArray field = colon < 0 ? line : line.left(colon);
    QByteArray value = colon < 0 ? QByteArray() : line.mid(colon + 1);
    if (value.startsWith(' '))
    {
        value.remove(0, 1);
    }
    if (field == "data")
    {
        m_sseData += value + '\n';
        if (m_sseData.size() > maxFrameSize)
        {
            transportFailed(QStringLiteral("SSE event too large"));
        }
    }
    else if (field == "event")
    {
        m_sseEvent = value;
    }
    else if (field == "id" && !value.contains('\0'))
    {
        m_pendingEventId = value;
        m_hasPendingEventId = true;
    }
    else if (field == "retry")
    {
        bool ok = false;
        const int delay = value.toInt(&ok);
        if (ok && delay >= 0)
        {
            m_sseRetryMs = std::clamp(delay, 1000, 60000);
        }
    }
}

void RadioVis::dispatchSse()
{
    if (m_sseEvent != "image" || m_sseData.isEmpty())
    {
        return;
    }
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(m_sseData, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
    {
        qCDebug(radioVis) << "Invalid SSE image event";
        return;
    }
    const QJsonObject obj = doc.object();
    const QJsonValue scope = obj.value("scope");
    QString bearer = m_topic;
    bearer.replace('/', '.');
    bearer.replace(0, 4, "dab:");
    bool matches = false;
    if (scope.isArray())
    {
        for (const auto &value : scope.toArray())
        {
            matches = matches || (value.isString() && value.toString() == bearer);
        }
    }
    if (!matches || !obj.value("src").isString())
    {
        return;
    }
    Image image;
    image.url = QUrl(obj.value("src").toString());
    image.link = obj.value("link").toString();
    if (obj.contains("category"))
    {
        if (!obj.value("category").isObject())
        {
            return;
        }
        const auto category = obj.value("category").toObject();
        if (category.contains("id") != category.contains("slideId"))
        {
            return;
        }
        if (category.contains("id"))
        {
            image.categoryId = category.value("id").toInt(-1);
            image.slideId = category.value("slideId").toInt(-1);
            if (image.categoryId < 1 || image.categoryId > 255 || image.slideId < 1 || image.slideId > 255)
            {
                return;
            }
        }
        image.categoryTitle = category.value("title").toString();
    }
    downloadImage(image);
}

void RadioVis::readStomp()
{
    m_buffer += m_socket->readAll();
    if (m_buffer.size() > maxFrameSize)
    {
        transportFailed(QStringLiteral("STOMP frame too large"));
        return;
    }
    for (;;)
    {
        const qsizetype end = m_buffer.indexOf('\0');
        if (end < 0)
        {
            return;
        }
        QByteArray frame = m_buffer.left(end);
        m_buffer.remove(0, end + 1);
        while (frame.startsWith('\n') || frame.startsWith('\r'))
        {
            frame.remove(0, 1);
        }
        processStompFrame(frame);
        if (!m_socket->property("radiovisConnected").toBool())
        {
            return;
        }
    }
}

void RadioVis::processStompFrame(const QByteArray &frame)
{
    const qsizetype separator = frame.indexOf("\n\n");
    if (separator < 0)
    {
        transportFailed(QStringLiteral("Invalid STOMP frame"), m_waitingReceipt);
        return;
    }
    QList<QByteArray> lines = frame.left(separator).split('\n');
    const QByteArray command = lines.takeFirst().trimmed();
    QHash<QByteArray, QByteArray> headers;
    for (const auto &line : std::as_const(lines))
    {
        const qsizetype colon = line.indexOf(':');
        if (colon > 0)
        {
            headers.insert(line.left(colon), line.mid(colon + 1).trimmed());
        }
    }
    if (m_waitingReceipt)
    {
        if (command != "RECEIPT" || headers.value("receipt-id") != "image")
        {
            transportFailed(QStringLiteral("STOMP subscription rejected"), true);
            return;
        }
        m_waitingReceipt = false;
        m_stompSubscribed = true;
        m_watchdog.stop();
    }
    else if (command == "CONNECTED" && !m_stompSubscribed)
    {
        m_waitingReceipt = true;
        const QByteArray destination = ("/topic/" + m_topic + "/image").toUtf8();
        QByteArray subscription = "SUBSCRIBE\ndestination:" + destination + "\nreceipt:image\n\n";
        subscription.append('\0');
        m_socket->write(subscription);
        m_watchdog.start(10000);
    }
    else if (command == "ERROR")
    {
        transportFailed(QStringLiteral("STOMP error"));
    }
    else if (command == "MESSAGE" && m_stompSubscribed)
    {
        if (headers.value("destination") != ("/topic/" + m_topic + "/image").toUtf8() || headers.value("message-id").isEmpty())
        {
            return;
        }
        const QByteArray body = frame.mid(separator + 2);
        if (!body.startsWith("SHOW "))
        {
            return;
        }
        Image image;
        image.url = QUrl(QString::fromUtf8(body.mid(5)));
        image.link = QString::fromUtf8(headers.value("link"));
        if (headers.contains("CategoryID") != headers.contains("SlideID"))
        {
            return;
        }
        if (headers.contains("CategoryID"))
        {
            bool catOk = false;
            bool slideOk = false;
            image.categoryId = headers.value("CategoryID").toInt(&catOk);
            image.slideId = headers.value("SlideID").toInt(&slideOk);
            if (!catOk || !slideOk || image.categoryId < 1 || image.categoryId > 255 || image.slideId < 1 || image.slideId > 255)
            {
                return;
            }
        }
        image.categoryTitle = QString::fromUtf8(headers.value("CategoryTitle"));
        downloadImage(image);
    }
}

void RadioVis::downloadImage(const Image &image)
{
    if (!validHttpUrl(image.url) || image.url.toString().size() > 512 || image.link.toUtf8().size() > 512 ||
        (!image.link.isEmpty() && !validHttpUrl(QUrl(image.link))) || image.categoryTitle.toUtf8().size() > 128)
    {
        qCDebug(radioVis) << "Invalid slide URL or metadata";
        return;
    }
    ++m_imageGeneration;
    const quint64 generation = m_imageGeneration;
    if (m_download)
    {
        auto old = m_download;
        m_download.clear();
        old->abort();
        old->deleteLater();
    }
    const bool sameImage = m_imageMetadata.downloadedAt.isValid() && image.url == m_imageMetadata.image.url &&
                           image.link == m_imageMetadata.image.link && image.categoryId == m_imageMetadata.image.categoryId &&
                           image.slideId == m_imageMetadata.image.slideId && image.categoryTitle == m_imageMetadata.image.categoryTitle;
    if (sameImage && !m_imageMetadata.noCache && m_imageMetadata.expires.isValid() &&
        QDateTime::currentDateTimeUtc() < std::min(m_imageMetadata.expires, m_imageMetadata.downloadedAt.addSecs(60)))
    {
        return;
    }
    QNetworkRequest request(image.url);
    request.setRawHeader("User-Agent", "AbracaDABra");
    const bool conditional = sameImage && !m_imageMetadata.etag.isEmpty();
    if (conditional)
    {
        request.setRawHeader("If-None-Match", m_imageMetadata.etag);
    }
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(5);
    request.setTransferTimeout(15000);
    m_download = m_network->get(request);
    QNetworkReply *reply = m_download.data();
    connect(reply, &QNetworkReply::downloadProgress, this,
            [reply](qint64 received, qint64 total)
            {
                if (received > maxImageSize || total > maxImageSize)
                {
                    reply->abort();
                }
            });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, image, generation, conditional]()
            {
                if (m_download != reply || generation != m_imageGeneration)
                {
                    reply->deleteLater();
                    return;
                }
                m_download.clear();
                const QDateTime downloadedAt = QDateTime::currentDateTimeUtc();

                // qDebug() << reply->headers();

                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (conditional && status == 304 && reply->error() == QNetworkReply::NoError && validHttpUrl(reply->url()))
                {
                    if (reply->hasRawHeader("Cache-Control"))
                    {
                        const QByteArray cacheControl = reply->rawHeader("Cache-Control");
                        if (hasCacheDirective(cacheControl, "no-store"))
                        {
                            m_imageMetadata = {};
                            reply->deleteLater();
                            return;
                        }
                        m_imageMetadata.noCache = hasCacheDirective(cacheControl, "no-cache");
                    }
                    m_imageMetadata.expires = imageExpiry(reply);
                    if (reply->hasRawHeader("ETag"))
                    {
                        m_imageMetadata.etag = reply->rawHeader("ETag");
                    }
                    reply->deleteLater();
                    return;
                }
                const QByteArray data = reply->readAll();
                const bool validReply = reply->error() == QNetworkReply::NoError && data.size() <= maxImageSize && validHttpUrl(reply->url());
                if (!validReply)
                {
                    reply->deleteLater();
                    transportFailed(QStringLiteral("Slide download failed"));
                    return;
                }
                QBuffer buffer;
                buffer.setData(data);
                buffer.open(QIODevice::ReadOnly);
                QImageReader reader(&buffer);
                const QByteArray format = reader.format().toLower();
                const QSize size = reader.size();
                if ((format != "jpeg" && format != "jpg" && format != "png") || !size.isValid() || size.width() > 4096 || size.height() > 4096 ||
                    reader.read().isNull())
                {
                    reply->deleteLater();
                    transportFailed(QStringLiteral("Invalid slide image"));
                    return;
                }
                const QByteArray cacheControl = reply->rawHeader("Cache-Control");
                if (hasCacheDirective(cacheControl, "no-store"))
                {
                    m_imageMetadata = {};
                }
                else
                {
                    m_imageMetadata.image = image;
                    m_imageMetadata.downloadedAt = downloadedAt;
                    m_imageMetadata.expires = imageExpiry(reply);
                    m_imageMetadata.etag = reply->rawHeader("ETag");
                    m_imageMetadata.noCache = hasCacheDirective(cacheControl, "no-cache");
                }
                reply->deleteLater();
                setActive(true);
                // const QString name = QStringLiteral("radiovis_") +
                //                      QString::fromLatin1(QCryptographicHash::hash(image.url.toEncoded(), QCryptographicHash::Sha256).toHex());
                const QString name = reply->url().fileName();
                emit slideReceived(data, name, format == "png" ? "PNG" : "JPEG", image.link, image.categoryId, image.slideId, image.categoryTitle);
            });
}
