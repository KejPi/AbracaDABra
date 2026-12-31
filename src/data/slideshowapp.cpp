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

#include "slideshowapp.h"

#include <QDir>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QStandardPaths>

#include "androidfilehelper.h"
#include "dabtables.h"
#include "epgtime.h"
#include "radiovis.h"

Q_LOGGING_CATEGORY(slideShowApp, "SlideShowApp", QtInfoMsg)

SlideShowApp::SlideShowApp(QObject *parent) : UserApplication(parent)
{
    m_decoder = nullptr;
    m_dumpEna = false;
    m_ueid = RADIO_CONTROL_UEID_INVALID;
}

SlideShowApp::SlideShowApp(RadioDNS *dns, QNetworkAccessManager *network, QObject *parent) : SlideShowApp(parent)
{
    m_radioDNS = dns;
    m_radioVisNetwork = network;
}

SlideShowApp::~SlideShowApp()
{
    if (m_radioVis && m_radioDNS)
    {
        m_radioVis->stop();
    }
    if (nullptr != m_decoder)
    {
        delete m_decoder;
    }
}

void SlideShowApp::start()
{  // does nothing is application is already running
    if (m_isRunning)
    {  // do nothign, application is running
        return;
    }
    else
    { /* not running */
    }

    // create new decoder
    m_decoder = new MOTDecoder();
    connect(m_decoder, &MOTDecoder::newMOTObject, this, &SlideShowApp::onNewMOTObject);
    connect(m_decoder, &MOTDecoder::motObjectProgress, this,
            [this](uint16_t, int completed, int total)
            {
                if (total > 0)
                {
                    emit decodingProgress(completed, total);
                }
            });

    m_isRunning = true;
    configureRadioVis();
}

void SlideShowApp::stop()
{
    if (m_radioVis)
    {
        if (m_radioDNS)
        {
            m_radioVis->stop();
        }
        delete m_radioVis;
        m_radioVis = nullptr;
    }
    m_hasVisService = false;
    m_broadcastKnown = false;
    m_broadcastAvailable = false;
    if (nullptr != m_decoder)
    {
        delete m_decoder;
        m_decoder = nullptr;
    }
    m_isRunning = false;

    m_radioVisActive = false;

    // clear cache
    m_cache.clear();

    // clear categories
    m_catSls.clear();

    // ask HMI to clear SLS
    emit resetTerminal();
}

void SlideShowApp::restart()
{
    const auto service = m_visService;
    const bool hasService = m_hasVisService;
    const bool known = m_broadcastKnown;
    const bool available = m_broadcastAvailable;
    stop();
    m_visService = service;
    m_hasVisService = hasService;
    m_broadcastKnown = known;
    m_broadcastAvailable = available;
    start();
    if (m_radioVis && m_hasVisService && m_broadcastKnown)
    {
        m_radioVis->start(m_broadcastAvailable);
    }
}

void SlideShowApp::setRadioVisSettings(bool enabled, bool force)
{
    qCInfo(slideShowApp) << "RadioVIS settings changed: enabled =" << enabled << ", force =" << force;
    const bool changed = m_radioVisEnabled != enabled || m_radioVisForce != force;
    m_radioVisEnabled = enabled;
    m_radioVisForce = force;
    if (!enabled)
    {
        if (m_radioVis)
        {
            if (m_radioDNS)
            {
                m_radioVis->stop();
            }
            delete m_radioVis;
            m_radioVis = nullptr;
        }
        m_radioVisActive = false;
        return;
    }
    if (!m_isRunning)
    {
        return;
    }
    configureRadioVis();
    if (changed && m_radioVis && m_hasVisService && m_broadcastKnown)
    {
        m_radioVis->start(m_broadcastAvailable);
    }
}

void SlideShowApp::stopRadioVis()
{
    m_hasVisService = false;
    m_broadcastKnown = false;
    m_broadcastAvailable = false;
    if (m_radioVis && m_radioDNS)
    {
        m_radioVis->stop();
    }
    m_radioVisActive = false;
}

void SlideShowApp::configureRadioVis()
{
    if (!m_isRunning || !m_radioVisEnabled)
    {
        return;
    }
    if (!m_radioDNS)
    {
        qCWarning(slideShowApp) << "RadioVIS cannot be enabled without RadioDNS";
        return;
    }
    if (!m_radioVis)
    {
        m_radioVis = new RadioVis(m_radioDNS, m_radioVisNetwork, this);
        connect(m_radioVis, &RadioVis::activeChanged, this, &SlideShowApp::setRadioVisActive);
        connect(m_radioVis, &RadioVis::slideReceived, this, &SlideShowApp::onRadioVisSlide);
    }
    m_radioVis->setEnsId(m_ueid);
    if (m_hasVisService)
    {
        m_radioVis->setService(m_visService);
    }
    m_radioVis->setSettings(m_radioVisEnabled, m_radioVisForce);
}

void SlideShowApp::setEnsId(const RadioControlEnsemble &ens)
{
    if (m_ueid != ens.ueid)
    {
        m_ueid = ens.ueid;
        m_hasVisService = false;
        m_broadcastKnown = false;
        m_broadcastAvailable = false;
    }
    if (m_radioVis && m_radioDNS)
    {
        m_radioVis->setEnsId(m_ueid);
    }
}

void SlideShowApp::setAudioServiceId(const RadioControlServiceComponent &s)
{
    m_SId = s.SId;
    setVisService(s);
}

// void SlideShowApp::selectService(const RadioControlServiceComponent &service)
// {
//     setAudioServiceId(service);
//     setVisService(service);
//     start();
// }

void SlideShowApp::setVisService(const RadioControlServiceComponent &service)
{
    if (!m_hasVisService || ServiceListId(m_visService) != ServiceListId(service))
    {
        m_broadcastKnown = false;
        m_broadcastAvailable = false;
    }
    m_visService = service;
    m_hasVisService = ServiceListId(service).isValid();
    if (m_radioVis && m_radioDNS && m_isRunning)
    {
        m_radioVis->setService(service);
    }
}

void SlideShowApp::setBroadcastAvailability(bool available)
{
    const bool changed = !m_broadcastKnown || m_broadcastAvailable != available;
    m_broadcastKnown = true;
    m_broadcastAvailable = available;
    if (changed && m_radioVis && m_radioDNS && m_isRunning && m_hasVisService)
    {
        m_radioVis->start(available);
    }
}

// void SlideShowApp::setBroadcastAvailability(bool known, bool available)
// {
//     m_broadcastKnown = known;
//     m_broadcastAvailable = available;
//     if (m_radioVis && m_radioDNS && m_isRunning && m_hasVisService)
//     {
//         m_radioVis->setBroadcastAvailability(known, available);
//     }
// }

// void SlideShowApp::setAnnouncement(DabAnnouncement, RadioControlAnnouncementState state, const RadioControlServiceComponent &service)
// {
//     if (m_isRunning && state == RadioControlAnnouncementState::OnOtherService)
//     {
//         setAudioServiceId(service);
//         setVisService(service);
//         setBroadcastAvailability(service.userAppsValid && service.userApps.contains(DabUserApplicationType::SlideShow));
//     }
//     else
//     {
//         m_hasVisService = false;
//         m_broadcastKnown = false;
//         m_broadcastAvailable = false;
//         if (m_radioVis && m_radioDNS)
//         {
//             m_radioVis->stop();
//         }
//     }
// }

// void SlideShowApp::setAnnouncementAvailability(const RadioControlServiceComponent &service)
// {
//     if (m_hasVisService && ServiceListId(m_visService) == ServiceListId(service))
//     {
//         setBroadcastAvailability(service.userAppsValid, service.userApps.contains(DabUserApplicationType::SlideShow));
//     }
// }

void SlideShowApp::setDataDumping(const Settings::UADumpSettings &settings)
{
    m_dumpEna = settings.slsEna;
    m_dumpOverwrite = settings.overwriteEna;
    m_dumpPath = settings.dataStoragePath;
    if (settings.slsPattern.startsWith('/'))
    {
        m_dumpPattern = settings.slsPattern;
    }
    else
    {
        m_dumpPattern = "/" + settings.slsPattern;
    }
}

void SlideShowApp::onUserAppData(const RadioControlUserAppData &data)
{
    if ((DabUserApplicationType::SlideShow == data.userAppType) && (m_isRunning))
    {
        // application is running and user application type matches
        // data is for this application
        // send data to decoder
        m_decoder->newDataGroup(data.data);
    }
    else
    { /* do nothing */
    }
}

void SlideShowApp::onNewMOTObject(const MOTObject &obj)
{
    if (m_radioVisActive)
    {
        return;
    }
#if (USER_APPLICATION_VERBOSE > 1)
    qCDebug(slideShowApp) << Q_FUNC_INFO << obj.getId() << obj.getContentName();
#endif
    Slide slide;

    // ETSI TS 101 756 V2.4.1 Table 17: Content type and content subtypes
    switch (obj.getContentType())
    {
        // this is not necessary
        case 2:
        {
            switch (obj.getContentSubType())
            {
                case 1:
                    slide.setFormat("JPEG");
                    qCDebug(slideShowApp) << "Image / JFIF (JPEG)";
                    break;
                case 3:
                    slide.setFormat("PNG");
                    qCDebug(slideShowApp) << "Image / PNG";
                    break;
                default:
                    slide.setFormat("Unknown");
                    qCDebug(slideShowApp) << "Image /" << obj.getContentSubType() << "not supported by Slideshow application";
                    return;
            }
            slide.setContentName(obj.getContentName());
        }
        break;
        case 5:
            switch (obj.getContentSubType())
            {
                case 0:
#if (USER_APPLICATION_VERBOSE > 0)
                    qCDebug(slideShowApp) << "MOT transport / Header update";
#endif
                    // ETSI TS 101 499 V3.1.1 [6.2.3]
                    // The MOT transport ContentSubType Header update is used to signal an update to parameters
                    // of a previously received object.
                    break;
                case 1:
                    // ETSI TS 101 499 V3.1.1 [6.2.3]
                    // The MOT transport ContentSubType Header only is used to signal an object with no associated
                    // body data. It should thus only be relevant to IP-connected devices which can acquire
                    // the image data over IP.
#if (USER_APPLICATION_VERBOSE > 0)
                    qCDebug(slideShowApp) << "MOT transport / Header only";
#endif
                    // ignoring this
                    return;
                    break;
                default:
#if (USER_APPLICATION_VERBOSE > 1)
                    qCDebug(slideShowApp) << "MOT transport /" << obj.getContentSubType() << "not supported by Slideshow application";
#endif
                    return;
            }
            break;
        default:
        {
#if (USER_APPLICATION_VERBOSE > 1)
            qCDebug(slideShowApp) << "ContentType" << obj.getContentSubType() << "not supported by Slideshow application";
#endif
            return;
        }
    }

    MOTObject::paramsIterator it = obj.paramsBegin();
    while (it != obj.paramsEnd())
    {
        switch (Parameter(it.key()))
        {
            case Parameter::ExpireTime:
                if (it.value().size() >= 4)
                {
                    if (0 == (it.value().at(0) & 0x80))
                    {  // ETSI EN 301 234 V2.1.1 [6.2.4.1]
                       // Validity flag = 0: "Now"; MJD and UTC shall be ignored and be set to 0
#if (USER_APPLICATION_VERBOSE > 1)
                        qCDebug(slideShowApp) << "ExpireTime: NOW";
#endif
                    }
                    else
                    {
                        QString paramsDataStr;
                        for (int d = 0; d < it.value().size(); ++d)
                        {
                            paramsDataStr += QString("%1 ").arg((uint8_t)it.value().at(d), 2, 16, QLatin1Char('0'));
                        }
#if (USER_APPLICATION_VERBOSE > 0)
                        qCDebug(slideShowApp) << "ExpireTime:" << paramsDataStr;
#endif
                    }
                }
                else
                {  // unexpected length
#if (USER_APPLICATION_VERBOSE > 1)
                    qCDebug(slideShowApp) << "ExpireTime: error";
#endif
                }
                break;
            case Parameter::TriggerTime:
                if (it.value().size() >= 4)
                {
                    if (0 == (it.value().at(0) & 0x80))
                    {  // ETSI EN 301 234 V2.1.1 [6.2.4.1]
                       // Validity flag = 0: "Now"; MJD and UTC shall be ignored and be set to 0
#if (USER_APPLICATION_VERBOSE > 1)
                        qCDebug(slideShowApp) << "TriggerTime: NOW";
#endif
                    }
                    else
                    {
                        QString paramsDataStr;
                        for (int d = 0; d < it.value().size(); ++d)
                        {
                            paramsDataStr += QString("%1 ").arg((uint8_t)it.value().at(d), 2, 16, QLatin1Char('0'));
                        }
#if (USER_APPLICATION_VERBOSE > 0)
                        qCDebug(slideShowApp) << "TriggerTime:" << paramsDataStr;
#endif
                    }
                }
                else
                {  // unexpected length
#if (USER_APPLICATION_VERBOSE > 1)
                    qCDebug(slideShowApp) << "TriggerTime: error";
#endif
                }
                break;
            case Parameter::CategoryID:
                // ETSI EN 301 234 V2.1.1 [6.2.1]
                // An MOT decoder evaluating an MOT parameter with fixed DataField length shall not check
                // if the MOT parameter length is equal to what the MOT decoder expects. It shall always check
                // if the length of the DataField is equal or greater than what the MOT decoder expects!
                if (it.value().size() >= 2)
                {
#if (USER_APPLICATION_VERBOSE > 1)
                    qCDebug(slideShowApp, "CategoryID: %d/%d", uint8_t(it.value().at(0)), uint8_t(it.value().at(1)));
#endif
                    slide.setCategoryID(uint8_t(it.value().at(0)));
                    slide.setSlideID(uint8_t(it.value().at(1)));
                }
                else
                {  // unexpected length
#if (USER_APPLICATION_VERBOSE > 1)
                    qCDebug(slideShowApp) << "CategoryID: error";
#endif
                }
                break;
            case Parameter::CategoryTitle:
                slide.setCategoryTitle(DabTables::convertToQString(it.value().data(), uint8_t(DabCharset::UTF8), it.value().size()));
#if (USER_APPLICATION_VERBOSE > 1)
                qCDebug(slideShowApp) << "CategoryTitle:" << slide.getCategoryTitle();
#endif
                break;
            case Parameter::ClickThroughURL:
                slide.setClickThroughURL(DabTables::convertToQString(it.value().data(), uint8_t(DabCharset::UTF8), it.value().size()));
#if (USER_APPLICATION_VERBOSE > 1)
                qCDebug(slideShowApp) << "ClickThroughURL:" << slide.getClickThroughURL();
#endif
                break;
            case Parameter::AlternativeLocationURL:
                slide.setAlternativeLocationURL(DabTables::convertToQString(it.value().data(), uint8_t(DabCharset::UTF8), it.value().size()));
#if (USER_APPLICATION_VERBOSE > 1)
                qCDebug(slideShowApp) << "AlternativeLocationURL:" << slide.getAlternativeLocationURL();
#endif
                break;
            case Parameter::Alert:
#if (USER_APPLICATION_VERBOSE > 0)
                if (it.value().size() >= 1)
                {
                    qCDebug(slideShowApp) << "Alert: %d" << uint8_t(it.value().at(0));
                }
                else
                {  // unexpected length
                    qCDebug(slideShowApp) << "Alert: error";
                }
#endif
                break;
            default:
#if (USER_APPLICATION_VERBOSE > 1)
                qCDebug(slideShowApp) << "Parameter" << it.key() << "not supported by Slideshow application";
#endif
                break;
        }

        ++it;
    }

    // required for dumping functionality
    slide.setTransportID(obj.getId());

    // we can try to load data to Slide
    if (!slide.setPixmap(obj.getBody()))
    {  // loading of data failed
        return;
    }
    else
    { /* slide body is correct */
    }

    ingestSlide(slide);
}

void SlideShowApp::setRadioVisActive(bool active)
{
    if (m_radioVisActive != active)
    {
        m_radioVisActive = active;
        // clearCategories();
    }
}

void SlideShowApp::clearCategories()
{
    for (auto it = m_catSls.cbegin(); it != m_catSls.cend(); ++it)
    {
        emit categoryUpdate(it.key(), QString());
    }
    m_cache.clear();
    m_catSls.clear();
    emit catSlsAvailable(false);
}

void SlideShowApp::onRadioVisSlide(const QByteArray &data, const QString &name, const QString &format, const QString &link, int categoryId,
                                   int slideId, const QString &categoryTitle)
{
    if (!m_isRunning || !m_radioVisActive)
    {
        return;
    }

    // qDebug() << "SlideShowApp::onRadioVisSlide" << name << format << link << categoryId << slideId << categoryTitle;

    Slide slide;
    slide.setContentName(name);
    slide.setFormat(format);
    slide.setClickThroughURL(link);
    slide.setCategoryID(categoryId);
    slide.setSlideID(slideId);
    auto category = m_catSls.constFind(categoryId);
    slide.setCategoryTitle(categoryTitle.isEmpty() && category != m_catSls.cend() ? category->getTitle() : categoryTitle);
    slide.setTransportID(0);
    if (slide.setPixmap(data))
    {
        ingestSlide(slide);
    }
}

void SlideShowApp::ingestSlide(const Slide &slide)
{
    // dump slide if requested
    if (m_dumpEna)
    {
        dumpSlide(slide);
    }

    // now we have parsed params -> check for potential request to decategorize
    if (slide.isDecategorizeRequested())
    {  // decategorize
        // An 8-bit number that uniquely identifies a Category. CategoryID shall not be 0x00,
        // except to remove a previously delivered slide from a category.

        // ETSI TS 101 499 V3.1.1 [6.2.2 ContentName]
        // This parameter is used for uniquely identifying the object for the purposes of cache management.

        // first check if item is already in cache
        QHash<QString, Slide>::const_iterator cacheIt = m_cache.constFind(slide.getContentName());
        if (m_cache.cend() != cacheIt)
        {  // item is in the cache -> decategorize and delete from cache
#if (USER_APPLICATION_VERBOSE > 1)
            qCDebug(slideShowApp) << "Item" << slide.getContentName() << "is already in cache";
#endif
            // remove old slide from category
            removeSlideFromCategory(*cacheIt);

            // delete slide from cache
            m_cache.erase(cacheIt);
        }
        else
        { /* item was is not in cache - do nothing */
        }
    }
    else
    {  // ETSI TS 101 499 V3.1.1 [6.2.2 ContentName]
        // This parameter is used for uniquely identifying the object for the purposes of cache management.

        // first check if item is already in cache
        QHash<QString, Slide>::const_iterator cacheIt = m_cache.constFind(slide.getContentName());
        if (m_cache.cend() != cacheIt)
        {  // item is already received
#if (USER_APPLICATION_VERBOSE > 1)
            qCDebug(slideShowApp) << "Item" << slide.getContentName() << "is already in cache";
#endif
            // ETSI TS 101 499 V3.1.1 [6.3 Updating parameters]
            // The CategoryID/SlideID parameter is used to change the category and/or ordering of a previously delivered slide or to decategorize the
            // slide. The slide being updated shall receive the updated CategoryID/SlideID value. Any other slide with the same CategoryID/SlideID
            // value shall be decategorized.

            // check if categoryID and slideID matchech previously received slide
            if ((cacheIt->getCategoryID() != slide.getCategoryID()) || (cacheIt->getSlideID() != slide.getSlideID()))
            {  // change of category
#if (USER_APPLICATION_VERBOSE > 1)
                qCDebug(slideShowApp) << "Changing slide category";
#endif
                // remove old slide from category
                removeSlideFromCategory(*cacheIt);

                // delete old slide from cache
                m_cache.erase(cacheIt);
            }
            else
            {  // new slide is identical - emit it for SLS
                if (m_radioVisActive)
                {
                    m_cache.insert(slide.getContentName(), slide);
                    addSlideToCategory(slide);
                }
                emit currentSlide(slide);
                return;
            }
        }
        else
        { /* item was is not in cache yet */
        }

        // adding new slide to cache
        m_cache.insert(slide.getContentName(), slide);

        // adding new slide to category
        addSlideToCategory(slide);

        // Any other slide with the same CategoryID/SlideID value shall be decategorized.
        for (auto cacheIt = m_cache.cbegin(); cacheIt != m_cache.cend(); ++cacheIt)
        {
            if ((cacheIt->getCategoryID() == slide.getCategoryID()) && (cacheIt->getSlideID() == slide.getSlideID()) &&
                cacheIt->getContentName() != slide.getContentName())
            {
#if (USER_APPLICATION_VERBOSE > 1)
                qCDebug(slideShowApp) << "Removing slide from cache" << cacheIt->getContentName();
#endif
                // delete old slide from cache
                m_cache.erase(cacheIt);
                break;
            }
        }

#if (USER_APPLICATION_VERBOSE > 1)
        qCDebug(slideShowApp) << "Cache contains" << m_cache.size() << "slides";

        //---------------------------------
        // print categories
        qCDebug(slideShowApp) << "Categories:";
        for (QHash<int, Category>::iterator catSlsIt = m_catSls.begin(); catSlsIt != m_catSls.end(); ++catSlsIt)
        {
            qCDebug(slideShowApp) << catSlsIt->getTitle() << "[" << catSlsIt.key() << "]";
            qCDebug(slideShowApp) << "Current slide index is" << catSlsIt->getCurrentIndex();
            QString slideName = catSlsIt->getCurrentSlide();
            for (int n = 0; n < catSlsIt->size(); ++n)
            {
                QHash<QString, Slide>::const_iterator cacheIt = m_cache.constFind(slideName);
                if (m_cache.cend() != cacheIt)
                {  // item is in cache
                    qCDebug(slideShowApp)
                        << QString("   Slide %1/%2: %3 [%4]").arg(n + 1).arg(catSlsIt->size()).arg(slideName).arg(cacheIt->getSlideID());
                }
                else
                {
                    qCDebug(slideShowApp) << "   Slide #" << n << slideName << "in not in cache";
                }
                slideName = catSlsIt->getNextSlide();
            }
        }
//---------------------------------
#endif  // (USER_APPLICATION_VERBOSE > 1)
    }

    // emit slide to HMI
    emit currentSlide(slide);
}

void SlideShowApp::addSlideToCategory(const Slide &slide)
{
    QHash<int, Category>::iterator catIt = m_catSls.find(slide.getCategoryID());
    if (m_catSls.end() != catIt)
    {  // category already exists
#if (USER_APPLICATION_VERBOSE > 1)
        qCDebug(slideShowApp) << "Category" << catIt->getTitle() << "exists, adding slide ID" << slide.getSlideID();
#endif
        catIt->insertSlide(slide);

        // ETSI TS 101 499 V3.1.1 [5.3.5.3 Category Title]
        // A CategoryTitle is updated by providing an object with an existing CategoryID and
        // a new value for CategoryTitle.
        if (catIt->getTitle() != slide.getCategoryTitle())
        {  // rename category
            catIt->setTitle(slide.getCategoryTitle());
        }
        else
        { /* do nothing */
        }
    }
    else
    {  // category does not exist yet
        QString catName = slide.getCategoryTitle();
        Category newCat = Category(catName);
        newCat.insertSlide(slide);
        m_catSls.insert(slide.getCategoryID(), newCat);
#if (USER_APPLICATION_VERBOSE > 1)
        qCDebug(slideShowApp) << "New category" << catName << "created";
#endif

        if (1 == m_catSls.size())
        {  // this is the first category -> signal that CatSLS is available
            emit catSlsAvailable(true);
        }
    }

    emit categoryUpdate(slide.getCategoryID(), slide.getCategoryTitle());
}

void SlideShowApp::removeSlideFromCategory(const Slide &slide)
{
    // remove slide from current category
    QHash<int, Category>::iterator catSlsIt = m_catSls.find(slide.getCategoryID());
    if (catSlsIt != m_catSls.end())
    {
        catSlsIt->removeSlide(slide.getSlideID());
        if (0 == catSlsIt->size())
        {  // category is empty -> removing category
            m_catSls.erase(catSlsIt);

            emit categoryUpdate(slide.getCategoryID(), QString());

            if (m_catSls.isEmpty())
            {  // there are no more categories -> disable catSls
                emit catSlsAvailable(false);
            }
        }
        else
        { /* there is still something in category */
        }
    }
    else
    { /* category not found */
    }
}

void SlideShowApp::dumpSlide(const Slide &slide)
{
    QString filenameWithPath = m_dumpPattern;
    filenameWithPath.replace("{ensId}", QString("%1").arg(m_ueid, 6, 16, QChar('0')));
    filenameWithPath.replace("{serviceId}", QString("%1").arg(m_SId.value(), 6, 16, QChar('0')));
    filenameWithPath.replace("{transportId}", QString().setNum(slide.getTransportID()));
    filenameWithPath.replace("{timestamp}", EPGTime::getInstance()->dabTime().toString("yyyyMMdd_hhmmss"));

    QString contentName = slide.getContentName();
    // remove problematic characters
    static const QRegularExpression regexp("[" + QRegularExpression::escape("/:*?\"<>|") + "]");
    contentName.replace(regexp, "_");
    filenameWithPath.replace("{contentName}", contentName);

    if (QFileInfo(contentName).suffix().isEmpty())
    {
        contentName.append(QString(".%1").arg(slide.getFormat().toLower()));
    }
    filenameWithPath.replace("{contentNameWithExt}", contentName);

    if (!filenameWithPath.isEmpty())
    {
        // split filename path to dirs and file
        QString filename;
        QString fileSubdir;
        int lastSlashIdx = filenameWithPath.lastIndexOf('/');
        if (lastSlashIdx >= 0)
        {
            filename = filenameWithPath.mid(lastSlashIdx + 1);
            fileSubdir = filenameWithPath.left(lastSlashIdx);
        }
        else
        {  // no path in filename ==> error
            qCWarning(slideShowApp) << "Cannot store slide:" << filenameWithPath;
            return;
        }

        // prepend UA directory
        fileSubdir = QString("%1%2").arg(UA_DIR_NAME, fileSubdir);
#if ASK_FOR_PERMISSION_IF_NEEDED
        std::function<void(const QString &)> callback = [=](const QString &slidePath)
        {
            if (slidePath.isEmpty())
            {
                qCWarning(slideShowApp) << "Error creating slide export directory:" << AndroidFileHelper::instance().lastError();
                return;
            }

            QString mime = "image/jpeg";
            if (slide.getFormat() == "PNG")
            {
                mime = "image/png";
            }

            if (AndroidFileHelper::instance().writeBinaryFile(slidePath, filename, slide.getRawData(), mime, m_dumpOverwrite))
            {
                qCInfo(slideShowApp) << "Slide saved to file:" << QString("%1/%2").arg(slidePath, filename);
            }
            else
            {
                qCWarning(slideShowApp) << "Failed to save slide to file:" << AndroidFileHelper::instance().lastError();
            }
        };
        AndroidFileHelper::instance().accessPath(m_dumpPath, fileSubdir, callback);
#else
        const QString slidePath = AndroidFileHelper::instance().getPath(m_dumpPath, fileSubdir);
        if (slidePath.isEmpty())
        {
            qCWarning(slideShowApp) << "Error creating slide export directory:" << AndroidFileHelper::instance().lastError();
            return;
        }

        QString mime = "image/jpeg";
        if (slide.getFormat() == "PNG")
        {
            mime = "image/png";
        }

        if (AndroidFileHelper::instance().writeBinaryFile(slidePath, filename, slide.getRawData(), mime, m_dumpOverwrite))
        {
            qCInfo(slideShowApp) << "Slide saved to file:" << QString("%1/%2").arg(slidePath, filename);
        }
        else
        {
            qCWarning(slideShowApp) << "Failed to save slide to file:" << AndroidFileHelper::instance().lastError();
        }
#endif
    }
}

void SlideShowApp::getCurrentCatSlide(int catId)
{
    QHash<int, SlideShowApp::Category>::const_iterator catSlsIt = m_catSls.constFind(catId);
    if (catSlsIt != m_catSls.cend())
    {  // category found
        QHash<QString, Slide>::const_iterator cacheIt = m_cache.constFind(catSlsIt->getCurrentSlide());
        if (m_cache.cend() != cacheIt)
        {  // found in cache
            emit catSlide(cacheIt.value(), catId, catSlsIt->getCurrentIndex(), catSlsIt->size());
        }
        else
        { /* not found in cache - this should not happen */
        }
    }
    else
    {  // category not found
        emit categoryUpdate(catId, QString());
    }
}

void SlideShowApp::getNextCatSlide(int catId, bool forward)
{
    QHash<int, SlideShowApp::Category>::iterator catSlsIt = m_catSls.find(catId);
    if (catSlsIt != m_catSls.end())
    {  // category found
        QHash<QString, Slide>::const_iterator cacheIt = m_cache.constFind(catSlsIt->getNextSlide(forward));
        if (m_cache.cend() != cacheIt)
        {  // found in cache
            emit catSlide(cacheIt.value(), catId, catSlsIt->getCurrentIndex(), catSlsIt->size());
        }
        else
        { /* not found in cache - this should not happen */
        }
    }
    else
    {  // category not found
        emit categoryUpdate(catId, QString());
    }
}

SlideData::SlideData()
{
    pixmap = QPixmap(0, 0);  // this creates NULL pixmap
    contentName = QString("");
    categoryTitle = QString("");
    clickThroughURL = QString("");
    alternativeLocationURL = QString("");
    format = QString("");
    transportID = 0;
    categoryID = 0;
    slideID = 0;
    numBytes = 0;
}

SlideData::SlideData(const SlideData &other)
    : pixmap(other.pixmap),
      rawData(other.rawData),
      contentName(other.contentName),
      categoryTitle(other.categoryTitle),
      clickThroughURL(other.clickThroughURL),
      alternativeLocationURL(other.alternativeLocationURL),
      format(other.format),
      transportID(other.transportID),
      categoryID(other.categoryID),
      slideID(other.slideID),
      numBytes(other.numBytes)
{}

Slide::Slide()
{
    d = new SlideData();
}

QPixmap Slide::getPixmap() const
{
    return d->pixmap;
}

bool Slide::setPixmap(const QByteArray &data)
{
    d->numBytes = data.size();
    d->rawData = data;
    return d->pixmap.loadFromData(data);
}

bool Slide::setPixmap(const QPixmap &pixmap)
{
    d->pixmap = pixmap;
    return true;
}

const QString &Slide::getContentName() const
{
    return d->contentName;
}

void Slide::setContentName(const QString &newContentName)
{
    d->contentName = newContentName;
}

const QString &Slide::getCategoryTitle() const
{
    return d->categoryTitle;
}

void Slide::setCategoryTitle(const QString &newCategoryTitle)
{
    d->categoryTitle = newCategoryTitle;
}

int Slide::getCategoryID() const
{
    return d->categoryID;
}

const QString &Slide::getClickThroughURL() const
{
    return d->clickThroughURL;
}

void Slide::setClickThroughURL(const QString &newClickThroughURL)
{
    d->clickThroughURL = newClickThroughURL;
}

const QString &Slide::getFormat() const
{
    return d->format;
}

void Slide::setFormat(const QString &newFormat)
{
    d->format = newFormat;
}

void Slide::setCategoryID(int newCategoryID)
{
    d->categoryID = newCategoryID;
}

int Slide::getSlideID() const
{
    return d->slideID;
}

void Slide::setSlideID(int newSlideID)
{
    d->slideID = newSlideID;
}

int Slide::getTransportID() const
{
    return d->transportID;
}

void Slide::setTransportID(int newTransportID)
{
    d->transportID = newTransportID;
}

const QString &Slide::getAlternativeLocationURL() const
{
    return d->alternativeLocationURL;
}

void Slide::setAlternativeLocationURL(const QString &newAlternativeLocationURL)
{
    d->alternativeLocationURL = newAlternativeLocationURL;
}

bool Slide::isDecategorizeRequested() const
{
    return ((0 == d->categoryID) && (0 == d->slideID));
}

bool Slide::operator==(const Slide &other) const
{
    return ((other.d->contentName == d->contentName) && (other.d->categoryID == d->categoryID) && (other.d->slideID == d->slideID) &&
            (other.d->categoryTitle == d->categoryTitle));
}

SlideShowApp::Category::Category(QString &categoryTitle) : m_title(categoryTitle)
{
    m_currentSlide = 0;  // this is invalid slide ID
    m_currentSlideIdx = -1;
}

const QString &SlideShowApp::Category::getTitle() const
{
    return m_title;
}

void SlideShowApp::Category::setTitle(const QString &newTitle)
{
    m_title = newTitle;
}

// function returns position of inserted slide
int SlideShowApp::Category::insertSlide(const Slide &s)
{
    SlideItem item = {s.getSlideID(), s.getContentName()};

    for (int idx = 0; idx < m_slidesList.size(); ++idx)
    {
        if (m_slidesList.at(idx).id == item.id)
        {  // replace item
            m_slidesList.replace(idx, item);
            return idx;
        }
        if (m_slidesList.at(idx).id > item.id)
        {  // insert here
            m_slidesList.insert(idx, item);
            if (m_currentSlideIdx >= idx)
            {
                m_currentSlideIdx += 1;
            }
            return idx;
        }
    }

    // if it comes here we need to append the item
    // it could be last or even very first slide
    m_slidesList.append(item);
    if (m_currentSlideIdx < 0)
    {  // set current index
        m_currentSlideIdx = 0;
    }
    return m_slidesList.size() - 1;
}

// function returns position of removed slide
int SlideShowApp::Category::removeSlide(int id)
{
    if (0 == m_slidesList.size())
    {  // no items in category -> this shoudl not happen
        return -1;
    }

    // find the slide in category
    for (int idx = 0; idx < m_slidesList.size(); ++idx)
    {
        if (m_slidesList.at(idx).id == id)
        {  // found
            m_slidesList.remove(idx);
            if (m_slidesList.isEmpty())
            {  // empty category
                m_currentSlideIdx = -1;
                return idx;
            }

            // update current index
            if (m_currentSlideIdx == idx)
            {  // removed current -> emit signal
#if (USER_APPLICATION_VERBOSE > 1)
                qCDebug(slideShowApp) << "Current slide removed";
#endif
            }
            if (m_currentSlideIdx > idx)
            {  // decrement current
                if (--m_currentSlideIdx < 0)
                {  // removed current -> setting current to last
                    m_currentSlideIdx = m_slidesList.size() - 1;
                }
            }
#if (USER_APPLICATION_VERBOSE > 1)
            qCDebug(slideShowApp) << "Current slide is" << m_currentSlideIdx;
#endif
            return idx;
        }
    }

    // not found
    return -1;
}

QString SlideShowApp::Category::getCurrentSlide() const
{
    if (!m_slidesList.isEmpty())
    {
        return m_slidesList.at(m_currentSlideIdx).contentName;
    }
    else
    { /* empty category */
    }

    return QString();
}

QString SlideShowApp::Category::getNextSlide(bool moveForward)
{
    if (m_slidesList.isEmpty())
    {
        return QString();
    }

    if (moveForward)
    {
        if (++m_currentSlideIdx >= m_slidesList.size())
        {
            m_currentSlideIdx = 0;
        }
    }
    else
    {
        if (--m_currentSlideIdx < 0)
        {
            m_currentSlideIdx = m_slidesList.size() - 1;
        }
    }

    return m_slidesList.at(m_currentSlideIdx).contentName;
}

int SlideShowApp::Category::size() const
{
    return m_slidesList.size();
}

int SlideShowApp::Category::getCurrentIndex() const
{
    return m_currentSlideIdx;
}
