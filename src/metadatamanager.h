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

#ifndef METADATAMANAGER_H
#define METADATAMANAGER_H

#include <QDomDocument>
#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPixmap>
#include <QSet>

#include "epgmodel.h"
#include "servicelist.h"

typedef QHash<QString, QString> serviceInfo_t;

class MetadataManager : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QStringList epgDatesList READ epgDatesList NOTIFY epgDatesListChanged FINAL)

public:
    enum MetadataRole
    {
        SmallLogo = Qt::UserRole,
        SLSLogo,
        SquareLogo,
        ShortName,
        MediumName,
        LongName,
        CountryFlag,
    };

    explicit MetadataManager(const ServiceList *serviceList, QObject *parent = nullptr);
    ~MetadataManager();
    void processXML(const QString &xmldocument, const QString &scopeId, uint16_t decoderId);
    void onFileReceived(const QByteArray &data, const QString &requestId);
    QVariant data(uint32_t ueid, uint32_t sid, uint8_t SCIdS, MetadataManager::MetadataRole role) const;
    QVariant data(const ServiceListId &endId, const ServiceListId &id, MetadataManager::MetadataRole role) const;
    QString squareLogoFilePath(uint32_t ueid, uint32_t sid, uint8_t SCIdS) const;

    EPGModel *epgModel(const ServiceListId &id) const;

    Q_INVOKABLE QDate epgDate(int idx) const;
    QStringList epgDatesList() const;

    void getSiData();
    void getEpgData();
    void onEnsembleInformation(const RadioControlEnsemble &ens);
    void onAudioServiceSelection(const RadioControlServiceComponent &s);

    void addServiceEpg(const ServiceListId &ensId, const ServiceListId &servId);
    void removeServiceEpg(const ServiceListId &servId);
    void clearEpg();
    void generateServiceLogos(bool ena);

signals:
    void getFile(uint16_t decoderId, const QString &url, const QString &requestId);
    void getSI(const ServiceListId &servId, const uint32_t &ueid);
    void getPI(const ServiceListId &servId, const QList<uint32_t> &ueidList, const QDate &date);
    void dataUpdated(const ServiceListId &id, MetadataManager::MetadataRole role) const;
    void epgModelChanged(const ServiceListId &id);
    void epgDatesListChanged();
    void epgAvailable();
    void epgEmpty();

private:
    const ServiceList *m_serviceList;
    bool m_isLoadingFromCache;
    bool m_cleanEpgCache;
    bool m_generateServiceLogos = true;
    QMap<QDate, QString> m_epgDates;
    QHash<QString, serviceInfo_t> m_info;
    QHash<ServiceListId, EPGModel *> m_epgList;
    ServiceListId m_currentEnsemble;
    QNetworkAccessManager *m_networkManager;
    mutable QSet<QString> m_pendingFlagDownloads;

    bool parseProgramme(const QDomElement &element, const ServiceListId &id);
    void parseDescription(const QDomElement &element, EPGModelItem *progItem);

    ServiceListId bearerToServiceId(const QString &bearerUri) const;

    void loadEpg(const ServiceListId &servId, const QList<uint32_t> &ueidList);
    void addEpgDate(const QDate &date);
};

struct DabLogoStyle
{
    double saturation = 0.60;     // HSL, 0..1
    double lightness = 0.40;      // HSL, 0..1 (keep low so white text is readable)
    double cornerRadius = 0.0;    // fraction of min(width, height); 0 = square corners
    double textWidthMax = 0.80;   // max text width as fraction of image width
    double textHeightMax = 0.60;  // max glyph height as fraction of image height
    bool gradient = true;         // subtle top->bottom lightness gradient
    QString fontFamily = "Sans Serif";
};

struct DabLogoResult
{
    QString text;  // 1..3 characters shown in the logo
    QColor background;
    QColor foreground;
    double hue = 0.0;  // 0..360, so callers can remember the used hues
};

class DabLogoGenerator
{
public:
    using Style = DabLogoStyle;
    using Result = DabLogoResult;

    // Pure logic (no painting)
    static QStringList tokenize(const QString &label);
    static QString initials(const QString &label, int maxLen = 3);
    static quint32 hashLabel(const QString &label);
    static Result compute(const QString &label);

    // Painting
    static QPixmap render(const Result &r, const QSize &size = QSize(32, 32), const Style &style = Style());
    static QPixmap render(const QString &label, const QSize &size = QSize(32, 32), const Style &style = Style());
};

#endif  // METADATAMANAGER_H
