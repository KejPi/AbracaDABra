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
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;
class ServiceListId;
class RadioDNSDelivery;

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
    enum class Stage
    {
        Canonical,
        Service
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
        Stage stage = Stage::Canonical;
    };

    struct AuthorityEvent
    {
        QString fqdn;
        QString previousName;
        QString canonicalName;
        Status status = Status::Error;
        QString error;
    };

    using Callback = std::function<void(const Result &)>;
    using RequestHandle = std::shared_ptr<std::atomic_bool>;
    using AuthorityCallback = std::function<void(const AuthorityEvent &)>;

    explicit RadioDNS(QObject *parent = nullptr);
    ~RadioDNS() override;
    // An injected network manager must outlive the resolver and share its thread. An empty cache path disables persistence.
    RadioDNS(Backend backend, QNetworkAccessManager *network, QObject *parent = nullptr, const QString &cacheFile = {});

    static QString dabFqdn(const ServiceListId &service, uint32_t ueid);
    static QString serviceName(Service service);
    // records must not be empty.
    static Record selectRecord(const QVector<Record> &records);

    // The callback is queued to receiver's thread and dropped when receiver is destroyed or the request is cancelled.
    RequestHandle resolve(const QString &fqdn, Service service, QObject *receiver, Callback callback);
    RequestHandle resolve(const QString &fqdn, Service service, Callback callback);
    // Subscriptions do not initiate DNS lookups; callbacks run in the receiver's thread.
    RequestHandle subscribe(const QString &fqdn, QObject *receiver, AuthorityCallback callback);
    void cancel(const RequestHandle &request);
    // Called in the resolver's thread during shutdown.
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
        RadioDNSDelivery *delivery;
        RequestHandle cancelled;
    };
    struct CanonicalCacheEntry
    {
        QString name;
        qint64 expires;
        qint64 wallExpiry;
    };
    struct Subscription
    {
        QString fqdn;
        RadioDNSDelivery *delivery;
        RequestHandle cancelled;
    };
    struct ServiceCacheEntry
    {
        QVector<Record> records;
        qint64 expires;
        QString canonicalName;
        qint64 wallExpiry;
    };

    void processNext();
    void lookupCanonical();
    void lookupService(const QString &canonical, qint64 canonicalExpiry, qint64 canonicalWallExpiry, bool checkCanonicalExpiry);
    void query(const QString &name, bool cname, std::function<void(const QueryResult &)> callback);
    void finish(const Result &result, bool shareResult = true);
    void notifyAuthority(const QString &fqdn, const QueryResult &answer);
    void removeSubscription(const RequestHandle &request);
    void loadCache();
    void scheduleCacheSave();
    void saveCache();

    Backend m_backend;
    QNetworkAccessManager *m_network;
    QDnsLookup *m_lookup = nullptr;
    QNetworkReply *m_reply = nullptr;
    QQueue<Request> m_queue;
    QList<Subscription> m_subscriptions;
    QHash<QString, QString> m_lastAuthority;
    bool m_active = false;
    std::shared_ptr<std::atomic<quint64>> m_generation = std::make_shared<std::atomic<quint64>>(0);
    QElapsedTimer m_clock;
    QString m_cacheFile;
    bool m_cacheLoaded = false;
    bool m_cacheDirty = false;
    QTimer *m_saveTimer;
    QHash<QString, CanonicalCacheEntry> m_canonicalCache;
    QHash<QString, ServiceCacheEntry> m_serviceCache;
};

Q_DECLARE_METATYPE(RadioDNS::Result)
Q_DECLARE_METATYPE(RadioDNS::AuthorityEvent)

#endif
