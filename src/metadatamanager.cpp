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

#include "metadatamanager.h"

#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QIODevice>
#include <QLinearGradient>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QTransform>
#include <algorithm>
#include <cmath>

#include "epgtime.h"
#include "spiapp.h"

Q_LOGGING_CATEGORY(metadataManager, "MetadataManager", QtInfoMsg)

MetadataManager::MetadataManager(const ServiceList *serviceList, QObject *parent)
    : QObject(parent),
      m_serviceList(serviceList),
      m_isLoadingFromCache(false),
      m_cleanEpgCache(true),
      m_networkManager(new QNetworkAccessManager(this))
{}

MetadataManager::~MetadataManager()
{
    if (m_cleanEpgCache && EPGTime::getInstance()->isValid())
    {  // do chache maintenance
        QDir directory(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/EPG/");
        QStringList xmlFiles = directory.entryList({"*_PI.xml"}, QDir::Files);
        QString currentDateStr2 = EPGTime::getInstance()->currentDate().addDays(-2).toString("yyyyMMdd");
        for (const QString &filename : std::as_const(xmlFiles))
        {
            if (filename.first(8) < currentDateStr2)
            {  // scope is out of range
                qCDebug(metadataManager) << "File" << filename << "is old ===> deleting";
                directory.remove(filename);
            }
        }
    }
}

void MetadataManager::processXML(const QString &xml, const QString &scopeId, uint16_t decoderId)
{
    QDomDocument xmldocument;
    if (!xmldocument.setContent(xml, QDomDocument::ParseOption::UseNamespaceProcessing))
    {
        qCWarning(metadataManager) << "Failed to parse SPI document for:" << scopeId;
        qCDebug(metadataManager) << qPrintable(xmldocument.toString());
        return;
    }

    qCDebug(metadataManager) << qPrintable(xmldocument.toString());

    QDomElement docElem = xmldocument.documentElement();
    if ("serviceInformation" == docElem.tagName())
    {
        QDomNode node = docElem.firstChild();
        while (!node.isNull())
        {  // ETSI TS 102 818 V3.4.1 [6.2]
            // serviceInformation: can contain zero or one of each of the following elements in this order:
            //      services
            //      serviceGroups
            QDomElement element = node.toElement();  // try to convert the node to an element
            if (!element.isNull())
            {
                if (("services" == element.tagName()) || ("ensemble" == element.tagName()))
                {
                    QDomNode servicesNode = element.firstChild();
                    while (!servicesNode.isNull())
                    {  // ETSI TS 102 818 V3.4.1 [6.3]
                        // Services element can contain zero or one "serviceProvider" element and zero or more "service" elements
                        QDomElement servicesElement = servicesNode.toElement();  // try to convert the node to an element
                        if (!servicesElement.isNull())
                        {
                            if ("service" == servicesElement.tagName())
                            {  // ETSI TS 102 818 V3.4.1 [6.5]
                                // Service element describes metadata and available bearers for a service.
                                QStringList sidList;
                                serviceInfo_t serviceInfo;

                                // first analyze bearer(s)
                                QDomNodeList bearerList = servicesElement.elementsByTagName("bearer");
                                for (int b = 0; b < bearerList.count(); ++b)
                                {
                                    QDomElement bearerElement = bearerList.at(b).toElement();  // try to convert the node to an element
                                    if (!bearerElement.isNull())
                                    {
                                        QString bearer = bearerElement.attribute("id", "");
                                        static const QRegularExpression sidRegex("dab:[a-f0-9]([a-f0-9]{2}).(\\w{4}).(\\w{4}.\\d+)",
                                                                                 QRegularExpression::CaseInsensitiveOption);
                                        QRegularExpressionMatch match = sidRegex.match(bearer);
                                        if (match.hasMatch())
                                        {  // found valid DAB SId ==> service is available in DAB
                                            QString sidStr = QString("%1%2/%1%3").arg(match.captured(1), match.captured(3), match.captured(2));
                                            // this creates string like e2abcd.1/E22004 for SId with ECC=E2, SID=ABCD and SCIds=1 and ens ID 2004
                                            if (!sidList.contains(sidStr))
                                            {  // append if not in list
                                                sidList.append(sidStr);
                                            }
                                        }
                                    }
                                }

                                QDomNode serviceNode = servicesElement.firstChild();
                                while (!serviceNode.isNull())
                                {  // ETSI TS 102 818 V3.4.1 [6.5]
                                    // Service element can contain the following elements, which should be provided in the defined order:
                                    // * nameGroup (shortName, mediumName, longName);
                                    // * alias;
                                    // * phoneme;
                                    // * mediaDescription;
                                    // * genre;
                                    // * keywords;
                                    // * link;
                                    // * bearer;
                                    // * radiodns;
                                    // * geolocation;
                                    // * serviceGroupMember

                                    if (!sidList.isEmpty())
                                    {  // at least one valid DAB SId was found => go through elements
                                        QDomElement serviceElement = serviceNode.toElement();  // try to convert the node to an element
                                        if (!serviceElement.isNull())
                                        {  // ETSI TS 102 818 V3.4.1 [6.5]
                                            // at lease one of these shall be provided
                                            if (("shortName" == serviceElement.tagName()) || ("mediumName" == serviceElement.tagName()) ||
                                                ("longName" == serviceElement.tagName()))
                                            {
                                                serviceInfo[serviceElement.tagName()] = serviceElement.text();
                                            }
                                            else if ("mediaDescription" == serviceElement.tagName())
                                            {
                                                QDomNode mediaDescNode = serviceElement.firstChild();
                                                while (!mediaDescNode.isNull())
                                                {
                                                    QDomElement mediaDescElement =
                                                        mediaDescNode.toElement();  // try to convert the node to an element
                                                    if (!mediaDescElement.isNull())
                                                    {
                                                        if (("shortDescription" == mediaDescElement.tagName()) ||
                                                            ("longDescription" == mediaDescElement.tagName()))
                                                        {  // service description long and/or short
                                                            serviceInfo[mediaDescElement.tagName()] = mediaDescElement.text();
                                                        }
                                                        else if ("multimedia" == mediaDescElement.tagName())
                                                        {  // Service logos shall be provided using the mediaDescription/multimedia element
                                                            QString type = mediaDescElement.attribute("type");
                                                            QString url = mediaDescElement.attribute("url");
                                                            QString width = mediaDescElement.attribute("width");
                                                            QString height = mediaDescElement.attribute("height");
                                                            QString ext = "png";
                                                            if ("logo_colour_square" == type)
                                                            {
                                                                width = height = "32";
                                                            }
                                                            else if ("logo_colour_rectangle" == type)
                                                            {
                                                                width = "112";
                                                                height = "32";
                                                            }
                                                            else
                                                            {
                                                                if (mediaDescElement.attribute("mimeValue") == "image/jpeg")
                                                                {
                                                                    ext = "jpg";
                                                                }
                                                            }
                                                            int widthVal = width.toInt();
                                                            int heightVal = height.toInt();

                                                            // only SLS size, square 128x128 or logo size is accepted
                                                            if (((widthVal == 320) && (heightVal == 240)) ||
                                                                ((widthVal == 32) && (heightVal == 32)) || ((widthVal == 128) && (heightVal == 128)))
                                                            {
                                                                // create single request for multiple files
                                                                if (sidList.isEmpty() == false)
                                                                {
                                                                    QString fileNames;
                                                                    for (const QString &sidStr : sidList)
                                                                    {  // ask for logo for each SId (actually there should be only one valid DAB SId)
                                                                        fileNames.append(QString("%1/%2x%3.%4|").arg(sidStr, width, height, ext));
                                                                    }
                                                                    qCDebug(metadataManager) << url << "===>" << fileNames;
                                                                    emit getFile(decoderId, url, fileNames.chopped(1));  // remove last |
                                                                }
                                                            }
                                                        }
                                                    }
                                                    mediaDescNode = mediaDescNode.nextSibling();
                                                }
                                            }
                                        }
                                    }
                                    serviceNode = serviceNode.nextSibling();
                                }
                                for (const QString &sidStr : sidList)
                                {  // insert in database
                                    qCDebug(metadataManager) << sidStr << serviceInfo;
                                    m_info.insert(sidStr, serviceInfo);
                                }
                            }
                            else if ("serviceProvider" == servicesElement.tagName())
                            {  // not service/ensemble or serviceGroups
                                // this should not happen for XML from internet but it may be coming from binary encondig that does not support
                                // serviceProvider element
                                qCDebug(metadataManager, "serviceProvider found");
                            }
                            else
                            {  // not service/ensemble or serviceGroups
                                // this may happen for XML coming from binary encondig that does not support serviceProvider element
                                // in this case services element has id attribute that is UEID
                                // ETSI TS 102 371 V3.2.1 [4.17.1 DAB ensemble element encoding]
                                if (element.hasAttribute("id"))
                                {
                                    qCDebug(metadataManager) << "Ensemble" << element.attribute("id") << servicesElement.tagName();

                                    QString eidStr = element.attribute("id");
                                    bool isEidValid = (eidStr.length() == 6);
                                    if (isEidValid)
                                    {
                                        eidStr.toInt(&isEidValid, 16);
                                    }
                                    if (isEidValid && "mediaDescription" == servicesElement.tagName())
                                    {
                                        QDomNode mediaDescNode = servicesElement.firstChild();
                                        while (!mediaDescNode.isNull())
                                        {
                                            QDomElement mediaDescElement = mediaDescNode.toElement();  // try to convert the node to an element
                                            if (!mediaDescElement.isNull())
                                            {
                                                if ("multimedia" == mediaDescElement.tagName())
                                                {  // Ensemble logos shall be provided using the mediaDescription/multimedia element
                                                    QString type = mediaDescElement.attribute("type");
                                                    QString url = mediaDescElement.attribute("url");
                                                    QString width = mediaDescElement.attribute("width");
                                                    QString height = mediaDescElement.attribute("height");
                                                    QString ext = "png";
                                                    if ("logo_colour_square" == type)
                                                    {
                                                        width = height = "32";
                                                    }
                                                    else if ("logo_colour_rectangle" == type)
                                                    {
                                                        width = "112";
                                                        height = "32";
                                                    }
                                                    else
                                                    {
                                                        if (mediaDescElement.attribute("mimeValue") == "image/jpeg")
                                                        {
                                                            ext = "jpg";
                                                        }
                                                    }
                                                    int widthVal = width.toInt();
                                                    int heightVal = height.toInt();

                                                    // only SLS size or logo size is accepted
                                                    if (((widthVal == 320) && (heightVal == 240)) || ((widthVal == 32) && (heightVal == 32)))
                                                    {
                                                        // ask for logo
                                                        QString filename = QString("%1/%2x%3.%4").arg(eidStr, width, height, ext);
                                                        qCDebug(metadataManager) << url << "===>" << filename;

                                                        emit getFile(decoderId, url, filename);
                                                    }
                                                }
                                            }
                                            mediaDescNode = mediaDescNode.nextSibling();
                                        }
                                    }
                                }
                            }
                        }
                        servicesNode = servicesNode.nextSibling();
                    }
                }
                else if ("serviceGroups" == element.tagName())
                {
                    qCDebug(metadataManager, "serviceGroups found");
                }
                else
                {  // not service/ensemble or serviceGroups - this should not happen
                    qCDebug(metadataManager) << element.tagName();
                }
            }
            node = node.nextSibling();
        }
    }
    else if ("epg" == docElem.tagName())
    {
        // qCInfo(metadataManager) << "======================= EPG =========================>";
        // qCInfo(metadataManager) << qPrintable(xmldocument.toString());
        // qCInfo(metadataManager) << "<=====================================================";
        QDomNode node = docElem.firstChild();
        while (!node.isNull())
        {
            QDomElement element = node.toElement();  // try to convert the node to an element.
            if (!element.isNull() && ("schedule" == element.tagName()))
            {
                QString scStart;
                QString scId = scopeId;
                if (!element.firstChildElement("scope").isNull())
                {  // found scope element
                    QDomElement scope = element.firstChildElement("scope");
                    scStart = scope.attribute("startTime");
                    QDomElement serviceScope = scope.firstChildElement("serviceScope");
                    while (!serviceScope.isNull())
                    {
                        ServiceListId id = bearerToServiceId(serviceScope.attribute("id"));
                        if (id.isValid())
                        {  // found valid DAB service scope
                            scId = serviceScope.attribute("id");
                            break;
                        }
                        serviceScope = serviceScope.nextSiblingElement("serviceScope");
                    }
                }

                qCDebug(metadataManager) << "Service scope ID:" << scId;
                if (!scId.isEmpty() && !scStart.isEmpty())
                {
                    ServiceListId id = bearerToServiceId(scId);
                    if (id.isValid())
                    {
                        bool valid = false;
                        QDomElement child = element.firstChildElement("programme");
                        while (!child.isNull())
                        {
                            valid = parseProgramme(child, id) || valid;
                            child = child.nextSiblingElement("programme");
                        }

                        if (m_epgList.value(id, nullptr) != nullptr)
                        {  // bound memory growth: drop past programme events once new data is added
                            m_epgList[id]->pruneOlderThan(EPGTime::getInstance()->currentDate().addDays(-1));
                        }

                        if (!m_isLoadingFromCache && valid)
                        {  // save parsed file to the cache
                            // "20140805_e1c221.0_PI.xml"
                            QString filename = QString("%1/EPG/%2_%3.%4_PI.xml")
                                                   .arg(QStandardPaths::writableLocation(QStandardPaths::CacheLocation),
                                                        QDateTime::fromString(scStart, Qt::ISODate)
                                                            .toUTC()
                                                            .toOffsetFromUtc(EPGTime::getInstance()->ltoSec())
                                                            .toString("yyyyMMdd"))
                                                   .arg(id.sid(), 6, 16, QChar('0'))
                                                   .arg(id.scids());

                            QDir dir;
                            dir.mkpath(QFileInfo(filename).absolutePath());
                            QFile file(filename);
                            if (!file.exists())
                            {
                                if (file.open(QIODevice::WriteOnly))
                                {
                                    QTextStream output(&file);
                                    output << xml;
                                    file.close();
                                }
                            }
                            else
                            {
                                // qDebug() << "!!!!!!!!!!!!!!!!!!!!!!!!! File EXISTS";
                            }
                        }
                    }
                }
            }
            node = node.nextSibling();
        }
    }
    else
    {
        qCInfo(metadataManager) << "=====================================================>";
        qCInfo(metadataManager) << qPrintable(xmldocument.toString());
        qCInfo(metadataManager) << "<=====================================================";
    }
}

bool MetadataManager::parseProgramme(const QDomElement &element, const ServiceListId &id)
{
    bool ret = false;

    // ETSI TS 102 818 V3.3.1 (2020-08) [7.8]
    // The location element may appear zero or more times within a programme or programmeEvent element.
    QList<EPGModelItem *> itemList;
    int ltoSec = EPGTime::getInstance()->ltoSec();
    QDomElement locationElement = element.firstChildElement("location");
    while (!locationElement.isNull())
    {
        QDomElement timeElement = locationElement.firstChildElement("time");
        while (!timeElement.isNull())
        {
            EPGModelItem *progItem = new EPGModelItem;

            QDateTime startTime = QDateTime::fromString(timeElement.attribute("time"), Qt::ISODate);
            progItem->setStartTime(startTime.toUTC().toOffsetFromUtc(ltoSec));

            // ETSI TS 102 818 V3.3.1 (2020-08) [5.2.5 duration type]
            // Duration is based on the ISO 8601 [2] format: PTnHnMnS, where "T" represents the date/time separator,
            // "nH" the number of hours, "nM" the number of minutes and "nS" the number of seconds.
            static const QRegularExpression durationRe("^PT((\\d+)H)?((\\d+)M)?((\\d+)S)?");
            QRegularExpressionMatch match = durationRe.match(timeElement.attribute("duration"));
            int duration = 0;
            if (match.hasMatch())
            {
                // hours
                duration += 3600 * (match.captured(2).isEmpty() ? 0 : match.captured(2).toInt());
                // minutes
                duration += 60 * (match.captured(4).isEmpty() ? 0 : match.captured(4).toInt());
                // seconds
                duration += (match.captured(6).isEmpty() ? 0 : match.captured(6).toInt());

                progItem->setDurationSec(duration);
                progItem->setShortId(element.attribute("shortId").toInt());

                itemList.append(progItem);
            }
            else
            {  // duration not valid
                delete progItem;
            }

            timeElement = timeElement.nextSiblingElement("time");
        }
        locationElement = locationElement.nextSiblingElement("location");
    }

    QDomElement child = element.firstChildElement();
    while (!child.isNull())
    {
        if ("longName" == child.tagName())
        {
            for (auto &progItem : itemList)
            {
                progItem->setLongName(child.text());
            }
        }
        else if ("mediumName" == child.tagName())
        {
            for (auto &progItem : itemList)
            {
                progItem->setMediumName(child.text());
            }
        }
        else if ("shortName" == child.tagName())
        {
            for (auto &progItem : itemList)
            {
                progItem->setShortName(child.text());
            }
        }
        else if ("mediaDescription" == child.tagName())
        {
            for (auto &progItem : itemList)
            {
                parseDescription(child, progItem);
            }
        }

        child = child.nextSiblingElement();
    }

    if (!itemList.isEmpty())
    {
        if (m_epgList.value(id, nullptr) == nullptr)
        {
            EPGModel *model = new EPGModel(this);
            model->setServiceId(id);
            m_epgList[id] = model;
            emit epgModelChanged(id);
            emit epgAvailable();
        }

        for (auto &progItem : itemList)
        {
            if (progItem->startTime().date() < EPGTime::getInstance()->currentDate().addDays(7))
            {
                addEpgDate(progItem->startTime().date());
                ret = m_epgList[id]->addItem(progItem) || ret;
            }
            else
            {
                delete progItem;
            }
        }
    }

    return ret;
}

void MetadataManager::parseDescription(const QDomElement &element, EPGModelItem *progItem)
{
    QDomElement child = element.firstChildElement();
    while (!child.isNull())
    {
        if ("shortDescription" == child.tagName())
        {
            progItem->setShortDescription(child.text().replace(QChar('\\'), QChar()).trimmed());
        }
        else if ("longDescription" == child.tagName())
        {
            progItem->setLongDescription(child.text().replace(QChar('\\'), QChar()).trimmed());
        }

        child = child.nextSiblingElement();
    }
}

ServiceListId MetadataManager::bearerToServiceId(const QString &bearerUri) const
{  // ETSI TS 103 270 V1.4.1 (2022-05) [5.1.2.4 Construction of bearerURI]
    // The bearerURI for a DAB/DAB+ service is compiled as follows:
    // dab:<gcc>.<eid>.<sid>.<scids>[.<uatype>]
    // example: dab:de0.10bc.d210.0
    static const QRegularExpression re("dab:[0-9a-f]([0-9a-f]{2})\\.[0-9a-f]{4}\\.([0-9a-f]{4})\\.(\\d).*",
                                       QRegularExpression::CaseInsensitiveOption);

    QRegularExpressionMatch match = re.match(bearerUri);
    if (match.hasMatch())
    {
        uint32_t sid = QString(match.captured(1) + match.captured(2)).toUInt(nullptr, 16);
        uint8_t scids = match.captured(3).toInt();
        return ServiceListId(sid, scids);
    }
    return ServiceListId();
}

void MetadataManager::onFileReceived(const QByteArray &data, const QString &requestId)
{
    if (data.size() == 0)
    {  // empty data, do nothing
        return;
    }

    // requestId contiaing multiple filenames separated by |
    QStringList fileNames = requestId.split("|");

    for (const auto &fname : std::as_const(fileNames))
    {
        if (fname.isEmpty())
        {
            continue;
        }

        qCDebug(metadataManager) << fname;

        QString filename = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/" + fname;

        // service:  "e21234.0/e22139/320x240.jpg"
        // ensemble: "e24321/320x240.jpg"
        static const QRegularExpression re("([0-9a-f]{6})(\\.(\\d+))?(/[0-9a-f]{6})?/(\\d+x\\d+)\\..*", QRegularExpression::CaseInsensitiveOption);

        QDir dir;
        dir.mkpath(QFileInfo(filename).absolutePath());

        QFile file(filename);
        if (file.exists())
        {
            QCryptographicHash md5gen(QCryptographicHash::Md5);
            QFile file(filename);
            if (file.open(QIODevice::ReadOnly))
            {
                md5gen.addData(file.readAll());
                file.close();
            }

            QByteArray md5FileInCache = md5gen.result();
            md5gen.reset();
            md5gen.addData(data);
            if (md5gen.result() != md5FileInCache)
            {  // different file => overwrite
                if (file.open(QIODevice::WriteOnly))
                {
                    file.write(data);
                    file.close();
                }

                QRegularExpressionMatch match = re.match(requestId);
                if (match.hasMatch())
                {
                    if (match.captured(2).isEmpty())
                    {  // ensemble
                        uint32_t ueid = match.captured(1).toUInt(nullptr, 16);
                        QString size = match.captured(5);
                        MetadataRole role = MetadataRole::SLSLogo;
                        if (size == "32x32")
                        {
                            role = MetadataRole::SmallLogo;
                        }
                        else if (size == "128x128")
                        {
                            role = MetadataRole::SquareLogo;
                        }
                        emit dataUpdated(ServiceListId(174928, ueid), role);  // using some frequency (5A)
                    }
                    else
                    {
                        uint32_t sid = match.captured(1).toUInt(nullptr, 16);
                        uint8_t scids = match.captured(3).toUInt();
                        QString size = match.captured(5);
                        MetadataRole role = MetadataRole::SLSLogo;
                        if (size == "32x32")
                        {
                            role = MetadataRole::SmallLogo;
                        }
                        else if (size == "128x128")
                        {
                            role = MetadataRole::SquareLogo;
                        }
                        emit dataUpdated(ServiceListId(sid, scids), role);
                    }
                }
            }
            else
            { /* do nothing, file is the same */
                qCDebug(metadataManager) << filename << "is the same";
            }
        }
        else
        {
            if (file.open(QIODevice::WriteOnly))
            {
                file.write(data);
                file.close();
            }

            QRegularExpressionMatch match = re.match(requestId);
            if (match.hasMatch())
            {
                if (match.captured(2).isEmpty())
                {  // ensemble
                    uint32_t ueid = match.captured(1).toUInt(nullptr, 16);
                    QString size = match.captured(5);
                    MetadataRole role = MetadataRole::SLSLogo;
                    if (size == "32x32")
                    {
                        role = MetadataRole::SmallLogo;
                    }
                    else if (size == "128x128")
                    {
                        role = MetadataRole::SquareLogo;
                    }
                    emit dataUpdated(ServiceListId(174928, ueid), role);  // using some frequency (5A)
                }
                else
                {
                    uint32_t sid = match.captured(1).toUInt(nullptr, 16);
                    uint8_t scids = match.captured(3).toUInt();
                    QString size = match.captured(5);
                    MetadataRole role = MetadataRole::SLSLogo;
                    if (size == "32x32")
                    {
                        role = MetadataRole::SmallLogo;
                    }
                    else if (size == "128x128")
                    {
                        role = MetadataRole::SquareLogo;
                    }
                    emit dataUpdated(ServiceListId(sid, scids), role);
                }
            }
        }
    }
}

QString MetadataManager::squareLogoFilePath(uint32_t ueid, uint32_t sid, uint8_t SCIdS) const
{
    ServiceListId ensId(0, ueid);
    ServiceListId servId(sid, SCIdS);

    if (!servId.isValid() || !ensId.isValid())
    {
        return QString();
    }

    QString baseDir = QString("%1.%2").arg(servId.sid(), 6, 16, QChar('0')).arg(servId.scids());
    QString subDir = QString("/%1").arg(ensId.ueid(), 6, 16, QChar('0'));

    QDir dir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/" + baseDir);
    if (!dir.exists())
    {
        return QString();
    }

    QString filename = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/" + baseDir + subDir + "/128x128.";

    if (QFileInfo::exists(filename + "png"))
    {
        return filename + "png";
    }
    if (QFileInfo::exists(filename + "jpg"))
    {
        return filename + "jpg";
    }

    return QString();
}
QVariant MetadataManager::data(uint32_t ueid, uint32_t sid, uint8_t SCIdS, MetadataRole role) const
{
    return data(ServiceListId(0, ueid), ServiceListId(sid, SCIdS), role);
}

QVariant MetadataManager::data(const ServiceListId &ensId, const ServiceListId &servId, MetadataRole role) const
{
    switch (role)
    {
        case SLSLogo:
        case SmallLogo:
        case SquareLogo:
        {
            QString baseDir;
            QString subDir;
            if (servId.isValid() && ensId.isValid())
            {  // service logo
                baseDir = QString("%1.%2").arg(servId.sid(), 6, 16, QChar('0')).arg(servId.scids());
                subDir = QString("/%1").arg(ensId.ueid(), 6, 16, QChar('0'));
            }
            else if (ensId.isValid())
            {  // ensemble logo
                baseDir = QString("%1").arg(ensId.ueid(), 6, 16, QChar('0'));
            }
            else
            {  // invalid combination
                return QVariant();
            }
            int w = 32;
            int h = 32;
            if (role == SLSLogo)
            {
                w = 320;
                h = 240;
            }
            else if (role == SquareLogo)
            {
                w = 128;
                h = 128;
            }

            QDir dir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/" + baseDir);
            if (dir.exists())
            {
                QString filename =
                    QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/" + baseDir + subDir + QString("/%1x%2.").arg(w).arg(h);
                if (QFileInfo::exists(filename + "png"))
                {
                    QPixmap pixmap;
                    pixmap.load(filename + "png");
                    if (pixmap.width() <= w && pixmap.height() <= h)
                    {
                        return QVariant(pixmap);
                    }
                    return QVariant();
                }
                else if (QFileInfo::exists(filename + "jpg"))
                {
                    QPixmap pixmap;
                    pixmap.load(filename + "jpg");
                    if (pixmap.width() <= w && pixmap.height() <= h)
                    {
                        return QVariant(pixmap);
                    }
                    return QVariant();
                }
                else  // neither png nor jpg exists
                {     // fallback for service -> going through subdirs and looking for files with correct name
                    if (servId.isValid())
                    {  // iterate through subdirs and find file with correct name
                        QDirIterator it(dir.absolutePath(), QStringList() << QString("%1x%2.png").arg(w).arg(h) << QString("%1x%2.jpg").arg(w).arg(h),
                                        QDir::Files, QDirIterator::Subdirectories);
                        while (it.hasNext())
                        {
                            QString filePath = it.next();
                            QPixmap pixmap;
                            pixmap.load(filePath);
                            if (pixmap.width() <= w && pixmap.height() <= h)
                            {
                                return QVariant(pixmap);
                            }
                        }
                    }
                }
            }
            // no logo found
            // if 32x32 was requested, return generated logo from DabLogoGenerator if serviceLabel is not empty
            if (m_generateServiceLogos && role == SmallLogo && servId.isValid() && ensId.isValid())
            {
                // find short service label
                QString shortLabel;
                ServiceListConstIterator it = m_serviceList->findService(servId);
                if (m_serviceList->serviceListEnd() != it)
                {  // found
                    auto service = it.value();
                    shortLabel = service->shortLabel();
                }
                if (shortLabel.isEmpty() == false)
                {  // fallback to long label
                    const auto r = DabLogoGenerator::compute(shortLabel);
                    QPixmap pixmap = DabLogoGenerator::render(r, QSize(32, 32));
                    return QVariant(pixmap);
                }
            }
            return QVariant();
        }
        break;
        case CountryFlag:
        {
            QString countryCode;
            if (servId.isValid())
            {
                countryCode = DabTables::getCountryCodeISO3166(servId.sid());
            }
            else if (ensId.isValid())
            {
                countryCode = DabTables::getCountryCodeISO3166(ensId.ueid());
            }
            else
            {  // this should not happen
                return QVariant();
            }

            QString filename = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/flags/" + QString("%1.png").arg(countryCode);
            if (QFileInfo::exists(filename))
            {
                QPixmap pixmap;
                pixmap.load(filename);
                return QVariant(pixmap);
            }
            else
            {  // download flag
                if (!countryCode.isEmpty())
                {
                    // data() may be invoked from a non-GUI thread (e.g. QQuickPixmapReader when
                    // loading images asynchronously). QNetworkAccessManager and its replies must
                    // only be created/used from the thread that owns m_networkManager, so marshal
                    // the actual request initiation onto MetadataManager's own thread.
                    ServiceListId id = servId.isValid() ? servId : ensId;
                    QMetaObject::invokeMethod(
                        const_cast<MetadataManager *>(this),
                        [this, filename, countryCode, id]()
                        {
                            if (m_pendingFlagDownloads.contains(countryCode))
                            {
                                return;
                            }
                            m_pendingFlagDownloads.insert(countryCode);
                            QNetworkRequest request(QUrl("https://flagcdn.com/40x30/" + QString("%1.png").arg(countryCode)));
                            QNetworkReply *reply = m_networkManager->get(request);
                            connect(reply, &QNetworkReply::finished, this,
                                    [this, reply, filename, countryCode, id]()
                                    {
                                        if (reply->error() == QNetworkReply::NoError)
                                        {
                                            if (QFileInfo::exists(filename) == false)
                                            {
                                                QDir dir;
                                                dir.mkpath(QFileInfo(filename).absolutePath());
                                                QFile file(filename);
                                                if (file.open(QIODevice::WriteOnly))
                                                {
                                                    file.write(reply->readAll());
                                                    file.close();
                                                    emit dataUpdated(id, MetadataManager::CountryFlag);
                                                }
                                            }
                                        }
                                        m_pendingFlagDownloads.remove(countryCode);
                                        reply->deleteLater();
                                    });
                        },
                        Qt::QueuedConnection);
                }
            }
        }
        break;
        default:
            break;
    }

    return QVariant();
}

EPGModel *MetadataManager::epgModel(const ServiceListId &id) const
{
    return m_epgList.value(id, nullptr);
}

QStringList MetadataManager::epgDatesList() const
{
    return m_epgDates.values();
}

void MetadataManager::loadEpg(const ServiceListId &servId, const QList<uint32_t> &ueidList)
{
    if (EPGTime::getInstance()->isValid() && servId.isValid())
    {
        m_isLoadingFromCache = true;

        QDir directory(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/EPG/");
        QDate currentDate = EPGTime::getInstance()->currentDate();
        for (int day = -2; day < +7; ++day)
        {
            QDate date = currentDate.addDays(day);
            QString xmlFileName = QString("%1_%2.%3_PI.xml").arg(date.toString("yyyyMMdd")).arg(servId.sid(), 6, 16, QChar('0')).arg(servId.scids());
            if (directory.exists(xmlFileName))
            {
                QFile xmlfile(directory.absolutePath() + "/" + xmlFileName);
                qCDebug(metadataManager) << "Loading:" << xmlfile.fileName();
                if (xmlfile.open(QIODevice::ReadOnly | QIODevice::Text))
                {
                    DabSId dabSid(servId.sid());
                    QString scopeId = QString("dab:%1.%2.%3.0")
                                          .arg(dabSid.gcc(), 3, 16, QChar('0'))
                                          .arg(uint16_t(ueidList.at(0)), 4, 16, QChar('0'))
                                          .arg(dabSid.progSId(), 4, 16, QChar('0'));
                    QTextStream in(&xmlfile);
                    processXML(in.readAll(), scopeId, SPI_APP_INVALID_DECODER_ID);
                    xmlfile.close();
                }
            }
            else
            {
                if (currentDate >= QDateTime::currentDateTime().date().addDays(-5))
                {  // this is to avoid downloading PI for recordings
                    QDate date = currentDate.addDays(day);
                    emit getPI(servId, ueidList, date);
                }
            }
        }

        m_isLoadingFromCache = false;
    }
    else
    { /* do nothing */
    }
}

void MetadataManager::getSiData()
{
    for (ServiceListConstIterator sIt = m_serviceList->serviceListBegin(); sIt != m_serviceList->serviceListEnd(); ++sIt)
    {
        QList<uint32_t> ueidList;
        for (int e = 0; e < (*sIt)->numEnsembles(); ++e)
        {
            uint32_t ueid = (*sIt)->getEnsemble(e)->id().ueid();
            if (!ueidList.contains(ueid))
            {
                ueidList.append(ueid);
            }
        }
        for (const auto &ueid : ueidList)
        {
            emit getSI((*sIt)->id(), ueid);
        }
    }
}

void MetadataManager::getEpgData()
{
    for (ServiceListConstIterator sIt = m_serviceList->serviceListBegin(); sIt != m_serviceList->serviceListEnd(); ++sIt)
    {
        QList<uint32_t> ueidList;
        for (int e = 0; e < (*sIt)->numEnsembles(); ++e)
        {
            uint32_t ueid = (*sIt)->getEnsemble(e)->id().ueid();
            if (!ueidList.contains(ueid))
            {
                ueidList.append(ueid);
            }
        }
        loadEpg((*sIt)->id(), ueidList);
    }
}

void MetadataManager::onEnsembleInformation(const RadioControlEnsemble &ens)
{
    m_currentEnsemble = ServiceListId(ens.frequency, ens.ueid);
}

void MetadataManager::onAudioServiceSelection(const RadioControlServiceComponent &s)
{
    emit getSI(ServiceListId(s), m_currentEnsemble.ueid());
}

void MetadataManager::addServiceEpg(const ServiceListId &ensId, const ServiceListId &servId)
{
    emit getSI(servId, ensId.ueid());
    loadEpg(servId, QList<uint32_t>{ensId.ueid()});
}

void MetadataManager::removeServiceEpg(const ServiceListId &servId)
{
    if (m_epgList.value(servId, nullptr) != nullptr)
    {
        delete m_epgList[servId];
        m_epgList.remove(servId);
        emit epgModelChanged(servId);
    }
    else
    {
        m_epgList.remove(servId);
    }
}

void MetadataManager::clearEpg()
{
    emit epgEmpty();

    // remove all EPG models
    for (const ServiceListId id : m_epgList.keys())
    {
        removeServiceEpg(id);
    }
    m_epgDates.clear();
    emit epgDatesListChanged();
}

void MetadataManager::generateServiceLogos(bool ena)
{
    m_generateServiceLogos = ena;
    // emit dataUpdated for all services to update logos
    for (ServiceListConstIterator sIt = m_serviceList->serviceListBegin(); sIt != m_serviceList->serviceListEnd(); ++sIt)
    {
        ServiceListId servId = (*sIt)->id();
        emit dataUpdated(servId, MetadataRole::SmallLogo);
    }
}

void MetadataManager::addEpgDate(const QDate &date)
{
    if (date.isValid() && !m_epgDates.contains(date))
    {
        m_epgDates[date] = date.toString("d. M.");
        emit epgDatesListChanged();
    }
}

QDate MetadataManager::epgDate(int idx) const
{
    if ((idx < 0) || (idx >= m_epgDates.keys().size()))
    {
        return QDate();
    }
    return m_epgDates.keys().at(idx);
}

namespace
{
bool allDigits(const QString &s)
{
    if (s.isEmpty())
    {
        return false;
    }
    for (const QChar c : s)
    {
        if (!c.isDigit())
        {
            return false;
        }
    }
    return true;
}

bool allLetters(const QString &s)
{
    if (s.isEmpty())
    {
        return false;
    }
    for (const QChar c : s)
    {
        if (!c.isLetter())
        {
            return false;
        }
    }
    return true;
}

// WCAG relative luminance
double luminance(const QColor &c)
{
    auto lin = [](double v)
    {
        return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
}

double contrast(double l1, double l2)
{
    if (l1 < l2)
    {
        std::swap(l1, l2);
    }
    return (l1 + 0.05) / (l2 + 0.05);
}

double hueDistance(double a, double b)
{
    const double d = std::fabs(a - b);
    return std::min(d, 360.0 - d);
}
}  // namespace

// ---------------------------------------------------------------------------
// 1+2. Normalize, tokenize
// ---------------------------------------------------------------------------
QStringList DabLogoGenerator::tokenize(const QString &label)
{
    // Strip diacritics: decompose, drop combining marks.
    QString s = label.normalized(QString::NormalizationForm_D);
    QString plain;
    plain.reserve(s.size());
    for (const QChar c : std::as_const(s))
    {
        if (c.category() != QChar::Mark_NonSpacing)
        {
            plain.append(c);
        }
    }

    // camelCase boundary must be handled BEFORE upper-casing.
    static const QRegularExpression camel(QStringLiteral("(\\p{Ll})(\\p{Lu})"));
    plain.replace(camel, QStringLiteral("\\1 \\2"));

    plain = plain.toUpper();

    // Anything that is not a letter or digit becomes a separator.
    static const QRegularExpression nonAlnum(QStringLiteral("[^\\p{L}\\p{N}]+"));
    plain.replace(nonAlnum, QStringLiteral(" "));

    // Letter/digit boundaries: ROCK2 -> ROCK 2
    static const QRegularExpression ld(QStringLiteral("(\\p{L})(\\p{N})"));
    // ... but keep decade suffixes together: 80S, 90S stay one token.
    static const QRegularExpression dl(QStringLiteral("(\\p{N})(?!S(?!\\p{L}))(\\p{L})"));
    plain.replace(ld, QStringLiteral("\\1 \\2"));
    plain.replace(dl, QStringLiteral("\\1 \\2"));

    return plain.split(' ', Qt::SkipEmptyParts);
}

// ---------------------------------------------------------------------------
// 3. Up to maxLen characters
// ---------------------------------------------------------------------------
QString DabLogoGenerator::initials(const QString &label, int maxLen)
{
    QStringList toks = tokenize(label);

    if (toks.isEmpty())  // nothing usable at all
    {
        return label.trimmed().left(maxLen).toUpper();
    }

    // Reserve one slot for a trailing number ("Radio 4" -> "...4")
    // Numbers of up to 2 digits are kept whole (TOP40 -> T40), longer ones are cut to 1 digit.
    QString num;
    if (toks.size() > 1 && allDigits(toks.last()))
    {
        const QString n = toks.takeLast();
        num = n.size() <= 2 ? n : n.left(1);
    }

    const int free = std::max(1, maxLen - int(num.size()));
    QString txt;

    if (toks.size() == 1)
    {
        const QString &w = toks.first();
        // Short acronym (BBC, RMF) is kept whole; a longer word is cut to 2 letters.
        if (allDigits(w))  // a lone number ("Radio 100"): keep up to 3 digits
        {
            txt = w.left(std::max<int>(free, 3));
        }
        else
        {
            txt = (allLetters(w) && w.size() <= free) ? w : w.left(qMin(free, 2));
        }
    }
    else
    {
        for (int i = 0; i < toks.size() && txt.size() < free; ++i)
        {
            txt.append(toks.at(i).at(0));
        }
    }

    return (txt + num).left(maxLen);
}

// ---------------------------------------------------------------------------
// 4. Stable hash (FNV-1a, 32 bit) over the normalized tokens
// ---------------------------------------------------------------------------
quint32 DabLogoGenerator::hashLabel(const QString &label)
{
    const QByteArray key = tokenize(label).join(' ').toUtf8();
    quint32 h = 0x811C9DC5u;
    for (const char c : key)
    {
        h ^= static_cast<quint8>(c);
        h *= 0x01000193u;
    }
    return h;
}

// ---------------------------------------------------------------------------
// 4+5. Colours
// ---------------------------------------------------------------------------

DabLogoGenerator::Result DabLogoGenerator::compute(const QString &label)
{
    static const Style st;  // default S/L for the compute step
    Result r;

    // Text: the broadcaster's short label wins, it already holds the important characters.
    r.text = initials(label);

    // Colour: identity of the service = full label (stable whether or not a short label exists).
    double hue = (hashLabel(label) % 3600u) / 10.0;  // 0.0 .. 359.9

    r.hue = hue;
    r.background = QColor::fromHslF(hue / 360.0, st.saturation, st.lightness);

    // const double lb = luminance(r.background);
    // const double cw = contrast(1.0, lb);  // vs white
    // const double cd = contrast(lb, luminance(QColor(0x11, 0x11, 0x11)));
    r.foreground = QColor(Qt::white);  // (cw >= 4.5 || cw >= cd) ? QColor(Qt::white) : QColor(0x11, 0x11, 0x11);
    return r;
}

// ---------------------------------------------------------------------------
// 6. Shared text layout (used by the raster and the SVG renderer)
// ---------------------------------------------------------------------------
namespace
{
struct TextLayout
{
    bool valid = false;
    QPainterPath path;  // glyph outlines at origin (baseline at y = 0)
    QTransform t;       // moves/scales the outlines into the logo
    double scale = 1.0;
    int pixelSize = 1;
};

TextLayout layoutText(const QString &text, const QSize &size, const DabLogoStyle &st)
{
    TextLayout L;

    // 1 char -> 100 %, 2 -> 77 %, 3 -> 60 % of the maximum glyph height
    static const double factor[] = {1.0, 1.0, 0.77, 0.60};
    const int n = std::clamp<int>(text.size(), 1, 3);
    L.pixelSize = std::max(1, int(st.textHeightMax * size.height() * factor[n]));

    QFont font(st.fontFamily);
    font.setBold(true);
    font.setPixelSize(L.pixelSize);
    font.setStyleStrategy(QFont::PreferAntialias);

    L.path.addText(0, 0, font, text);
    const QRectF br = L.path.boundingRect();  // tight bounds of the outlines
    if (br.width() <= 0 || br.height() <= 0)
    {
        return L;
    }

    // Shrink (never grow) so the text fits the allowed width.
    const double maxW = st.textWidthMax * size.width();
    L.scale = br.width() > maxW ? maxW / br.width() : 1.0;

    // Centre by outline bounds, not by the font's line box.
    L.t.translate(size.width() / 2.0, size.height() / 2.0);
    L.t.scale(L.scale, L.scale);
    L.t.translate(-br.center().x(), -br.center().y());
    L.valid = true;
    return L;
}

QString num(double v)  // compact SVG number: 12.50 -> "12.5"
{
    QString s = QString::number(v, 'f', 2);
    if (s.contains('.'))
    {
        while (s.endsWith('0'))
        {
            s.chop(1);
        }
        if (s.endsWith('.'))
        {
            s.chop(1);
        }
    }
    return (s == "-0") ? QStringLiteral("0") : s;
}

QString pathToSvgData(const QPainterPath &p)
{
    QString d;
    bool open = false;
    for (int i = 0; i < p.elementCount(); ++i)
    {
        const QPainterPath::Element e = p.elementAt(i);
        switch (e.type)
        {
            case QPainterPath::MoveToElement:
                if (open)
                {
                    d += 'Z';
                }
                d += 'M' + num(e.x) + ' ' + num(e.y);
                open = true;
                break;
            case QPainterPath::LineToElement:
                d += 'L' + num(e.x) + ' ' + num(e.y);
                break;
            case QPainterPath::CurveToElement:  // followed by 2 CurveToDataElements
            {
                const QPainterPath::Element c2 = p.elementAt(i + 1);
                const QPainterPath::Element c3 = p.elementAt(i + 2);
                d += 'C' + num(e.x) + ' ' + num(e.y) + ' ' + num(c2.x) + ' ' + num(c2.y) + ' ' + num(c3.x) + ' ' + num(c3.y);
                i += 2;
                break;
            }
            default:
                break;
        }
    }
    if (open)
    {
        d += 'Z';
    }
    return d;
}
}  // namespace

// ---------------------------------------------------------------------------
// 6a. Raster
// ---------------------------------------------------------------------------
QPixmap DabLogoGenerator::render(const Result &r, const QSize &size, const Style &style)
{
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);

    QPainter p(&img);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);

    const QRectF rect(0, 0, size.width(), size.height());
    const double radius = style.cornerRadius * std::min(size.width(), size.height());

    QBrush bg(r.background);
    if (style.gradient)
    {
        QLinearGradient g(rect.topLeft(), rect.bottomLeft());
        g.setColorAt(0.0, r.background.lighter(112));
        g.setColorAt(1.0, r.background.darker(112));
        bg = QBrush(g);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(bg);
    if (radius > 0.0)
    {
        p.drawRoundedRect(rect, radius, radius);
    }
    else
    {
        p.drawRect(rect);
    }

    const TextLayout L = layoutText(r.text, size, style);
    if (L.valid)
    {
        p.setBrush(r.foreground);
        p.drawPath(L.t.map(L.path));
    }

    p.end();
    return QPixmap::fromImage(img);
}

QPixmap DabLogoGenerator::render(const QString &label, const QSize &size, const Style &style)
{
    return render(compute(label), size, style);
}
