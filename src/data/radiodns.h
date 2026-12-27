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

#ifndef RADIODNS_H
#define RADIODNS_H

#include <QDnsLookup>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QVector>
#include <cstdint>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class ServiceListId;

class RadioDNS : public QObject
{
    Q_OBJECT

public:
    enum class Service
    {
        RadioEpg,
        RadioSpi,
        RadioPush,
        RadioVis,
        RadioVisHttp
    };
    enum class Backend
    {
        Native,
        DoH
    };
    enum class Status
    {
        Success,
        NotFound,
        Error
    };

    struct Record
    {
        QString target;
        quint16 port = 0;
        quint16 priority = 0;
        quint16 weight = 0;
        quint32 ttl = 0;
    };

    struct Result
    {
        Status status = Status::Error;
        Service service = Service::RadioEpg;
        QVector<Record> records;
        QString error;
        QString canonicalName;
    };

    using Callback = std::function<void(const Result &)>;

    explicit RadioDNS(QObject *parent = nullptr);
    // An injected network manager must outlive the resolver and share its thread.
    RadioDNS(Backend backend, QNetworkAccessManager *network, QObject *parent = nullptr);

    static QString dabFqdn(const ServiceListId &service, uint32_t ueid);
    static QString serviceName(Service service);
    // records must not be empty.
    static Record selectRecord(const QVector<Record> &records);

    // Results are delivered asynchronously in this object's thread. cancelAll drops pending callbacks.
    void resolve(const QString &fqdn, Service service, Callback callback);
    void cancelAll();

protected:
    virtual QDnsLookup *createLookup(QDnsLookup::Type type, const QString &name);

private:
    struct QueryResult
    {
        Status status = Status::Error;
        QString canonicalName;
        QVector<Record> records;
        quint32 ttl = 0;
        QString error;
    };
    struct Request
    {
        QString fqdn;
        Service service;
        Callback callback;
    };
    struct CanonicalCacheEntry
    {
        QString name;
        qint64 expires;
    };
    struct ServiceCacheEntry
    {
        QVector<Record> records;
        qint64 expires;
        QString canonicalName;
    };

    void processNext();
    void lookupCanonical();
    void lookupService(const QString &canonical, qint64 canonicalExpiry);
    void query(const QString &name, bool cname, std::function<void(const QueryResult &)> callback);
    void finish(const Result &result);

    Backend m_backend;
    QNetworkAccessManager *m_network;
    QDnsLookup *m_lookup = nullptr;
    QNetworkReply *m_reply = nullptr;
    QQueue<Request> m_queue;
    bool m_active = false;
    quint64 m_generation = 0;
    QElapsedTimer m_clock;
    QHash<QString, CanonicalCacheEntry> m_canonicalCache;
    QHash<QString, ServiceCacheEntry> m_serviceCache;
};

#endif
