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

#ifndef RADIOVIS_H
#define RADIOVIS_H

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include "radiodns.h"
#include "servicelistid.h"

class QNetworkAccessManager;
class QNetworkReply;
class QTcpSocket;

class RadioVis : public QObject
{
    Q_OBJECT
public:
    explicit RadioVis(RadioDNS *dns, QObject *parent = nullptr);
    RadioVis(RadioDNS *dns, QNetworkAccessManager *network, QObject *parent);
    static QString serviceIdentifier(const ServiceListId &service, uint32_t ueid);

    void setSettings(bool enabled, bool force);
    void setEnsemble(const RadioControlEnsemble &ensemble);
    void setService(const RadioControlServiceComponent &service);
    void setBroadcastAvailability(bool known, bool available);
    void stop();

signals:
    void activeChanged(bool active);
    void slideReceived(const QByteArray &data, const QString &name, const QString &format, const QString &link, int categoryId, int slideId,
                       const QString &categoryTitle);

private:
    struct Endpoint
    {
        RadioDNS::Record record;
        bool sse = false;
    };
    struct Image
    {
        QUrl url;
        QString link;
        QString categoryTitle;
        int categoryId = 0;
        int slideId = 0;
    };
    struct ImageMetadata
    {
        Image image;
        QDateTime downloadedAt;
        QDateTime expires;
        QByteArray etag;
        bool noCache = false;
    };

    void restartDiscovery();
    void discoveryResult(bool sse, const RadioDNS::Result &result, quint64 generation);
    void chooseEndpoint();
    void connectEndpoint(const Endpoint &endpoint);
    void disconnectTransport();
    void transportFailed(const QString &reason, bool rejectStomp = false);
    void readSse();
    void processSseLine(const QByteArray &line);
    void dispatchSse();
    void readStomp();
    void processStompFrame(const QByteArray &frame);
    void downloadImage(const Image &image);
    void setActive(bool active);

    RadioDNS *m_dns;
    QNetworkAccessManager *m_network;
    QPointer<QNetworkReply> m_stream;
    QPointer<QNetworkReply> m_download;
    ImageMetadata m_imageMetadata;
    QTcpSocket *m_socket;
    QTimer m_watchdog;
    QTimer m_retry;
    QTimer m_expiry;
    RadioDNS::RequestHandle m_pushRequest;
    RadioDNS::RequestHandle m_visRequest;
    QVector<Endpoint> m_endpoints;
    QSet<QString> m_failedEndpoints;
    ServiceListId m_service;
    uint32_t m_ueid = 0;
    quint64 m_generation = 0;
    quint64 m_imageGeneration = 0;
    int m_pendingLookups = 0;
    bool m_enabled = false;
    bool m_force = false;
    bool m_broadcastKnown = false;
    bool m_broadcastAvailable = false;
    bool m_active = false;
    bool m_stompRejected = false;
    bool m_stompSubscribed = false;
    bool m_waitingReceipt = false;
    Endpoint m_endpoint;
    QString m_topic;
    QByteArray m_buffer;
    QByteArray m_sseData;
    QByteArray m_sseEvent;
    QByteArray m_lastEventId;
    QByteArray m_pendingEventId;
    bool m_hasPendingEventId = false;
    QString m_sseEndpointKey;
    int m_sseRetryMs = 5000;
};

#endif
