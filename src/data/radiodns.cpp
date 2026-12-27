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
#include <QTimer>
#include <QUrlQuery>
#include <algorithm>
#include <limits>

#include "servicelistid.h"

Q_LOGGING_CATEGORY(radioDns, "RadioDNS", QtInfoMsg)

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
}  // namespace

RadioDNS::RadioDNS(QObject *parent)
#ifdef Q_OS_ANDROID
    : RadioDNS(Backend::DoH, nullptr, parent)
#else
    : RadioDNS(Backend::Native, nullptr, parent)
#endif
{}

RadioDNS::RadioDNS(Backend backend, QNetworkAccessManager *network, QObject *parent) : QObject(parent), m_backend(backend), m_network(network)
{
    if (!m_network)
    {
        m_network = new QNetworkAccessManager(this);
    }
    m_clock.start();
}

QString RadioDNS::dabFqdn(const ServiceListId &service, uint32_t ueid)
{
    DabSId sid(service.sid());
    return QString("%1.%2.%3.%4.dab.radiodns.org")
        .arg(service.scids())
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

void RadioDNS::resolve(const QString &fqdn, Service service, Callback callback)
{
    if (!callback)
    {
        qCWarning(radioDns) << "RadioDNS lookup requires a callback";
        return;
    }
    m_queue.enqueue({normalizedName(fqdn), service, std::move(callback)});
    if (!m_active)
    {
        m_active = true;
        quint64 generation = m_generation;
        QTimer::singleShot(0, this,
                           [this, generation]()
                           {
                               if (generation == m_generation)
                               {
                                   processNext();
                               }
                           });
    }
}

void RadioDNS::cancelAll()
{
    ++m_generation;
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
    if (m_queue.isEmpty())
    {
        m_active = false;
        return;
    }
    const Request &request = m_queue.head();
    if (request.fqdn.isEmpty())
    {
        finish({Status::Error, request.service, {}, QStringLiteral("Empty RadioDNS FQDN")});
        return;
    }
    const QString key = serviceName(request.service) + '.' + request.fqdn;
    auto service = m_serviceCache.constFind(key);
    if (service != m_serviceCache.cend() && service->expires > m_clock.elapsed())
    {
        finish({Status::Success, request.service, service->records, {}, service->canonicalName});
        return;
    }
    auto canonical = m_canonicalCache.constFind(request.fqdn);
    if (canonical != m_canonicalCache.cend() && canonical->expires > m_clock.elapsed())
    {
        lookupService(canonical->name, canonical->expires);
        return;
    }
    lookupCanonical();
}

void RadioDNS::lookupCanonical()
{
    query(m_queue.head().fqdn, true,
          [this](const QueryResult &answer)
          {
              const Request &request = m_queue.head();
              if (answer.status != Status::Success)
              {
                  finish({answer.status, request.service, {}, answer.error});
                  return;
              }
              qint64 expiry = m_clock.elapsed() + qint64(answer.ttl) * 1000;
              if (answer.ttl > 0)
              {
                  m_canonicalCache.insert(request.fqdn, {answer.canonicalName, expiry});
              }
              lookupService(answer.canonicalName, expiry);
          });
}

void RadioDNS::lookupService(const QString &canonical, qint64 canonicalExpiry)
{
    QString name = serviceName(m_queue.head().service) + '.' + canonical;
    query(name, false,
          [this, canonical, canonicalExpiry](const QueryResult &answer)
          {
              const Request &request = m_queue.head();
              if (answer.status == Status::Success)
              {
                  qint64 expiry = std::min(canonicalExpiry, m_clock.elapsed() + qint64(answer.ttl) * 1000);
                  if (expiry > m_clock.elapsed())
                  {
                      m_serviceCache.insert(serviceName(request.service) + '.' + request.fqdn, {answer.records, expiry, canonical});
                  }
              }
              finish({answer.status, request.service, answer.records, answer.error, canonical});
          });
}

void RadioDNS::finish(const Result &result)
{
    Request request = m_queue.dequeue();
    if (result.status == Status::Error)
    {
        qCWarning(radioDns) << request.fqdn << serviceName(request.service) << result.error;
    }
    quint64 generation = m_generation;
    QPointer<RadioDNS> guard(this);
    request.callback(result);
    if (guard && generation == m_generation)
    {
        QTimer::singleShot(0, this,
                           [this, generation]()
                           {
                               if (generation == m_generation)
                               {
                                   processNext();
                               }
                           });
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
