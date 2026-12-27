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

#include "radiodns.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>
#include <algorithm>
#include <limits>

#include "servicelistid.h"

Q_LOGGING_CATEGORY(radioDns, "RadioDNS", QtDebugMsg)

class RadioDNSDelivery : public QObject
{
    Q_OBJECT
signals:
    void completed(const RadioDNS::Result &result);
    void authorityChanged(const RadioDNS::AuthorityEvent &event);
};

namespace
{
QString normalizedName(QString name)
{
    while (name.endsWith('.'))
    {
        name.chop(1);
    }
    return name.toLower();
}

bool jsonUnsigned(const QJsonValue &value, quint32 maximum, quint32 &result)
{
    if (!value.isDouble())
    {
        return false;
    }
    double number = value.toDouble();
    if (number < 0 || number > maximum || number != double(quint32(number)))
    {
        return false;
    }
    result = quint32(number);
    return true;
}

bool jsonTime(const QJsonValue &value, qint64 &result)
{
    if (!value.isDouble())
    {
        return false;
    }
    double number = value.toDouble();
    if (number < 0 || number > 9007199254740991.0 || number != double(qint64(number)))
    {
        return false;
    }
    result = qint64(number);
    return true;
}

QString defaultCacheFile()
{
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (directory.isEmpty())
    {
        qCWarning(radioDns) << "RadioDNS cache directory is unavailable";
        return {};
    }
    return directory + QStringLiteral("/RadioDNS/cache.json");
}
}  // namespace

RadioDNS::RadioDNS(QObject *parent)
#ifdef Q_OS_ANDROID
    : RadioDNS(Backend::DoH, nullptr, parent, defaultCacheFile())
#else
    : RadioDNS(Backend::Native, nullptr, parent, defaultCacheFile())
#endif
{}

RadioDNS::RadioDNS(Backend backend, QNetworkAccessManager *network, QObject *parent, const QString &cacheFile)
    : QObject(parent), m_backend(backend), m_network(network), m_cacheFile(cacheFile)
{
    if (!m_network)
    {
        m_network = new QNetworkAccessManager(this);
    }
    m_saveTimer = new QTimer(this);
    m_saveTimer->setSingleShot(true);
    connect(m_saveTimer, &QTimer::timeout, this, &RadioDNS::saveCache);
    qRegisterMetaType<RadioDNS::Result>();
    qRegisterMetaType<RadioDNS::AuthorityEvent>();
    m_clock.start();
}

RadioDNS::~RadioDNS()
{
    cancelAll();
    if (m_cacheDirty)
    {
        saveCache();
    }
}

QString RadioDNS::dabFqdn(const ServiceListId &service, uint32_t ueid)
{
    DabSId sid(service.sid());
    return QString("%1.%2.%3.%4.dab.radiodns.org")
        .arg(service.scids(), 1, 16)
        .arg(sid.progSId(), 4, 16, QChar('0'))
        .arg(uint16_t(ueid), 4, 16, QChar('0'))
        .arg(sid.gcc(), 3, 16, QChar('0'));
}

QString RadioDNS::serviceName(Service service)
{
    switch (service)
    {
        case Service::RadioEpg:
            return QStringLiteral("_radioepg._tcp");
        case Service::RadioSpi:
            return QStringLiteral("_radiospi._tcp");
        case Service::RadioPush:
            return QStringLiteral("_radiopush._tcp");
        case Service::RadioVis:
            return QStringLiteral("_radiovis._tcp");
        case Service::RadioVisHttp:
            return QStringLiteral("_radiovis-http._tcp");
    }
    Q_UNREACHABLE();
}

RadioDNS::Record RadioDNS::selectRecord(const QVector<Record> &records)
{
    Q_ASSERT(!records.isEmpty());
    quint16 priority =
        std::min_element(records.cbegin(), records.cend(), [](const Record &a, const Record &b) { return a.priority < b.priority; })->priority;
    QVector<Record> candidates;
    quint64 total = 0;
    for (const Record &record : records)
    {
        if (record.priority == priority)
        {
            candidates.append(record);
            total += record.weight;
        }
    }
    if (total == 0)
    {
        return candidates.at(QRandomGenerator::global()->bounded(int(candidates.size())));
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Record &a, const Record &b) { return a.weight == 0 && b.weight != 0; });
    quint64 choice = QRandomGenerator::global()->generate64() % (total + 1);
    quint64 cumulative = 0;
    for (const Record &record : candidates)
    {
        cumulative += record.weight;
        if (choice <= cumulative)
        {
            return record;
        }
    }
    Q_UNREACHABLE();
}

RadioDNS::RequestHandle RadioDNS::resolve(const QString &fqdn, Service service, Callback callback)
{
    return resolve(fqdn, service, this, std::move(callback));
}

RadioDNS::RequestHandle RadioDNS::resolve(const QString &fqdn, Service service, QObject *receiver, Callback callback)
{
    if (!callback || !receiver)
    {
        qCWarning(radioDns) << "RadioDNS lookup requires a receiver and callback";
        return {};
    }
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto generation = m_generation;
    quint64 currentGeneration = generation->load();
    auto delivery = new RadioDNSDelivery;
    connect(
        delivery, &RadioDNSDelivery::completed, receiver,
        [cancelled, callback = std::move(callback), generation, currentGeneration](const Result &result)
        {
            if (!cancelled->load() && generation->load() == currentGeneration)
            {
                callback(result);
            }
        },
        Qt::QueuedConnection);
    connect(receiver, &QObject::destroyed, delivery, [cancelled]() { cancelled->store(true); }, Qt::DirectConnection);
    connect(this, &QObject::destroyed, delivery, &QObject::deleteLater);
    delivery->moveToThread(thread());
    QMetaObject::invokeMethod(
        this,
        [this, fqdn, service, delivery, cancelled, currentGeneration]()
        {
            if (currentGeneration != m_generation->load() || cancelled->load())
            {
                delivery->deleteLater();
                return;
            }
            delivery->setParent(this);
            m_queue.enqueue({normalizedName(fqdn), service, delivery, cancelled});
            if (!m_active)
            {
                m_active = true;
                processNext();
            }
        },
        Qt::QueuedConnection);
    return cancelled;
}

RadioDNS::RequestHandle RadioDNS::subscribe(const QString &fqdn, QObject *receiver, AuthorityCallback callback)
{
    const QString name = normalizedName(fqdn);
    if (name.isEmpty() || !receiver || !callback)
    {
        qCWarning(radioDns) << "RadioDNS subscription requires an FQDN, receiver and callback";
        return {};
    }
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto generation = m_generation;
    const quint64 currentGeneration = generation->load();
    auto delivery = new RadioDNSDelivery;
    connect(
        delivery, &RadioDNSDelivery::authorityChanged, receiver,
        [cancelled, callback = std::move(callback), generation, currentGeneration](const AuthorityEvent &event)
        {
            if (!cancelled->load() && generation->load() == currentGeneration)
            {
                callback(event);
            }
        },
        Qt::QueuedConnection);
    connect(
        receiver, &QObject::destroyed, delivery,
        [resolver = QPointer<RadioDNS>(this), cancelled]()
        {
            cancelled->store(true);
            if (resolver)
            {
                resolver->cancel(cancelled);
            }
        },
        Qt::DirectConnection);
    connect(this, &QObject::destroyed, delivery, &QObject::deleteLater);
    delivery->moveToThread(thread());
    QMetaObject::invokeMethod(
        this,
        [this, name, delivery, cancelled, currentGeneration]()
        {
            if (currentGeneration != m_generation->load() || cancelled->load())
            {
                delivery->deleteLater();
                return;
            }
            delivery->setParent(this);
            if (!m_cacheLoaded)
            {
                loadCache();
            }
            const auto canonical = m_canonicalCache.constFind(name);
            if (canonical != m_canonicalCache.cend() && !m_lastAuthority.contains(name))
            {
                m_lastAuthority.insert(name, canonical->name);
            }
            m_subscriptions.append({name, delivery, cancelled});
        },
        Qt::QueuedConnection);
    return cancelled;
}

void RadioDNS::removeSubscription(const RequestHandle &request)
{
    for (qsizetype i = m_subscriptions.size(); i > 0; --i)
    {
        if (m_subscriptions.at(i - 1).cancelled == request)
        {
            Subscription subscription = m_subscriptions.takeAt(i - 1);
            subscription.delivery->deleteLater();
            bool stillActive = false;
            for (const Subscription &other : std::as_const(m_subscriptions))
            {
                stillActive |= other.fqdn == subscription.fqdn && !other.cancelled->load();
            }
            if (!stillActive)
            {
                m_lastAuthority.remove(subscription.fqdn);
            }
        }
    }
}

void RadioDNS::cancel(const RequestHandle &request)
{
    if (!request)
    {
        return;
    }
    request->store(true);
    auto cancelPending = [this, request]()
    {
        removeSubscription(request);
        if (m_queue.isEmpty() || m_queue.head().cancelled != request || (!m_lookup && !m_reply))
        {
            return;
        }
        const auto &active = m_queue.head();
        for (auto it = std::next(m_queue.cbegin()); it != m_queue.cend(); ++it)
        {
            if (!it->cancelled->load() && it->fqdn == active.fqdn && it->service == active.service)
            {
                return;
            }
        }
        if (m_lookup)
        {
            m_lookup->disconnect(this);
            m_lookup->abort();
            m_lookup->deleteLater();
            m_lookup = nullptr;
        }
        if (m_reply)
        {
            m_reply->disconnect(this);
            m_reply->abort();
            m_reply->deleteLater();
            m_reply = nullptr;
        }
        finish({Status::Error, active.service, {}, QStringLiteral("Cancelled")}, false);
    };
    if (QThread::currentThread() == thread())
    {
        cancelPending();
    }
    else
    {
        QMetaObject::invokeMethod(this, cancelPending, Qt::QueuedConnection);
    }
}

void RadioDNS::cancelAll()
{
    ++(*m_generation);
    for (const Subscription &subscription : std::as_const(m_subscriptions))
    {
        subscription.cancelled->store(true);
        subscription.delivery->deleteLater();
    }
    m_subscriptions.clear();
    m_lastAuthority.clear();
    for (const Request &request : std::as_const(m_queue))
    {
        request.cancelled->store(true);
        request.delivery->deleteLater();
    }
    m_queue.clear();
    m_active = false;
    if (m_lookup)
    {
        m_lookup->disconnect(this);
        m_lookup->abort();
        m_lookup->deleteLater();
        m_lookup = nullptr;
    }
    if (m_reply)
    {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
}

void RadioDNS::processNext()
{
    if (!m_cacheLoaded)
    {
        loadCache();
    }
    if (m_queue.isEmpty())
    {
        m_active = false;
        return;
    }
    const Request &request = m_queue.head();
    if (request.cancelled->load())
    {
        finish({Status::Error, request.service, {}, QStringLiteral("Cancelled")}, false);
        return;
    }
    if (request.fqdn.isEmpty())
    {
        finish({Status::Error, request.service, {}, QStringLiteral("Empty RadioDNS FQDN")});
        return;
    }
    const QString key = serviceName(request.service) + '.' + request.fqdn;
    auto service = m_serviceCache.find(key);
    const qint64 wallNow = QDateTime::currentMSecsSinceEpoch();
    if (service != m_serviceCache.end() && service->expires > m_clock.elapsed() && service->wallExpiry > wallNow)
    {
        finish({Status::Success, request.service, service->records, {}, service->canonicalName, Stage::Service});
        return;
    }
    if (service != m_serviceCache.end())
    {
        m_serviceCache.erase(service);
        scheduleCacheSave();
    }
    auto canonical = m_canonicalCache.find(request.fqdn);
    if (canonical != m_canonicalCache.end() && canonical->expires > m_clock.elapsed() && canonical->wallExpiry > wallNow)
    {
        lookupService(canonical->name, canonical->expires, canonical->wallExpiry, true);
        return;
    }
    if (canonical != m_canonicalCache.end())
    {
        m_canonicalCache.erase(canonical);
        scheduleCacheSave();
    }
    lookupCanonical();
}

void RadioDNS::lookupCanonical()
{
    query(m_queue.head().fqdn, true,
          [this](const QueryResult &answer)
          {
              const Request &request = m_queue.head();
              notifyAuthority(request.fqdn, answer);
              if (answer.status != Status::Success)
              {
                  finish({answer.status, request.service, {}, answer.error});
                  return;
              }
              qint64 expiry = m_clock.elapsed() + qint64(answer.ttl) * 1000;
              qint64 wallExpiry = QDateTime::currentMSecsSinceEpoch() + qint64(answer.ttl) * 1000;
              if (answer.ttl > 0)
              {
                  m_canonicalCache.insert(request.fqdn, {answer.canonicalName, expiry, wallExpiry});
                  scheduleCacheSave();
              }
              lookupService(answer.canonicalName, expiry, wallExpiry, answer.ttl > 0);
          });
}

void RadioDNS::notifyAuthority(const QString &fqdn, const QueryResult &answer)
{
    bool subscribed = false;
    for (const Subscription &subscription : std::as_const(m_subscriptions))
    {
        subscribed |= subscription.fqdn == fqdn && !subscription.cancelled->load();
    }
    if (!subscribed)
    {
        return;
    }
    const QString previous = m_lastAuthority.value(fqdn);
    if (answer.status == Status::Success)
    {
        m_lastAuthority.insert(fqdn, answer.canonicalName);
        if (previous.isEmpty() || previous == answer.canonicalName)
        {
            return;
        }
        const QList<Service> services = {Service::RadioEpg, Service::RadioSpi, Service::RadioPush, Service::RadioVis, Service::RadioVisHttp};
        for (Service service : services)
        {
            m_serviceCache.remove(serviceName(service) + '.' + fqdn);
        }
        scheduleCacheSave();
    }
    else if (previous.isEmpty())
    {
        return;
    }
    const AuthorityEvent event{fqdn, previous, answer.canonicalName, answer.status, answer.error};
    for (const Subscription &subscription : std::as_const(m_subscriptions))
    {
        if (subscription.fqdn == fqdn && !subscription.cancelled->load())
        {
            emit subscription.delivery->authorityChanged(event);
        }
    }
}

void RadioDNS::lookupService(const QString &canonical, qint64 canonicalExpiry, qint64 canonicalWallExpiry, bool checkCanonicalExpiry)
{
    QString name = serviceName(m_queue.head().service) + '.' + canonical;
    query(name, false,
          [this, canonical, canonicalExpiry, canonicalWallExpiry, checkCanonicalExpiry](const QueryResult &answer)
          {
              const Request &request = m_queue.head();
              if (checkCanonicalExpiry && (canonicalExpiry <= m_clock.elapsed() || canonicalWallExpiry <= QDateTime::currentMSecsSinceEpoch()))
              {
                  finish({Status::Error, request.service, {}, QStringLiteral("CNAME expired during SRV lookup"), canonical, Stage::Service});
                  return;
              }
              if (answer.status == Status::Success)
              {
                  qint64 expiry = std::min(canonicalExpiry, m_clock.elapsed() + qint64(answer.ttl) * 1000);
                  qint64 wallExpiry = std::min(canonicalWallExpiry, QDateTime::currentMSecsSinceEpoch() + qint64(answer.ttl) * 1000);
                  if (expiry > m_clock.elapsed() && wallExpiry > QDateTime::currentMSecsSinceEpoch())
                  {
                      m_serviceCache.insert(serviceName(request.service) + '.' + request.fqdn, {answer.records, expiry, canonical, wallExpiry});
                      scheduleCacheSave();
                  }
              }
              finish({answer.status, request.service, answer.records, answer.error, canonical, Stage::Service});
          });
}

void RadioDNS::finish(const Result &result, bool shareResult)
{
    Request request = m_queue.dequeue();
    QList<Request> receivers{request};
    if (shareResult)
    {
        for (qsizetype index = 0; index < m_queue.size();)
        {
            if (m_queue.at(index).fqdn == request.fqdn && m_queue.at(index).service == request.service)
            {
                receivers.append(m_queue.takeAt(index));
            }
            else
            {
                ++index;
            }
        }
    }
    bool logged = false;
    for (const Request &receiver : std::as_const(receivers))
    {
        if (receiver.cancelled->load())
        {
            receiver.delivery->deleteLater();
            continue;
        }
        if (result.status == Status::Error && !logged)
        {
            qCWarning(radioDns) << request.fqdn << serviceName(request.service) << result.error;
            logged = true;
        }
        emit receiver.delivery->completed(result);
        receiver.delivery->deleteLater();
    }
    quint64 generation = m_generation->load();
    QTimer::singleShot(0, this,
                       [this, generation]()
                       {
                           if (generation == m_generation->load())
                           {
                               processNext();
                           }
                       });
}

void RadioDNS::loadCache()
{
    m_cacheLoaded = true;
    if (m_cacheFile.isEmpty())
    {
        return;
    }
    QFile file(m_cacheFile);
    if (!file.exists())
    {
        return;
    }
    if (!file.open(QIODevice::ReadOnly))
    {
        qCWarning(radioDns) << "Cannot read RadioDNS cache:" << file.errorString();
        return;
    }
    QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError)
    {
        qCWarning(radioDns) << "Cannot read RadioDNS cache:" << file.errorString();
        return;
    }
    QJsonParseError error;
    QJsonDocument document = QJsonDocument::fromJson(data, &error);
    QJsonObject root = document.object();
    qint64 savedAt = 0;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 elapsed = m_clock.elapsed();
    if (error.error != QJsonParseError::NoError || !document.isObject() || root.value("version").toInt(-1) != 1 ||
        !jsonTime(root.value("savedAt"), savedAt) || !root.value("canonical").isArray() || !root.value("services").isArray())
    {
        qCWarning(radioDns) << "Invalid RadioDNS cache:" << m_cacheFile;
        return;
    }
    if (savedAt > now)
    {
        qCWarning(radioDns) << "Ignoring RadioDNS cache saved in the future:" << m_cacheFile;
        return;
    }
    bool invalid = false;
    constexpr qint64 maxTtlMs = qint64(std::numeric_limits<quint32>::max()) * 1000;
    for (const QJsonValue &value : root.value("canonical").toArray())
    {
        QJsonObject item = value.toObject();
        QString fqdn = item.value("fqdn").toString();
        QString name = item.value("name").toString();
        qint64 expires = 0;
        if (!value.isObject() || fqdn.isEmpty() || name.isEmpty() || normalizedName(fqdn) != fqdn || normalizedName(name) != name ||
            !jsonTime(item.value("expires"), expires) || expires < savedAt || expires - savedAt > maxTtlMs)
        {
            invalid = true;
            continue;
        }
        if (expires > now)
        {
            m_canonicalCache.insert(fqdn, {name, elapsed + expires - now, expires});
        }
    }
    const QList<Service> services = {Service::RadioEpg, Service::RadioSpi, Service::RadioPush, Service::RadioVis, Service::RadioVisHttp};
    for (const QJsonValue &value : root.value("services").toArray())
    {
        QJsonObject item = value.toObject();
        QString fqdn = item.value("fqdn").toString();
        QString name = item.value("name").toString();
        QString type = item.value("type").toString();
        qint64 expires = 0;
        bool knownType = false;
        for (Service service : services)
        {
            knownType |= type == serviceName(service);
        }
        if (!value.isObject() || fqdn.isEmpty() || name.isEmpty() || normalizedName(fqdn) != fqdn || normalizedName(name) != name || !knownType ||
            !jsonTime(item.value("expires"), expires) || expires < savedAt || expires - savedAt > maxTtlMs || !item.value("records").isArray())
        {
            invalid = true;
            continue;
        }
        if (expires <= now)
        {
            continue;
        }
        auto canonical = m_canonicalCache.constFind(fqdn);
        if (canonical == m_canonicalCache.cend() || canonical->name != name || elapsed + expires - now > canonical->expires)
        {
            invalid = true;
            continue;
        }
        QVector<Record> records;
        bool valid = true;
        for (const QJsonValue &recordValue : item.value("records").toArray())
        {
            QJsonObject record = recordValue.toObject();
            QString target = record.value("target").toString();
            quint32 port, priority, weight, ttl;
            if (!recordValue.isObject() || target.isEmpty() || normalizedName(target) != target || !jsonUnsigned(record.value("port"), 65535, port) ||
                !jsonUnsigned(record.value("priority"), 65535, priority) || !jsonUnsigned(record.value("weight"), 65535, weight) ||
                !jsonUnsigned(record.value("ttl"), std::numeric_limits<quint32>::max(), ttl) || expires - savedAt > qint64(ttl) * 1000)
            {
                valid = false;
                break;
            }
            records.append({target, quint16(port), quint16(priority), quint16(weight), ttl});
        }
        if (!valid || records.isEmpty())
        {
            invalid = true;
            continue;
        }
        m_serviceCache.insert(type + '.' + fqdn, {records, elapsed + expires - now, name, expires});
    }
    if (invalid)
    {
        qCWarning(radioDns) << "Ignoring invalid RadioDNS cache entries:" << m_cacheFile;
    }
}

void RadioDNS::scheduleCacheSave()
{
    if (!m_cacheFile.isEmpty())
    {
        m_cacheDirty = true;
        m_saveTimer->start(250);
    }
}

void RadioDNS::saveCache()
{
    m_cacheDirty = false;
    if (m_cacheFile.isEmpty())
    {
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 elapsed = m_clock.elapsed();
    QJsonArray canonical;
    for (auto it = m_canonicalCache.cbegin(); it != m_canonicalCache.cend(); ++it)
    {
        const qint64 expiry = std::min(now + it->expires - elapsed, it->wallExpiry);
        if (expiry > now)
        {
            canonical.append(QJsonObject{{"fqdn", it.key()}, {"name", it->name}, {"expires", expiry}});
        }
    }
    QJsonArray services;
    const QList<Service> types = {Service::RadioEpg, Service::RadioSpi, Service::RadioPush, Service::RadioVis, Service::RadioVisHttp};
    for (auto it = m_serviceCache.cbegin(); it != m_serviceCache.cend(); ++it)
    {
        const qint64 expiry = std::min(now + it->expires - elapsed, it->wallExpiry);
        if (expiry <= now)
        {
            continue;
        }
        QString type;
        QString fqdn;
        for (Service service : types)
        {
            QString prefix = serviceName(service) + '.';
            if (it.key().startsWith(prefix))
            {
                type = serviceName(service);
                fqdn = it.key().mid(prefix.size());
                break;
            }
        }
        auto cname = m_canonicalCache.constFind(fqdn);
        if (type.isEmpty() || cname == m_canonicalCache.cend() || cname->name != it->canonicalName || cname->expires < it->expires ||
            cname->wallExpiry < it->wallExpiry)
        {
            continue;
        }
        QJsonArray records;
        for (const Record &record : it->records)
        {
            records.append(QJsonObject{{"target", record.target},
                                       {"port", int(record.port)},
                                       {"priority", int(record.priority)},
                                       {"weight", int(record.weight)},
                                       {"ttl", qint64(record.ttl)}});
        }
        services.append(QJsonObject{{"fqdn", fqdn}, {"name", it->canonicalName}, {"type", type}, {"expires", expiry}, {"records", records}});
    }
    QDir directory;
    if (!directory.mkpath(QFileInfo(m_cacheFile).absolutePath()))
    {
        qCWarning(radioDns) << "Cannot create RadioDNS cache directory:" << m_cacheFile;
        return;
    }
    QSaveFile file(m_cacheFile);
    if (!file.open(QIODevice::WriteOnly))
    {
        qCWarning(radioDns) << "Cannot write RadioDNS cache:" << file.errorString();
        return;
    }
    QByteArray data =
        QJsonDocument(QJsonObject{{"version", 1}, {"savedAt", now}, {"canonical", canonical}, {"services", services}}).toJson(QJsonDocument::Compact);
    if (file.write(data) != data.size() || !file.commit())
    {
        qCWarning(radioDns) << "Cannot save RadioDNS cache:" << file.errorString();
    }
}

QDnsLookup *RadioDNS::createLookup(QDnsLookup::Type type, const QString &name)
{
    return new QDnsLookup(type, name, this);
}

void RadioDNS::query(const QString &name, bool cname, std::function<void(const QueryResult &)> callback)
{
    if (m_backend == Backend::Native)
    {
        auto lookup = createLookup(cname ? QDnsLookup::CNAME : QDnsLookup::SRV, name);
        m_lookup = lookup;
        connect(lookup, &QDnsLookup::finished, this,
                [this, lookup, cname, callback]()
                {
                    m_lookup = nullptr;
                    QueryResult answer;
                    if (lookup->error() != QDnsLookup::NoError)
                    {
                        answer.status = lookup->error() == QDnsLookup::NotFoundError ? Status::NotFound : Status::Error;
                        answer.error = lookup->errorString();
                    }
                    else if (cname && !lookup->canonicalNameRecords().isEmpty())
                    {
                        auto record = lookup->canonicalNameRecords().first();
                        answer.canonicalName = normalizedName(record.value());
                        answer.ttl = record.timeToLive();
                        answer.status = answer.canonicalName.isEmpty() ? Status::Error : Status::Success;
                        if (answer.status == Status::Error)
                        {
                            answer.error = QStringLiteral("Empty CNAME target");
                        }
                    }
                    else if (!cname && !lookup->serviceRecords().isEmpty())
                    {
                        answer.ttl = std::numeric_limits<quint32>::max();
                        for (const auto &record : lookup->serviceRecords())
                        {
                            QString target = normalizedName(record.target());
                            if (target.isEmpty())
                            {
                                continue;
                            }
                            answer.records.append({target, record.port(), record.priority(), record.weight(), record.timeToLive()});
                            answer.ttl = std::min(answer.ttl, record.timeToLive());
                        }
                        answer.status = answer.records.isEmpty() ? Status::NotFound : Status::Success;
                    }
                    else
                    {
                        answer.status = Status::NotFound;
                        answer.error = QStringLiteral("No matching DNS records");
                    }
                    lookup->deleteLater();
                    callback(answer);
                });
        QTimer::singleShot(15000, lookup, [lookup]() { lookup->abort(); });
        lookup->lookup();
        return;
    }

    QUrl url(QStringLiteral("https://dns.google/resolve"));
    QUrlQuery parameters;
    parameters.addQueryItem(QStringLiteral("name"), name);
    parameters.addQueryItem(QStringLiteral("type"), cname ? QStringLiteral("CNAME") : QStringLiteral("SRV"));
    url.setQuery(parameters);
    QNetworkRequest request(url);
    request.setTransferTimeout(15000);
    auto reply = m_network->get(request);
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, cname, name, callback]()
            {
                m_reply = nullptr;
                QueryResult answer;
                if (reply->error() != QNetworkReply::NoError)
                {
                    answer.error = reply->errorString();
                }
                else
                {
                    QJsonParseError parseError;
                    QJsonDocument document = QJsonDocument::fromJson(reply->readAll(), &parseError);
                    QJsonObject object = document.object();
                    quint32 status = 0;
                    if (parseError.error != QJsonParseError::NoError || !document.isObject() || !jsonUnsigned(object.value("Status"), 65535, status))
                    {
                        answer.error = QStringLiteral("Invalid DoH response");
                    }
                    else if (status != 0)
                    {
                        answer.status = status == 3 ? Status::NotFound : Status::Error;
                        answer.error = QStringLiteral("DoH DNS status %1").arg(status);
                    }
                    else if (object.contains("Answer") && !object.value("Answer").isArray())
                    {
                        answer.error = QStringLiteral("Invalid DoH answer");
                    }
                    else
                    {
                        answer.status = Status::NotFound;
                        answer.error = QStringLiteral("No matching DNS records");
                        answer.ttl = std::numeric_limits<quint32>::max();
                        for (const QJsonValue &value : object.value("Answer").toArray())
                        {
                            if (!value.isObject())
                            {
                                answer.status = Status::Error;
                                answer.error = QStringLiteral("Invalid DoH record");
                                break;
                            }
                            QJsonObject record = value.toObject();
                            quint32 type;
                            if (!jsonUnsigned(record.value("type"), 65535, type) || !record.value("name").isString() ||
                                record.value("name").toString().isEmpty())
                            {
                                answer.status = Status::Error;
                                answer.error = QStringLiteral("Invalid DoH record");
                                break;
                            }
                            if (type != (cname ? 5u : 33u) || normalizedName(record.value("name").toString()) != normalizedName(name))
                            {
                                continue;
                            }
                            quint32 ttl;
                            if (!jsonUnsigned(record.value("TTL"), std::numeric_limits<quint32>::max(), ttl) || !record.value("data").isString())
                            {
                                answer.status = Status::Error;
                                answer.error = QStringLiteral("Invalid DoH record");
                                break;
                            }
                            QString data = record.value("data").toString();
                            if (cname)
                            {
                                answer.canonicalName = normalizedName(data);
                                if (answer.canonicalName.isEmpty())
                                {
                                    answer.status = Status::Error;
                                    answer.error = QStringLiteral("Empty CNAME target");
                                    break;
                                }
                            }
                            else
                            {
                                QStringList fields = data.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
                                bool priorityOk = false, weightOk = false, portOk = false;
                                uint priority = fields.value(0).toUInt(&priorityOk);
                                uint weight = fields.value(1).toUInt(&weightOk);
                                uint port = fields.value(2).toUInt(&portOk);
                                if (fields.size() != 4 || !priorityOk || !weightOk || !portOk || priority > 65535 || weight > 65535 || port > 65535)
                                {
                                    answer.status = Status::Error;
                                    answer.error = QStringLiteral("Invalid DoH SRV record");
                                    break;
                                }
                                QString target = normalizedName(fields.at(3));
                                if (target.isEmpty())
                                {
                                    if (fields.at(3) == ".")
                                    {
                                        continue;
                                    }
                                    answer.status = Status::Error;
                                    answer.error = QStringLiteral("Invalid DoH SRV target");
                                    break;
                                }
                                answer.records.append({target, quint16(port), quint16(priority), quint16(weight), ttl});
                            }
                            answer.ttl = std::min(answer.ttl, ttl);
                            answer.status = Status::Success;
                            answer.error.clear();
                        }
                    }
                }
                reply->deleteLater();
                callback(answer);
            });
}

#include "radiodns.moc"
