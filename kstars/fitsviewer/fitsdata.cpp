/*
    SPDX-FileCopyrightText: 2004 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later

    Some code fragments were adapted from Peter Kirchgessner's FITS plugin
    SPDX-FileCopyrightText: Peter Kirchgessner <http://members.aol.com/pkirchg>
*/

#include "fitsdata.h"
#include "fitsbahtinovdetector.h"
#include "fitsthresholddetector.h"
#include "fitsgradientdetector.h"
#include "fitscentroiddetector.h"
#include "fitssepdetector.h"
#include "pipeline/cropoperation.h"
#include "pipeline/autostretch.h"
#include "pipeline/curveoperation.h"
#include "pipeline/saturationoperation.h"
#include "pipeline/contrastoperation.h"
#include "pipeline/denoiseoperation.h"
#include "pipeline/bgeoperation.h"
#include "pipeline/photometriccalibration.h"
#include "pipeline/photometriccatalog.h"
#include "pipeline/stackmemoryestimator.h"

#include "fpack.h"

#include "kstarsdata.h"
#include "ksutils.h"
#include "kspaths.h"
#include "Options.h"
#include "skymapcomposite.h"
#include "skycomponents/starcomponent.h"
#include "skyobjects/starobject.h"
#include "skyobjects/catalogobject.h"
#include "skycomponents/constellationboundarylines.h"
#include "auxiliary/ksnotification.h"
#include "auxiliary/robuststatistics.h"
#include "auxiliary/cdsmirrors.h"

#include <KFormat>
#include <QApplication>
#include <QImage>
#include <QtConcurrent>
#include <QImageReader>
#include <QUrl>
#include <QNetworkAccessManager>

#if !defined(KSTARS_LITE)
#include <wcshdr.h>
#include <wcsfix.h>
#endif

#if !defined(KSTARS_LITE) && defined(HAVE_LIBRAW)
#include <libraw/libraw.h>
#endif

#ifdef HAVE_XISF
#include <libxisf.h>
#endif

#include <cfloat>
#include <cmath>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <zlib.h>

#include <fits_debug.h>

#define ZOOM_DEFAULT   100.0
#define ZOOM_MIN       10
#define ZOOM_MAX       400
#define ZOOM_LOW_INCR  10
#define ZOOM_HIGH_INCR 50

QString getTemporaryPath()
{
    return QDir(KSPaths::writableLocation(QStandardPaths::TempLocation) + "/" +
                qAppName()).path();
}

const QStringList RAWFormats = { "cr2", "cr3", "crw", "nef", "raf", "dng", "arw", "orf" };

bool FITSData::readableFilename(const QString &filename)
{
    QFileInfo info(filename);
    QString extension = info.completeSuffix().toLower();
    // Handle .gz compressed files (e.g. .fits.gz, .xisf.gz)
    if (extension.endsWith(".gz"))
        extension.chop(3);
    return extension.contains("fit") || extension.contains("fz") ||
           extension.contains("xisf") ||
           QImageReader::supportedImageFormats().contains(extension.toLatin1()) ||
           RAWFormats.contains(extension);
}

FITSData::FITSData(FITSMode fitsMode): m_Mode(fitsMode)
{
    static const QRegularExpression re("[-{}]");

    qRegisterMetaType<FITSMode>("FITSMode");
    qRegisterMetaType<DC1394Params>("DC1394Params");
    qRegisterMetaType<OpenCVParams>("OpenCVParams");

    debayerParams = setupBayerParams();

    // Reserve 3 channels
    m_CumulativeFrequency.resize(3);
    m_HistogramBinWidth.resize(3);
    m_HistogramFrequency.resize(3);
    m_HistogramIntensity.resize(3);

    // Set UUID for each view
    QString uuid = QUuid::createUuid().toString();
    uuid = uuid.remove(re);
    setObjectName(uuid);
}

FITSData::FITSData(const QSharedPointer<FITSData> &other)
{
    static const QRegularExpression re("[-{}]");
    qRegisterMetaType<FITSMode>("FITSMode");
    qRegisterMetaType<DC1394Params>("DC1394Params");
    qRegisterMetaType<OpenCVParams>("OpenCVParams");

    debayerParams = setupBayerParams();

    m_TemporaryDataFile.setFileTemplate("fits_memory_XXXXXX");

    this->m_Mode = other->m_Mode;
    this->m_Statistics.channels = other->m_Statistics.channels;
    memcpy(&m_Statistics, &(other->m_Statistics), sizeof(m_Statistics));
    m_ImageBuffer = new uint8_t[m_Statistics.samples_per_channel * m_Statistics.channels * m_Statistics.bytesPerPixel];
    memcpy(m_ImageBuffer, other->m_ImageBuffer,
           m_Statistics.samples_per_channel * m_Statistics.channels * m_Statistics.bytesPerPixel);

    // Set UUID for each view
    QString uuid = QUuid::createUuid().toString();
    uuid = uuid.remove(re);
    setObjectName(uuid);
}

FITSData::~FITSData()
{
    int status = 0;

    if (m_StarFindFuture.isRunning())
        m_StarFindFuture.waitForFinished();

    clearImageBuffers();

    if (m_WCSHandle != nullptr)
    {
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_WCSHandle = nullptr;
        m_nwcs = 0;
    }

    if (starCenters.count() > 0)
        qDeleteAll(starCenters);
    starCenters.clear();

    if (m_SkyObjects.count() > 0)
        qDeleteAll(m_SkyObjects);
    m_SkyObjects.clear();

    m_CatObjects.clear();

    if (fptr != nullptr)
    {
        fits_flush_file(fptr, &status);
        fits_close_file(fptr, &status);
        fptr = nullptr;
    }
    releaseMemFileBuffer();

    // Live Stacking
    if (m_StackImageBuffer != nullptr)
    {
        delete[] m_StackImageBuffer;
        m_StackImageBuffer = nullptr;
        m_StackImageBufferSize = 0;
    }
    if (m_StackWCSHandle != nullptr)
    {
        wcsvfree(&m_Stacknwcs, &m_StackWCSHandle);
        m_StackWCSHandle = nullptr;
        m_Stacknwcs = 0;
    }
    if (m_Stackfptr != nullptr)
    {
        status = 0;
        fits_flush_file(m_Stackfptr, &status);
        status = 0;
        fits_close_file(m_Stackfptr, &status);
        m_Stackfptr = nullptr;
    }
    releaseStackMemFileBuffer();
    m_StackFITSWatcher.waitForFinished();
    m_StackWatcher.waitForFinished();
    m_StackPrepareFuture.waitForFinished();
}

// Default bayer parameters based on user set parameters
BayerParameters FITSData::setupBayerParams(const bool stack)
{
    BayerParameters params;
    params.engine = stack ? static_cast<DebayerEngine>(Options::stackDebayerEngine())
                    : static_cast<DebayerEngine>(Options::imageDebayerEngine());

    if (params.engine == DebayerEngine::OpenCV)
    {
        OpenCVParams cvParams;
        cvParams.algo    = stack ? static_cast<OpenCVAlgo>(Options::stackDebayerAlgo())
                           : static_cast<OpenCVAlgo>(Options::imageDebayerAlgo());
        cvParams.pattern = BayerPattern::RGGB;
        cvParams.offsetX = 0;
        cvParams.offsetY = 0;
        params.params = QVariant::fromValue(cvParams);
    }
    else // DC1394
    {
        DC1394Params dc1394Params;
        dc1394Params.params.method  = stack ? BayerUtils::convertDC1394Method(
                                          static_cast<DC1394DebayerMethod>(Options::stackDebayerAlgo()))
                                      : BayerUtils::convertDC1394Method(
                                          static_cast<DC1394DebayerMethod>(Options::imageDebayerAlgo()));
        dc1394Params.params.filter  = DC1394_COLOR_FILTER_RGGB;
        dc1394Params.params.offsetX = 0;
        dc1394Params.params.offsetY = 0;
        params.params = QVariant::fromValue(dc1394Params);
    }
    return params;
}

BayerParameters FITSData::setupBayerParams(const DebayerEngine engine, const QString pattern, const QVariant algorithm,
        const int offsetX, const int offsetY)
{
    BayerParameters params;
    params.engine = engine;

    if (params.engine == DebayerEngine::OpenCV)
    {
        OpenCVParams cvParams;
        if (algorithm.canConvert<OpenCVAlgo>())
            cvParams.algo = algorithm.value<OpenCVAlgo>();
        else
        {
            qCDebug(KSTARS_FITS) << QString("Invalid debayer algo in %1").arg(__FUNCTION__);
            cvParams.algo = OpenCVAlgo::Bilinear;
        }
        cvParams.pattern = BayerUtils::bayerPatternFromStr(pattern);
        cvParams.offsetX = offsetX;
        cvParams.offsetY = offsetY;
        params.params = QVariant::fromValue(cvParams);
    }
    else // DC1394
    {
        DC1394Params dc1394Params;
        if (algorithm.canConvert<dc1394bayer_method_t>())
            dc1394Params.params.method = algorithm.value<dc1394bayer_method_t>();
        else
        {
            qCDebug(KSTARS_FITS) << QString("Invalid debayer method in %1").arg(__FUNCTION__);
            dc1394Params.params.method = DC1394_BAYER_METHOD_NEAREST;
        }
        dc1394Params.params.filter  = BayerUtils::convertDC1394Filter(BayerUtils::bayerPatternFromStr(pattern));
        dc1394Params.params.offsetX = offsetX;
        dc1394Params.params.offsetY = offsetY;
        params.params = QVariant::fromValue(dc1394Params);
    }
    return params;
}

void FITSData::releaseMemFileBuffer()
{
    // m_MemFileBuffer is the authoritative pointer: after fits_create_memfile /
    // fits_open_memfile CFITSIO stores &m_MemFileBuffer internally and may
    // realloc() through it, making m_PackBuffer stale.  Always free through
    // m_MemFileBuffer and never free m_PackBuffer independently.
    if (m_MemFileBufferOwned && m_MemFileBuffer != nullptr)
        free(m_MemFileBuffer);

    m_PackBuffer = nullptr;
    m_PackBufferSize = 0;
    m_MemFileBuffer = nullptr;
    m_MemFileBufferSize = 0;
    m_MemFileBufferOwned = false;
}

void FITSData::releaseStackMemFileBuffer()
{
    if (m_StackMemFileBufferOwned && m_StackMemFileBuffer != nullptr)
        free(m_StackMemFileBuffer);

    m_StackMemFileBuffer = nullptr;
    m_StackMemFileBufferSize = 0;
    m_StackMemFileBufferOwned = false;
}

void FITSData::loadCommon(const QString &inFilename)
{
    int status = 0;
    qDeleteAll(starCenters);
    starCenters.clear();

    if (fptr != nullptr)
    {
        fits_flush_file(fptr, &status);
        fits_close_file(fptr, &status);
        fptr = nullptr;
    }

    releaseMemFileBuffer();

    m_Filename = inFilename;
}

bool FITSData::loadFromBuffer(const QByteArray &buffer)
{
    // Lock a mutex whilst the stack buffer is changed. This is stop mouse move events triggering a SEGV if the buffer
    // is changed whilst the user is acting upon the data in the UI.
    // NOTE: the mutex is unlocked when locker goes out of scope
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    std::unique_ptr<QMutexLocker<QMutex>> locker;
    if (m_Mode == FITS_LIVESTACKING)
        locker = std::make_unique<QMutexLocker<QMutex>>(&m_DataMutex);
#else
    QScopedPointer<QMutexLocker> locker;
    if (m_Mode == FITS_LIVESTACKING)
        locker.reset(new QMutexLocker(&m_DataMutex));
#endif

    loadCommon("");
    qCDebug(KSTARS_FITS) << "Reading file buffer (" << KFormat().formatByteSize(buffer.size()) << ")";
    return privateLoad(buffer);
}

QFuture<bool> FITSData::loadFromFile(const QString &inFilename)
{
    loadCommon(inFilename);
    QFileInfo info(m_Filename);
    m_Extension = info.completeSuffix().toLower();

    // Handle .gz compressed files (e.g. .fits.gz, .xisf.gz)
    if (m_Extension.endsWith(".gz"))
    {
        QString baseExt = m_Extension;
        baseExt.chop(3); // remove .gz
        QFile file(m_Filename);
        if (file.open(QIODevice::ReadOnly))
        {
            QByteArray compressed = file.readAll();
            file.close();

            // Standard gzip inflate (RFC 1952); windowBits = 15 + 16 enables gzip header support
            QByteArray decompressed;
            z_stream zs{};
            if (inflateInit2(&zs, 15 + 16) == Z_OK)
            {
                zs.next_in  = reinterpret_cast<Bytef *>(compressed.data());
                zs.avail_in = static_cast<uInt>(compressed.size());
                const int chunkSize = qMax(compressed.size() * 4, 4 * 1024 * 1024);
                decompressed.resize(chunkSize);
                uLong totalOut = 0;
                int ret;
                do
                {
                    zs.next_out  = reinterpret_cast<Bytef *>(decompressed.data() + totalOut);
                    zs.avail_out = static_cast<uInt>(decompressed.size() - static_cast<int>(totalOut));
                    ret = inflate(&zs, Z_NO_FLUSH);
                    totalOut = zs.total_out;
                    if (ret == Z_OK && zs.avail_out == 0)
                        decompressed.resize(decompressed.size() + chunkSize);
                }
                while (ret == Z_OK);
                inflateEnd(&zs);
                if (ret == Z_STREAM_END)
                    decompressed.resize(static_cast<int>(zs.total_out));
                else
                    decompressed.clear();
            }

            if (!decompressed.isEmpty())
            {
                m_Extension = baseExt;
                qCDebug(KSTARS_FITS) << "Decompressed .gz file" << m_Filename;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                return QtConcurrent::run(&FITSData::loadFromBuffer, this, decompressed);
#else
                return QtConcurrent::run(this, &FITSData::loadFromBuffer, decompressed);
#endif
            }
            else
                qCWarning(KSTARS_FITS) << "Failed to decompress .gz file" << m_Filename;
        }
    }

    qCDebug(KSTARS_FITS) << "Loading file " << m_Filename;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QtConcurrent::run(&FITSData::privateLoad, this, QByteArray());
#else
    return QtConcurrent::run(this, &FITSData::privateLoad, QByteArray());
#endif
}

#if !defined (KSTARS_LITE)
// Pick numInMem for a caller that left it unset. One sub's header is enough to go on:
// every sub in a run comes off the same camera at the same binning.
int FITSData::autoSizeStackBatch(const QString &sampleSub, int fileCount)
{
    const int files = std::max(1, fileCount);
    StackMemoryEstimator::FrameGeometry geometry;
    if (!StackMemoryEstimator::peekFrameGeometry(sampleSub, geometry))
    {
        const int fallback = std::min(5, files);
        qCDebug(KSTARS_FITS) << QString("Auto-sized stack batch: numInMem=%1 (could not read %2)").arg(fallback).arg(sampleSub);
        return fallback;
    }

    StackMemoryEstimator::EngineConfig config;
    config.method = m_LiveStackData.stackingMethod;
    config.masterDark = std::any_of(m_DarkChannelMap.cbegin(), m_DarkChannelMap.cend(), [](const QString & path)
    {
        return !path.isEmpty();
    });
    config.masterFlat = std::any_of(m_FlatChannelMap.cbegin(), m_FlatChannelMap.cend(), [](const QString & path)
    {
        return !path.isEmpty();
    });
    config.linearNormalization = m_LiveStackData.normalization == StackNormalization::LINEAR;

    // Channel stacks that haven't done their initial stack yet still have their engine
    // state to allocate; the others already hold it, so it's already out of free memory.
    int pendingStacks = 0;
    for (const auto &stack : m_Stacks)
        if (stack && !stack->getInitialStackDone())
            pendingStacks++;

    const double frameBytes = StackMemoryEstimator::frameBytes(geometry, m_LiveStackData.downscale);
    const double availBytes = KSUtils::getAvailableRAM();
    int batch = StackMemoryEstimator::fitBatch(frameBytes, config.method,
                StackMemoryEstimator::engineFrames(config) * pendingStacks, files, availBytes);

    // The first batch sets SIGMA/WINDSOR's clip bounds for every later one, so it isn't
    // shrunk below what rejection needs. The pipeline's pre-flight has already made
    // sure that much fits (see Message's postprocess_stack handler).
    if (m_CurrentStack && !m_CurrentStack->getInitialStackDone())
        batch = std::max(batch, StackMemoryEstimator::minFirstBatch(config.method, files));

    qCDebug(KSTARS_FITS) << QString("Auto-sized stack batch: numInMem=%1 (%2 MB/frame, %3 MB free, %4 file(s))")
                         .arg(batch).arg(frameBytes / 1e6, 0, 'f', 1).arg(availBytes / 1e6, 0, 'f', 0).arg(files);
    return batch;
}

bool FITSData::loadStack(const QStringList &inDir, const StackData &params)
{
    m_LiveStackData = params;
    m_LiveStackData.batchMode = m_StackBatchMode;
    m_StackNumInMemAuto = params.numInMem <= 0;
    m_StackBatchCount = m_StackFirstBatchSize = 0;
    // Number saved stacked frames after any already in the output directory: a stack that
    // is stopped and started again the same night writes to the same directory, and starting
    // at 0 again would overwrite the frames the client has already received.
    m_StackSavedFrameCount = 0;
    if (!params.outputDirectory.isEmpty())
    {
        static const QRegularExpression savedFrame(QStringLiteral("^stacked_frame_(\\d+)\\.fits$"));
        const QStringList saved = QDir(params.outputDirectory).entryList({QStringLiteral("stacked_frame_*.fits")},
                                  QDir::Files);
        for (const QString &name : saved)
        {
            const auto match = savedFrame.match(name);
            if (match.hasMatch())
                m_StackSavedFrameCount = std::max(m_StackSavedFrameCount, match.captured(1).toInt() + 1);
        }
    }
    if (!initStackChannels(inDir, params.masterDark, params.masterFlat))
        return true;

    // Setup stack objects - 1 per base channel
    m_Stacks.clear();
    QVector<StackChannel> baseChannels = getBaseChannels();

    for (StackChannel base : baseChannels)
    {
        QSharedPointer<FITSStack> stack = QSharedPointer<FITSStack>::create(this, base, m_LiveStackData);

        connect(stack.get(), &FITSStack::updateStackMon, this, &FITSData::updateStackMon);
        m_Stacks.insert(base, stack);
    }

    if (baseChannels.size() > 0)
        // Initialise m_CurrentStack to first channel
        m_CurrentStack = m_Stacks.value(baseChannels[0]);
    else
    {
        qCDebug(KSTARS_FITS) << QString("%1 no base channels - exiting").arg(__FUNCTION__);
        return false;
    }

    // Clear the work queue and subs vector
    m_StackQ.clear();
    m_StackSubs.clear();

    // Setup directory watcher on the stack directory
    m_StackDirWatcher.reset(new FITSDirWatcher(nullptr));
    connect(m_StackDirWatcher.get(), &FITSDirWatcher::newFilesDetected, this, &FITSData::newStackSubs);

    m_StackDirWatcher->setIgnoreFilesBefore(m_LiveStackData.ignoreFilesBefore);
    m_StackDirWatcher->watchDirs(getUniqueStackDirs());
    QVector<LiveStackFile> subs = m_StackDirWatcher->getCurrentFiles();
    // A batch stacks what is there now. The watcher stays (its file list is the progress
    // total) but new files are ignored.
    if (m_StackBatchMode)
        disconnect(m_StackDirWatcher.get(), &FITSDirWatcher::newFilesDetected, this, &FITSData::newStackSubs);

    // Make sure the future watchers aren't still active
    m_StackWatcher.waitForFinished();
    m_StackFITSWatcher.waitForFinished();
    m_StackPrepareFuture.waitForFinished();
    connect(&m_StackWatcher, &QFutureWatcher<bool>::finished, this, &FITSData::stackProcessDone);
    connect(&m_StackFITSWatcher, &QFutureWatcher<bool>::finished, this, &FITSData::stackFITSLoaded);

    // Choose an alignment master if we can
    m_AlignMasterChosen = m_AlignMasterProcessed = false;
    m_LiveStackMetadata = LiveStackMetadata();
    if (!m_LiveStackData.alignMaster.isEmpty())
        m_AlignMasterChosen = true;
    else
    {
        // No align master chosen so use the first sub (if we have any subs - if not choose the first one to come in)
        if (subs.size() > 0)
        {
            m_AlignMasterChosen = true;
            m_LiveStackData.alignMaster = subs[0].file;
            Q_EMIT alignMasterChosen(subs[0].file);
        }
    }
    qCDebug(KSTARS_FITS) << QString("Align master: %1").arg(m_AlignMasterChosen ? m_LiveStackData.alignMaster :
                         QStringLiteral("none chosen yet"));

    if (subs.size() > 0)
    {
        // Auto-size the in-memory working set unless the caller pinned a count
        // (numInMem <= 0 means "let KStars decide"). The engine holds `numInMem` subs
        // resident at once, each decoded to CV_32F — on a large sensor that is
        // hundreds of MB per sub. When everything fits it is every file, so the full
        // initial stack (rather than the slower incremental path) is used.
        if (m_StackNumInMemAuto)
            m_LiveStackData.numInMem = autoSizeStackBatch(subs[0].file, static_cast<int>(subs.size()));
        m_StackFirstBatchSize = std::min(m_LiveStackData.numInMem, static_cast<int>(subs.size()));
        m_StackBatchCount = 1;

        // We have some existing subs in the directory to process
        int subsToProcess = m_LiveStackData.numInMem;
        StackChannel prevChannel;
        QVector<StackChannel> channels;
        getChannelInfoforSub(subs[0].file, prevChannel, channels);
        for (int i = 0; i < subs.size(); i++)
        {
            // Process the first subsToProcess and put the rest on a Q for processing later unless the subs are for ,
            // different channels in which case don't stack them together
            StackChannel thisChannel;
            getChannelInfoforSub(subs[i].file, thisChannel, channels);

            if (thisChannel == StackChannel::NONE)
                qCDebug(KSTARS_FITS) << QString("%1 ignoring %2").arg(__FUNCTION__).arg(subs[i].file);
            else
            {
                // We can now fill in the channel info for this sub before deciding where it goes (stack or Q)
                subs[i].baseChannel = thisChannel;
                subs[i].channels = channels;
                if (i < subsToProcess && thisChannel == prevChannel)
                {
                    m_StackSubs.push_back(subs[i]);
                    if (m_CurrentStack != m_Stacks.value(thisChannel))
                        m_CurrentStack = m_Stacks.value(thisChannel);
                }
                else
                    m_StackQ.enqueue(subs[i]);
                prevChannel = thisChannel;
            }
        }
    }

    // An empty folder at start (live watching has nothing yet) has no sub to size
    // from — fall back to a conservative fixed batch rather than leaving the auto
    // sentinel (0) in place, which would make incrementalStack() dequeue nothing.
    if (m_LiveStackData.numInMem <= 0)
        m_LiveStackData.numInMem = 5;

    // The per-channel FITSStack objects were constructed before the folder was
    // inspected, so they still hold the caller's original StackData — push the
    // resolved numInMem (auto-sized above, or the fallback) into each of them so
    // FITSStack's own initial-stack trigger sees it.
    for (auto &stack : m_Stacks)
        stack->setStackData(m_LiveStackData);

    // Initialize the Stack Monitor
    Q_EMIT initStackMon(QDateTime::currentDateTime(), subs);

    if (m_StackSubs.size() == 0)
    {
        // No subs in the selected directory
        Q_EMIT stackReady();
        return true;
    }

    // Set the control variables
    for (auto &stack : m_Stacks)
    {
        // Set the stack in progress true for the current stack; false for the other stacks
        stack->setInitalStackDone(false);
        stack->setStackInProgress(m_CurrentStack == stack);
    }
    m_StackSubPos = -1;
    m_CancelRequest = m_StackFITSWatcherCancel = m_StackWatcherCancel = false;
    setStackSubSolution(0.0, 0.0, 0.0, -1, -1);
    nextStackAction();
    return true;
}

// Setup which channels we need to work on
bool FITSData::initStackChannels(const QStringList &dirs, const QVector<QString> &darks, const QVector<QString> &flats)
{
    int n = dirs.size();
    m_StackMultiC = (n != 1);
    m_StackChannelDirs.clear();
    m_DarkChannelMap.clear();
    m_FlatChannelMap.clear();
    m_DarksLoadedMap.clear();
    m_FlatsLoadedMap.clear();

    if (n == 1)
    {
        // Mono stack
        insertChannel(StackChannel::SINGLE, dirs[0]);
        m_DarkChannelMap.insert(StackChannel::SINGLE, darks.value(0, ""));
        m_FlatChannelMap.insert(StackChannel::SINGLE, flats.value(0, ""));
        m_DarksLoadedMap.insert(StackChannel::SINGLE, false);
        m_FlatsLoadedMap.insert(StackChannel::SINGLE, false);
        return true;
    }
    else if (n >= 3)
    {
        // Colour stack
        insertChannel(StackChannel::RED, dirs[0]);
        insertChannel(StackChannel::GREEN, dirs[1]);
        insertChannel(StackChannel::BLUE, dirs[2]);
        m_DarkChannelMap.insert(StackChannel::RED, darks.value(0, ""));
        m_DarkChannelMap.insert(StackChannel::GREEN, darks.value(1, ""));
        m_DarkChannelMap.insert(StackChannel::BLUE, darks.value(2, ""));
        m_FlatChannelMap.insert(StackChannel::RED, flats.value(0, ""));
        m_FlatChannelMap.insert(StackChannel::GREEN, flats.value(1, ""));
        m_FlatChannelMap.insert(StackChannel::BLUE, flats.value(2, ""));
        m_DarksLoadedMap.insert(StackChannel::RED, false);
        m_DarksLoadedMap.insert(StackChannel::GREEN, false);
        m_DarksLoadedMap.insert(StackChannel::BLUE, false);
        m_FlatsLoadedMap.insert(StackChannel::RED, false);
        m_FlatsLoadedMap.insert(StackChannel::GREEN, false);
        m_FlatsLoadedMap.insert(StackChannel::BLUE, false);

        if (n == 4)
        {
            insertChannel(StackChannel::LUM, dirs[3]);
            m_DarkChannelMap.insert(StackChannel::LUM, darks.value(3, ""));
            m_FlatChannelMap.insert(StackChannel::LUM, flats.value(3, ""));
            m_DarksLoadedMap.insert(StackChannel::LUM, false);
            m_FlatsLoadedMap.insert(StackChannel::LUM, false);
        }
        return true;
    }
    else
    {
        qCDebug(KSTARS_FITS) << QString("Unknown channels %1 in %2. Ignoring request...").arg(n).arg(__FUNCTION__);
        return false;
    }
}

void FITSData::insertChannel(const StackChannel &c, const QString dir)
{
    // Normalize to the same form QFileInfo::absolutePath() returns (absolute, no
    // trailing slash) — getChannelInfoforSub() compares a sub's containing directory
    // against this stored string with a plain ==, so any mismatch (e.g. a trailing
    // slash from a GUI-entered/browsed path, which QFileInfo::absolutePath() never
    // includes) makes every sub in that directory silently classify as
    // StackChannel::NONE and get dropped, with zero subs ever reaching the stack.
    const QString normalizedDir = QDir(dir).absolutePath();

    StackChannel base = c;
    for (int i = 0; i < m_StackChannelDirs.size(); i++)
    {
        // Check to see if the directory is a dup of another channel
        if (normalizedDir == m_StackChannelDirs[i].dir)
        {
            base = m_StackChannelDirs[i].channel;
            break;
        }
    }
    m_StackChannelDirs.push_back( { c, normalizedDir, base} );
}

QVector<StackChannel> FITSData::getBaseChannels()
{
    QVector<StackChannel> channels;
    for (const auto &c : m_StackChannelDirs)
    {
        if (c.channel == c.baseChannel)
            channels.push_back(c.channel);
    }
    return channels;
}

StackChannel FITSData::getBaseChannelForChannel(StackChannel channel)
{
    for (const auto &c : m_StackChannelDirs)
    {
        if (c.channel == channel)
            return c.baseChannel;
    }
    return StackChannel::NONE;
}

QVector<QString> FITSData::getUniqueStackDirs()
{
    QVector<QString> dirs;
    for (const auto &d : m_StackChannelDirs)
    {
        if (!dirs.contains(d.dir))
            dirs.push_back(d.dir);
    }
    return dirs;
}

void FITSData::getChannelInfoforSub(const QString &sub, StackChannel &base, QVector<StackChannel> &channels)
{
    base = StackChannel::NONE;
    channels.clear();

    // Get the directory the sub is in
    QFileInfo fi(sub);
    const QString dir = fi.absolutePath();

    // Get the channels associated with this dir
    for (const auto &d : m_StackChannelDirs)
    {
        if (dir == d.dir)
        {
            if (d.channel == d.baseChannel)
                base = d.baseChannel;
            else
                channels.push_back(d.channel);
        }
    }
    if (base == StackChannel::NONE)
        qCDebug(KSTARS_FITS) << QString("No known base channel for sub %1 in %2").arg(sub).arg(__FUNCTION__);
}

StackChannel FITSData::channelForStack(const QSharedPointer<FITSStack> &stack) const
{
    for (auto it = m_Stacks.constBegin(); it != m_Stacks.constEnd(); ++it)
    {
        if (it.value() == stack)
            return it.key();
    }
    return StackChannel::NONE;
}


// Called when user requested to cancel the in-flight stacking operation
void FITSData::cancelStack()
{
    // Guard against cancelStack() being called before loadStack() was ever called
    // (e.g. LIVESTACKER_STOP arriving before LIVESTACKER_START). Both m_StackDirWatcher
    // and m_CurrentStack are only initialized inside loadStack(), so they may be null.
    if (!m_StackDirWatcher || !m_CurrentStack)
    {
        qCDebug(KSTARS_FITS) << "cancelStack() called but stacking was never started — ignoring.";
        return;
    }

    // Stop watching the stack directory so no new files will be processed...
    disconnect(m_StackDirWatcher.get(), &FITSDirWatcher::newFilesDetected, this, &FITSData::newStackSubs);
    m_StackDirWatcher->stopWatching();

    // If there is a stack in progress then no file processing will be happening
    m_CancelRequest = m_CurrentStack->getStackInProgress();
    if (m_CancelRequest)
        qCDebug(KSTARS_FITS) << "Cancelling in-flight stacking operation...";

    if (m_StackFITSWatcher.isRunning())
    {
        m_StackFITSWatcherCancel = true;
        m_StackFITSWatcher.cancel();
        qCDebug(KSTARS_FITS) << "Cancelling stack file loading thread...";
    }

    if (m_StackWatcher.isRunning())
    {
        m_StackWatcherCancel = true;
        m_StackWatcher.cancel();
        qCDebug(KSTARS_FITS) << "Cancelling stacking threads...";
    }

    checkCancelStack();
}

// Monitor progress of the user's cancel stack request. When all phases are done
// update other objects
void FITSData::checkCancelStack()
{
    if (!m_CancelRequest && !m_StackFITSWatcherCancel && !m_StackWatcherCancel)
    {
        qCDebug(KSTARS_FITS) << "Cancel stack request completed";

        // Drain any subs in the work Q
        m_StackQ.clear();

        Q_EMIT stackReady(true);
    }
}

// Called when a new file is added to 1 of the watched stack directories
void FITSData::newStackSubs(QDateTime timestamp, const QVector<LiveStackFile> &newFiles)
{
    QVector<LiveStackFile> lsfs;
    for (int i = 0; i < newFiles.size(); i++)
    {
        LiveStackFile lsf = newFiles[i];
        getChannelInfoforSub(lsf.file, lsf.baseChannel, lsf.channels);

        if (lsf.baseChannel == StackChannel::NONE)
        {
            qCDebug(KSTARS_FITS) << QString("Live Stacker: ignoring %1 - unknown channel").arg(lsf.file);
            continue;
        }

        qCDebug(KSTARS_FITS) << QString("Live Stacker: Newfile %1 ID=%2 Base Channel=%3 Dependent Channels: %4")
                             .arg(lsf.file).arg(lsf.ID).arg(StackChannelNames.value(lsf.baseChannel))
                             .arg(vectorChannelToString(lsf.channels));
        m_StackQ.enqueue(lsf);
        lsfs.push_back(lsf);
    }

    if (lsfs.isEmpty())
        return;

    // Add the new files to the Stack Monitor
    Q_EMIT addStackMon(timestamp, lsfs);
    incrementalStack();
}

// Add 1 or more new subs to an existing stack
void FITSData::incrementalStack()
{
    // Check whether a user cancel request has been received
    if (m_CancelRequest)
    {
        m_CancelRequest = false;
        checkCancelStack();
        return;
    }

    if (m_StackQ.isEmpty())
        return; // nothing to do

    // If processing of other subs is still in progress we must wait for it to complete
    bool hasUnprocessedSubs = !m_StackSubs.empty() && m_StackSubPos < m_StackSubs.size();
    if (m_CurrentStack->getStackInProgress() || hasUnprocessedSubs)
        return;

    // Re-size each batch for what is free now rather than what was free before the
    // first sub was decoded — by now each channel stack holds its engine state.
    if (m_StackNumInMemAuto)
    {
        m_LiveStackData.numInMem = autoSizeStackBatch(m_StackQ.constFirst().file, static_cast<int>(m_StackQ.size()));
        for (auto &stack : m_Stacks)
            stack->setStackData(m_LiveStackData);
    }
    m_StackBatchCount++;

    int subsToProcess = m_LiveStackData.numInMem;
    m_StackSubs.clear();
    m_StackSubPos = -1;
    StackChannel currentChannel = channelForStack(m_CurrentStack);
    QVector<StackChannel> channels;
    for (int i = 0; i < subsToProcess; i++)
    {
        // Process upto subsToProcess subs
        StackChannel nextChannel = m_StackQ.constFirst().baseChannel;
        if(i == 0 && nextChannel != currentChannel)
        {
            m_CurrentStack = m_Stacks.value(nextChannel);
            if (!m_CurrentStack)
            {
                qCDebug(KSTARS_FITS) << QString("incrementalStack: no stack for channel %1 - discarding sub")
                                     .arg(StackChannelNames.value(nextChannel));
                m_StackQ.dequeue(); // discard the offending sub
                m_StackSubs.clear();
                return;
            }
            currentChannel = nextChannel;
        }
        else if (i > 0 && nextChannel != currentChannel)
            // Next sub is for a different channel so process what we have
            break;

        m_StackSubs.push_back(m_StackQ.dequeue());
        if (m_StackQ.isEmpty())
            break;
    }

    if (!m_CurrentStack)
    {
        qCDebug(KSTARS_FITS) << "incrementalStack: m_CurrentStack is null after building sub list - aborting";
        m_StackSubs.clear();
        return;
    }

    qCDebug(KSTARS_FITS) << QString("Processing a batch of %1 sub(s)").arg(m_StackSubs.size());
    m_CurrentStack->setStackInProgress(true);
    Q_EMIT stackInProgress();
    nextStackAction();
}

QFuture<bool> FITSData::loadStackBuffer()
{
    m_Extension = "fits";
    QByteArray &buffer = *m_StackedBuffer;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QtConcurrent::run(&FITSData::loadFromBuffer, this, buffer);
#else
    return QtConcurrent::run(this, &FITSData::loadFromBuffer, buffer);
#endif
}

// Pull together stack results and convert from cv::Mat to FITS
bool FITSData::prepareStackBuffer()
{
    try
    {
        // What kind of stack is this?
        bool hasSingle = std::any_of(m_StackChannelDirs.begin(), m_StackChannelDirs.end(), [](const StackChannelDir & scd)
        {
            return scd.channel == StackChannel::SINGLE;
        });
        bool hasRGB = std::any_of(m_StackChannelDirs.begin(), m_StackChannelDirs.end(), [](const StackChannelDir & scd)
        {
            return scd.channel == StackChannel::RED;
        }) &&
        std::any_of(m_StackChannelDirs.begin(), m_StackChannelDirs.end(), [](const StackChannelDir & scd)
        {
            return scd.channel == StackChannel::GREEN;
        }) &&
        std::any_of(m_StackChannelDirs.begin(), m_StackChannelDirs.end(), [](const StackChannelDir & scd)
        {
            return scd.channel == StackChannel::BLUE;
        });
        bool hasLum = std::any_of(m_StackChannelDirs.begin(), m_StackChannelDirs.end(), [](const StackChannelDir & scd)
        {
            return scd.channel == StackChannel::LUM;
        });

        cv::Mat finalImage;

        if (hasSingle)
        {
            // Single channel
            auto singleStack = m_Stacks.value(StackChannel::SINGLE);
            if (singleStack.isNull())
                return false;

            finalImage = singleStack->getStackImage();
        }
        else if (hasRGB)
        {
            StackChannel red = getBaseChannelForChannel(StackChannel::RED);
            StackChannel green = getBaseChannelForChannel(StackChannel::GREEN);
            StackChannel blue = getBaseChannelForChannel(StackChannel::BLUE);

            // RGB - if we have all stacks
            cv::Mat r = m_Stacks.value(red)->getStackImage();
            cv::Mat g = m_Stacks.value(green)->getStackImage();
            cv::Mat b = m_Stacks.value(blue)->getStackImage();

            if (r.empty() && g.empty() && b.empty())
                // No data so nothing to do
                return false;

            if (r.empty() || g.empty() || b.empty())
            {
                // 1 or more channels are empty - fill the empty channel so we can show an image
                const cv::Mat *ref = nullptr;
                if (!r.empty()) ref = &r;
                else if (!g.empty()) ref = &g;
                else if (!b.empty()) ref = &b;

                if (r.empty()) ref->copyTo(r);
                if (g.empty()) ref->copyTo(g);
                if (b.empty()) ref->copyTo(b);
            }

            // Validate dimensions
            if (r.size() != g.size() || g.size() != b.size())
            {
                qCDebug(KSTARS_FITS) << QString("Channel size mismatch in %1").arg(__FUNCTION__);
                return false;
            }

            // Do Linear Fit on the channels
            linearFit(r, g, b);

            // If we have a lum then process it next
            if (hasLum)
            {
                StackChannel lum = getBaseChannelForChannel(StackChannel::LUM);
                cv::Mat l = m_Stacks.value(lum)->getStackImage();
                if (l.empty())
                    hasLum = false;
                else
                    finalImage = combineLRGB(l, r, g, b);
            }
            if (!hasLum)
            {
                std::vector<cv::Mat> channels = { r, g, b };
                cv::merge(channels, finalImage);
            }
        }
        else
        {
            qCDebug(KSTARS_FITS) << QString("No valid stacks found in %1").arg(__FUNCTION__);
            return false;
        }

        // Convert to FITS
        if (finalImage.empty())
        {
            qCDebug(KSTARS_FITS) << QString("Empty final image in %1").arg(__FUNCTION__);
            return false;
        }

        m_StackSNR = m_LiveStackData.calcSNR ? calcStackSNR(finalImage) : 0.0;
        m_StackedImageMat = finalImage;
        m_Statistics.width = static_cast<uint16_t>(finalImage.cols);
        m_Statistics.height = static_cast<uint16_t>(finalImage.rows);
        m_Statistics.channels = finalImage.channels();

        // Populate m_WCSHandle from the stack's own solved WCS (if plate-solved) so
        // convertMatToFITS() below writes real WCS keywords into the saved buffer, and
        // so a caller with two independently-stacked sessions (e.g. postprocess_blend_
        // channels combining separate per-filter stacks) can register one against the
        // other via getWCSHandle() instead of assuming they already share a pixel grid.
        if (hasSingle)
            stackSetupWCS();

        if (!convertMatToFITS(finalImage))
        {
            qCDebug(KSTARS_FITS) << QString("No valid stacks found in %1").arg(__FUNCTION__);
            return false;
        }
        return true;
    }
    catch (const cv::Exception &ex)
    {
        qCDebug(KSTARS_FITS) << QString("OpenCV exception %1 in %2").arg(ex.what()).arg(__FUNCTION__);
        return false;
    }
}

// Perform a Linear Fit on the channels
void FITSData::linearFit(cv::Mat &r, cv::Mat &g, cv::Mat &b)
{
    try
    {
        cv::Scalar meanR, stdR, meanG, stdG, meanB, stdB;
        cv::meanStdDev(r, meanR, stdR);
        cv::meanStdDev(g, meanG, stdG);
        cv::meanStdDev(b, meanB, stdB);

        float sR = stdR[0];
        float sG = stdG[0];
        float sB = stdB[0];

        // Avoid tiny/zero stddev
        sR = std::max(sR, 1e-6f);
        sG = std::max(sG, 1e-6f);
        sB = std::max(sB, 1e-6f);

        // Choose reference channel
        float stds[3] = { sR, sG, sB };
        int refIndex = 0;
        if (stds[1] > stds[refIndex]) refIndex = 1;
        if (stds[2] > stds[refIndex]) refIndex = 2;

        cv::Mat *ref = (refIndex == 0 ? &r : (refIndex == 1 ? &g : &b));

        // Flatten reference for dot products
        cv::Mat refF = ref->reshape(1, 1);

        // Linear regression scale lambda
        auto applyLF_LS = [&](cv::Mat & src)
        {
            if (&src == ref)
                return;

            cv::Mat srcF = src.reshape(1, 1);

            double num = srcF.dot(refF); // Σ(src * ref)
            double den = srcF.dot(srcF); // Σ(src * src)

            double scale = (den > 0) ? num / den : 1.0;

            // Apply scale only (no intercept)
            src *= scale;

            // Clip negatives
            cv::threshold(src, src, 0.0f, 0.0f, cv::THRESH_TOZERO);
        };

        // Apply correct least-squares fit
        applyLF_LS(r);
        applyLF_LS(g);
        applyLF_LS(b);

        // Debug: recompute post-fit stats
        cv::Scalar meanR2, stdR2, meanG2, stdG2, meanB2, stdB2;
        cv::meanStdDev(r, meanR2, stdR2);
        cv::meanStdDev(g, meanG2, stdG2);
        cv::meanStdDev(b, meanB2, stdB2);

        qCDebug(KSTARS_FITS) << QString("LinearFit reference channel: %1")
                             .arg(refIndex == 0 ? "R" : (refIndex == 1 ? "G" : "B"));

        qCDebug(KSTARS_FITS) << QString("LinearFit: Red mean (std) %1 (%2) -> %3 (%4)")
                             .arg(meanR[0]).arg(stdR[0]).arg(meanR2[0]).arg(stdR2[0]);

        qCDebug(KSTARS_FITS) << QString("LinearFit: Green mean (std) %1 (%2) -> %3 (%4)")
                             .arg(meanG[0]).arg(stdG[0]).arg(meanG2[0]).arg(stdG2[0]);

        qCDebug(KSTARS_FITS) << QString("LinearFit: Blue mean (std) %1 (%2) -> %3 (%4)")
                             .arg(meanB[0]).arg(stdB[0]).arg(meanB2[0]).arg(stdB2[0]);
    }
    catch (const cv::Exception &ex)
    {
        qCDebug(KSTARS_FITS) << QString("openCV exception %1 called from %2").arg(ex.what()).arg(__FUNCTION__);
    }
}

// Combine L, R, G, B channels into a single image
cv::Mat FITSData::combineLRGB(const cv::Mat &lum, cv::Mat &r, cv::Mat &g, cv::Mat &b)
{
    try
    {
        // Compute RGB luminance using Standard Rec. 709 defining how RGB values are mapped to luminance (brightness)
        cv::Mat rgbLum = 0.2126 * r + 0.7152 * g + 0.0722 * b;

        // Avoid division by zero
        cv::Mat denom = rgbLum + 1e-6;

        // Replace RGB’s luminance with real L
        cv::Mat scale = lum / denom;

        // Apply scaling factor to each channel
        cv::multiply(r, scale, r);
        cv::multiply(g, scale, g);
        cv::multiply(b, scale, b);

        // Merge into final image
        std::vector<cv::Mat> channels = { r, g, b };
        cv::Mat lrgb;
        cv::merge(channels, lrgb);
        return lrgb;
    }
    catch (const cv::Exception &ex)
    {
        qCDebug(KSTARS_FITS) << QString("openCV exception %1 called from %2").arg(ex.what()).arg(__FUNCTION__);
        return cv::Mat();
    }
}

bool FITSData::convertMatToFITS(const cv::Mat &inImage)
{
    try
    {
        if (inImage.empty())
            return false;

        int width = inImage.cols;
        int height = inImage.rows;
        int channels = inImage.channels();

        fitsfile *fptr = nullptr;
        int status = 0;
        long fpixel = 1, nelements;
        long naxis = (channels == 1) ? 2 : 3;
        long naxes[3] = { width, height, channels };
        void *fits_buffer = nullptr;
        size_t fits_buffer_size = 0;
        char error_status[512] = { 0 };

        if (fits_create_memfile(&fptr, &fits_buffer, &fits_buffer_size, 4096, realloc, &status))
        {
            fits_get_errstatus(status, error_status);
            qCDebug(KSTARS_FITS()) << "fits_create_memfile failed " << error_status;
            return false;
        }

        if (fits_create_img(fptr, FLOAT_IMG, naxis, naxes, &status))
        {
            fits_get_errstatus(status, error_status);
            qCDebug(KSTARS_FITS) << "fits_create_img failed " << error_status;
            status = 0;
            fits_close_file(fptr, &status);
            free(fits_buffer);
            return false;
        }

        // Write FITS keywords
        QString target  = m_LiveStackMetadata.targetName;
        QString method  = StackingMethodNames.value(m_LiveStackData.stackingMethod);
        int numStacked  = m_LiveStackMetadata.subCount;
        double expTime  = m_LiveStackMetadata.exposureTime;
        double exposure = m_LiveStackMetadata.totalIntegration;

        fits_write_key(fptr, TSTRING, "OBJECT", (void *)target.toLatin1().constData(), (char *)"Target name", &status);
        fits_write_key(fptr, TSTRING, "IMAGETYP", (void *)"STACKED", (char *)"Image type: LIGHT, DARK, etc.", &status);
        fits_write_key(fptr, TSTRING, "STACKTYP", (void *)method.toLatin1().constData(),
                       (char *)"Stacking method", &status);
        fits_write_key(fptr, TINT,    "STACKCNT", &numStacked, (char *)"Number of stacked frames", &status);
        fits_write_key(fptr, TDOUBLE, "EXPTIME",  &expTime, (char *)"Individual sub-exposure (s)", &status);
        fits_write_key(fptr, TDOUBLE, "EXPOSURE", &exposure, (char *)"Total integration time (s)", &status);

        // Without this, the saved buffer has no WCS at all — stackSetupWCS() (called
        // per-sub during a plate-solved live-stack session) already builds m_WCSHandle
        // for in-memory/display use, but nothing previously carried it into the actual
        // saved file, so a fresh load of that file (e.g. a batch post-processing job
        // reading it back later) would find no WCS to work with — crop's WCS adjustment
        // and any future photometric-calibration catalog cross-match both need this.
        if (m_WCSHandle != nullptr)
        {
            fits_write_key(fptr, TDOUBLE, "EQUINOX", &m_WCSHandle->equinox, (char *)"Equinox", &status);
            fits_write_key(fptr, TSTRING, "RADECSYS", (void *)m_WCSHandle->radesys, (char *)"Coordinate system", &status);
            fits_write_key(fptr, TSTRING, "CTYPE1", (void *)m_WCSHandle->ctype[0], (char *)"WCS type of the X axis", &status);
            fits_write_key(fptr, TSTRING, "CTYPE2", (void *)m_WCSHandle->ctype[1], (char *)"WCS type of the Y axis", &status);
            fits_write_key(fptr, TDOUBLE, "CRVAL1", &m_WCSHandle->crval[0], (char *)"WCS reference X coordinate", &status);
            fits_write_key(fptr, TDOUBLE, "CRVAL2", &m_WCSHandle->crval[1], (char *)"WCS reference Y coordinate", &status);
            fits_write_key(fptr, TDOUBLE, "CRPIX1", &m_WCSHandle->crpix[0], (char *)"WCS reference X pixel", &status);
            fits_write_key(fptr, TDOUBLE, "CRPIX2", &m_WCSHandle->crpix[1], (char *)"WCS reference Y pixel", &status);
            // Persist the scale/rotation as a CD matrix rather than CDELTia+CROTAi. m_WCSHandle
            // is a wcsset()-normalized copy of the align master's WCS, so its CDELTia is unity
            // and its CROTAi zero with the real transformation held in PCi_ja — writing those
            // members verbatim saved a 1 deg/px, unrotated WCS, and reloading such a file (as
            // postprocess_load_master and postprocess_blend_channels do) found no usable
            // solution at all. wcsEffectiveCD() collapses both conventions into the one form
            // that always carries it.
            double cd[4];
            if (wcsEffectiveCD(m_WCSHandle, cd))
            {
                fits_write_key(fptr, TDOUBLE, "CD1_1", &cd[0], (char *)"WCS transformation matrix", &status);
                fits_write_key(fptr, TDOUBLE, "CD1_2", &cd[1], (char *)"WCS transformation matrix", &status);
                fits_write_key(fptr, TDOUBLE, "CD2_1", &cd[2], (char *)"WCS transformation matrix", &status);
                fits_write_key(fptr, TDOUBLE, "CD2_2", &cd[3], (char *)"WCS transformation matrix", &status);
            }
        }

        if (channels == 3)
        {
            fits_write_key(fptr, TSTRING, "COLORSPC", (void *)"RGB", (char *)"Color space of stacked image", &status);

            std::vector<cv::Mat> split(3);
            cv::split(inImage, split);
            int total = width * height;

            std::vector<float> planar(total * 3);
            for (int c = 0; c < 3; c++)
                memcpy(planar.data() + c * total, split[c].ptr<float>(), total * sizeof(float));

            fits_write_img(fptr, TFLOAT, fpixel, total * 3, planar.data(), &status);
        }
        else
        {
            cv::Mat cont = inImage.isContinuous() ? inImage : inImage.clone();
            nelements = width * height * channels;
            fits_write_img(fptr, TFLOAT, fpixel, nelements, cont.data, &status);
        }

        fits_flush_file(fptr, &status);
        fits_close_file(fptr, &status);

        m_StackedBuffer.reset(new QByteArray(reinterpret_cast<char *>(fits_buffer), fits_buffer_size));
        free(fits_buffer);
        return true;
    }
    catch (const cv::Exception &ex)
    {
        qCDebug(KSTARS_FITS) << QString("openCV exception %1 called from %2").arg(ex.what()).arg(__FUNCTION__);
        return false;
    }
}

// Calculate the SNR of the passed in image.
double FITSData::calcStackSNR(const cv::Mat &inImage)
{
    try
    {
        if (inImage.empty())
            return 0.0;

        // Downscale for speed reasons - this will run 64x faster than full frame
        cv::Mat image;
        cv::resize(inImage, image, cv::Size(), 0.125, 0.125, cv::INTER_AREA);

        std::vector<cv::Mat> channels;
        if (image.channels() == 3)
            cv::split(image, channels);
        else
            channels.push_back(image);

        // Define central ROI for signal region
        cv::Rect roi(image.cols / 4, image.rows / 4, image.cols / 2, image.rows / 2);

        double snrSum = 0.0;
        int validChannels = 0;

        for (auto &c : channels)
        {
            if (c.empty())
                continue;

            // Signal region
            cv::Mat signalROI = c(roi);
            cv::Scalar meanSignal, stdSignal;
            cv::meanStdDev(signalROI, meanSignal, stdSignal);

            // Sigma-clipped background
            cv::Mat flat = c.reshape(1, 1);
            cv::Mat sorted;
            cv::sort(flat, sorted, cv::SORT_ASCENDING);

            const int n = sorted.cols;
            float median = sorted.at<float>(0, n / 2);

            // Compute MAD
            cv::Mat diff;
            cv::absdiff(sorted, median, diff);
            cv::sort(diff, diff, cv::SORT_ASCENDING);
            float mad = diff.at<float>(0, n / 2);
            float sigma = 1.4826f * mad;

            // Create mask for ±3σ region and compute stats directly
            cv::Mat mask;
            cv::inRange(c, median - 3 * sigma, median + 3 * sigma, mask);

            cv::Scalar meanBG, stdBG;
            cv::meanStdDev(c, meanBG, stdBG, mask);

            // SNR
            double snr = (meanSignal[0] - meanBG[0]) / (stdBG[0] + 1e-6);
            if (snr > 0)
            {
                snrSum += snr;
                validChannels++;
            }
        }

        return validChannels > 0 ? snrSum / validChannels : 0.0;
    }
    catch (const cv::Exception &ex)
    {
        qCDebug(KSTARS_FITS) << QString("OpenCV exception %1 in %2").arg(ex.what()).arg(__FUNCTION__);
        return 0.0;
    }
}

bool FITSData::detectStarTrailing(const cv::Mat &image, double &medianElongation, int &numSources)
{
    medianElongation = -1.0;
    numSources = 0;
    if (image.empty())
        return false;

    try
    {
        // Collapse to a single bright-source plane. Average across channels rather
        // than per-pixel max — max mixes each channel's own demosaic-interpolation
        // shape at every pixel, which can distort a source's true outline; a plain
        // average tracks the real (debayered) star/trail shape more faithfully.
        cv::Mat gray;
        if (image.channels() > 1)
        {
            std::vector<cv::Mat> channels;
            cv::split(image, channels);
            gray = channels[0].clone();
            for (size_t i = 1; i < channels.size(); i++)
                gray += channels[i];
            gray /= static_cast<double>(channels.size());
        }
        else
            gray = image;

        // Threshold well above the noise floor to isolate stars/trails from sky
        // background and faint nebulosity. mean+5*stddev is coarse but fast (a single
        // pass) - this is a quality gate, not photometry.
        cv::Scalar meanVal, stddevVal;
        cv::meanStdDev(gray, meanVal, stddevVal);
        const double threshold = meanVal[0] + 5.0 * stddevVal[0];
        if (stddevVal[0] <= 0.0)
            return false;

        cv::Mat mask;
        cv::threshold(gray, mask, threshold, 255, cv::THRESH_BINARY);
        mask.convertTo(mask, CV_8U);

        // Bridge small gaps within a single trail so it forms one contour instead of
        // fragmenting into several, which would otherwise underestimate its elongation.
        cv::dilate(mask, mask, cv::Mat(), cv::Point(-1, -1), 1);

        std::vector<std::vector<cv::Point>> contours;
        cv::findContours(mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);

        std::vector<double> elongations;
        for (const auto &contour : contours)
        {
            // fitEllipse needs >= 5 points; skip single/few-pixel hot-pixel-sized
            // blobs. No upper bound here: a genuine tracking-failure trail produces
            // a long, high-perimeter contour, which is exactly what this function
            // needs to see to measure its elongation. A large but round contour
            // (saturated core, bright nebula knot) still measures near-zero
            // elongation and can't skew the median upward, so it's harmless to
            // include rather than discard.
            if (contour.size() < 5)
                continue;
            const cv::RotatedRect ellipse = cv::fitEllipse(contour);
            const double major = std::max(ellipse.size.width, ellipse.size.height);
            const double minor = std::min(ellipse.size.width, ellipse.size.height);
            if (major <= 0.0)
                continue;
            elongations.push_back(1.0 - (minor / major));
        }

        numSources = static_cast<int>(elongations.size());
        // Require a handful of sources before trusting the median - a sparse field
        // (e.g. near the galactic pole, or a small ROI) shouldn't produce a false
        // reject/accept off one or two ellipse fits.
        if (numSources < 5)
            return false;

        std::nth_element(elongations.begin(), elongations.begin() + elongations.size() / 2, elongations.end());
        medianElongation = elongations[elongations.size() / 2];
        return true;
    }
    catch (const cv::Exception &ex)
    {
        qCDebug(KSTARS_FITS) << QString("OpenCV exception %1 in %2").arg(ex.what()).arg(__FUNCTION__);
        return false;
    }
}

// User signalled to redo post processing options with the passed in parameters
void FITSData::redoPostProcessStack(const StackPPData &ppParams, const FITSStack::PostProcessProgressCallback &onProgress,
                                    const FITSStack::PostProcessCancelCallback &isCancelled)
{
    // Update the new parameters
    m_LiveStackData.postProcessing = ppParams;

    // Stacks whose linear stack was released (an evicted, since reloaded session) have
    // nothing to recompute from either — post-process the current image, as for an
    // adopted one.
    const bool haveLinearStack = std::any_of(m_Stacks.cbegin(), m_Stacks.cend(), [](const QSharedPointer<FITSStack> &stack)
    {
        return stack && stack->hasLinearStack();
    });
    if (!haveLinearStack)
    {
        // No per-channel FITSStack sessions to redo — true for any "adopted" image
        // (postprocess_blend_channels' output, or anything else built via
        // setStackedImage() rather than a real directory stack). This used to just
        // return here with zero indication anything was skipped: every
        // postprocess_redo_postprocess call against a blended session silently did
        // nothing at all, regardless of the parameters passed, while still
        // acknowledging the command normally — confirmed via a real HOO composite
        // where changing gradientAmt from 0.0 to 0.9 produced byte-identical output.
        // Run postProcessImage() directly against the current image instead.
        if (m_StackedImageMat.empty())
        {
            Q_EMIT stackFailed("No stacked image to post-process — start or blend a session first");
            return;
        }

        auto future = QtConcurrent::run([this, ppParams, onProgress, isCancelled]() -> bool
        {
            StackData params;
            params.postProcessing = ppParams;
            FITSStack throwaway(this, StackChannel::SINGLE, params);
            cv::Mat result = throwaway.postProcessImage(m_StackedImageMat, onProgress, isCancelled);
            if (result.empty())
                return false;
            m_StackedImageMat = result;
            return convertMatToFITS(m_StackedImageMat);
        });

        m_StackRedosInFlight++;
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher, isCancelled]()
        {
            watcher->deleteLater();
            m_StackRedosInFlight--;
            if (isCancelled && isCancelled())
                Q_EMIT stackReady(true);
            else if (watcher->future().result())
                Q_EMIT stackReady();
            else
                Q_EMIT stackFailed("Post-processing failed to produce a usable image");
        });
        watcher->setFuture(future);
        return;
    }

    // Collect futures for each stack reprocess
    QVector<QFuture<void>> futures;
    for (auto &stack : m_Stacks)
    {
        if (stack)
        {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            futures << QtConcurrent::run(&FITSStack::redoPostProcessStack, stack.get(), ppParams, onProgress, isCancelled);
#else
            futures << QtConcurrent::run(stack.get(), &FITSStack::redoPostProcessStack, ppParams, onProgress, isCancelled);
#endif
        }
    }

    // Create a combined future that waits for all others to complete
    m_StackRedosInFlight++;
    QFuture<void> combined = QtConcurrent::run([futures]() mutable
    {
        for (auto &f : futures)
            f.waitForFinished();
    });

    // Watch the combined future and process the final image when all stacks complete.
    // A stop request (isCancelled() true by the time every channel's redo has finished
    // reacting to it) skips the combine/buffer-prep step entirely — each channel's own
    // postProcessImage() already left m_StackedImageFinal as it was pre-redo (see
    // FITSStack::redoPostProcessStack()), so there's nothing new to merge, and
    // reporting "ready" here would be misleading.
    auto *watcher = new QFutureWatcher<void>(this);
    connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher, isCancelled]()
    {
        watcher->deleteLater();
        m_StackRedosInFlight--;
        if (isCancelled && isCancelled())
            Q_EMIT stackReady(true);
        else
            prepareStackBufferAsync();
    });
    watcher->setFuture(combined);
}

bool FITSData::cropStack(const QRect &roi, QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to crop — stack it first");
        return false;
    }

    snapshotForUndo();
    if (!CropOperation::apply(m_StackedImageMat, roi, m_WCSHandle, error))
        return false;

    m_StackStatistics.stats.width = m_StackedImageMat.cols;
    m_StackStatistics.stats.height = m_StackedImageMat.rows;
    // Also keep the general Statistic struct in sync
    m_Statistics.width = static_cast<uint16_t>(m_StackedImageMat.cols);
    m_Statistics.height = static_cast<uint16_t>(m_StackedImageMat.rows);

    if (m_WCSHandle != nullptr)
    {
        // Keep the header records consistent with the adjusted WCS, same as
        // stackSetupWCS() does after building it in the first place.
        updateRecordValue("CRPIX1", m_WCSHandle->crpix[0], "CRPIX1");
        updateRecordValue("CRPIX2", m_WCSHandle->crpix[1], "CRPIX2");
    }

    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the cropped image");
        return false;
    }

    return true;
}

bool FITSData::applyAutoStretch(double targetBackground, double shadowsClipping, QString &error, bool linked,
                                bool neutralizeBackground)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to stretch — stack it first");
        return false;
    }
    snapshotForUndo();
    if (!AutoStretch::apply(m_StackedImageMat, error, targetBackground, shadowsClipping, linked, neutralizeBackground))
        return false;
    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the stretched image");
        return false;
    }
    return true;
}

bool FITSData::applyCurve(const QVector<QPointF> &controlPoints, QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to apply a curve to — stack it first");
        return false;
    }
    snapshotForUndo();
    if (!CurveOperation::apply(m_StackedImageMat, controlPoints, error))
        return false;
    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the curved image");
        return false;
    }
    return true;
}

bool FITSData::applyCurvePerChannel(const QVector<QVector<QPointF>> &channelPoints, QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to apply curves to — stack it first");
        return false;
    }
    snapshotForUndo();
    if (!CurveOperation::applyPerChannel(m_StackedImageMat, channelPoints, error))
        return false;
    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the curved image");
        return false;
    }
    return true;
}

bool FITSData::applyStretch(const StretchRequest &params, float &appliedInputMin, float &appliedInputMax,
                            QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to stretch — stack it first");
        return false;
    }

    const bool haveSharedCurve = !params.points.isEmpty();
    const bool haveChannelCurves = !params.channelPoints.isEmpty();
    if (haveSharedCurve && haveChannelCurves)
    {
        error = QStringLiteral("applyStretch takes either a shared curve or per-channel curves, not both");
        return false;
    }
    const bool haveCurve = haveSharedCurve || haveChannelCurves;

    // Resolve the curve's input range *before* mutating anything, so an unusable request
    // fails with the image untouched rather than half-processed. See StretchRequest for
    // the resolution order; deriving from the image is only meaningful (and only needed)
    // when the autostretch above isn't about to normalize it.
    float inputMin = params.inputMin;
    float inputMax = params.inputMax;
    if (!params.haveInputRange)
    {
        if (params.autoStretch)
        {
            // AutoStretch::apply() normalizes to [0,1] by definition.
            inputMin = 0.0f;
            inputMax = 1.0f;
        }
        else
        {
            CurveOperation::deriveInputRange(m_StackedImageMat, inputMin, inputMax);
        }
    }
    if (haveCurve && !(inputMax > inputMin))
    {
        error = QStringLiteral("Stretch curve needs a non-empty input range");
        return false;
    }

    // One snapshot for the whole fused operation — this is the point of fusing, and it's
    // also why a curve-stage failure has to roll the autostretch back rather than simply
    // not applying (see below).
    snapshotForUndo();

    if (params.autoStretch)
    {
        if (!AutoStretch::apply(m_StackedImageMat, error, params.targetBackground, params.shadowsClipping,
                                params.linked, params.neutralizeBackground))
        {
            // AutoStretch::apply() only fails on its up-front empty/depth checks, so
            // nothing was written — drop the snapshot rather than leaving a failed
            // operation looking undoable.
            m_UndoStackedImageMat.release();
            return false;
        }
    }

    if (haveCurve)
    {
        const bool curveOk = haveSharedCurve
                             ? CurveOperation::apply(m_StackedImageMat, params.points, inputMin, inputMax, error)
                             : CurveOperation::applyPerChannel(m_StackedImageMat, params.channelPoints, inputMin,
                                 inputMax, error);
        if (!curveOk)
        {
            // All-or-nothing. The autostretch already rewrote the buffer, and the single
            // undo snapshot can't express "stretched but not curved" — which is exactly
            // the state a two-command caller would be left in. Restore and drop the
            // snapshot so a rejected curve leaves the session exactly as it was.
            m_StackedImageMat = m_UndoStackedImageMat.clone();
            m_UndoStackedImageMat.release();
            return false;
        }
    }

    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the stretched image");
        return false;
    }

    appliedInputMin = inputMin;
    appliedInputMax = inputMax;
    return true;
}

bool FITSData::saveStackedImage(const QString &path, QString &error)
{
    if (isStackedImageEmpty())
    {
        error = QStringLiteral("No stacked image to save — stack it first");
        return false;
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        error = QString("Failed to open %1 for writing: %2").arg(path).arg(file.errorString());
        return false;
    }

    if (file.write(*m_StackedBuffer) != m_StackedBuffer->size())
    {
        error = QString("Failed to write %1: %2").arg(path).arg(file.errorString());
        return false;
    }

    return true;
}

bool FITSData::isStackingActive() const
{
    const bool unprocessedSubs = !m_StackSubs.empty() && m_StackSubPos < m_StackSubs.size();
    return !m_StackQ.isEmpty() || unprocessedSubs || (m_CurrentStack && m_CurrentStack->getStackInProgress())
           || m_StackPrepareFuture.isRunning() || m_StackRedosInFlight > 0;
}

// Hand freed heap back to the OS. glibc keeps freed chunks in its per-thread arenas,
// and stacking frees a lot from many worker threads, so without this the process
// keeps a large share of what it just released.
static void returnFreedMemoryToOS()
{
#if defined(__GLIBC__)
    malloc_trim(0);
#endif
}

double FITSData::residentStackBytes() const
{
    auto matBytes = [](const cv::Mat & mat)
    {
        // elemSize() asserts on an empty matrix in builds without NDEBUG
        return mat.empty() ? 0.0 : static_cast<double>(mat.total()) * mat.elemSize();
    };
    double bytes = matBytes(m_StackedImageMat) + matBytes(m_UndoStackedImageMat);
    if (m_StackedBuffer)
        bytes += m_StackedBuffer->size();
    for (const auto &stack : m_Stacks)
        if (stack)
            bytes += stack->linearStackBytes();
    return bytes;
}

void FITSData::releaseStackBatchState()
{
    for (auto &stack : m_Stacks)
        if (stack)
            stack->releaseBatchState();
    delete[] m_StackImageBuffer;
    m_StackImageBuffer = nullptr;
    m_StackImageBufferSize = 0;
    returnFreedMemoryToOS();
}

void FITSData::evictStackedImage()
{
    releaseStackedImage();
    for (auto &stack : m_Stacks)
        if (stack)
            stack->releaseLinearStack();
    delete[] m_StackImageBuffer;
    m_StackImageBuffer = nullptr;
    m_StackImageBufferSize = 0;
    returnFreedMemoryToOS();
}

void FITSData::releaseStackedImage()
{
    // Release order matters only for clarity: the Mat is the authoritative copy,
    // the FITS buffer and the undo snapshot are derivatives that are rebuilt/
    // re-taken on demand. Doing this drops a full image-sized allocation per held
    // buffer — see the header comment for why a caller would want to.
    m_StackedImageMat.release();
    if (m_StackedBuffer)
        m_StackedBuffer->clear();
    m_UndoStackedImageMat.release();
}

void FITSData::snapshotForUndo()
{
    m_UndoStackedImageMat = m_StackedImageMat.clone();
    if (m_WCSHandle != nullptr)
    {
        m_UndoCrpix1 = m_WCSHandle->crpix[0];
        m_UndoCrpix2 = m_WCSHandle->crpix[1];
    }
}

bool FITSData::undoLastOperation(QString &error)
{
    if (m_UndoStackedImageMat.empty())
    {
        error = QStringLiteral("Nothing to undo");
        return false;
    }

    m_StackedImageMat = m_UndoStackedImageMat;
    m_UndoStackedImageMat.release(); // single-level — consume it, don't leave it undoable again
    m_StackStatistics.stats.width = m_StackedImageMat.cols;
    m_StackStatistics.stats.height = m_StackedImageMat.rows;
    // See cropStack() — keep the general Statistic struct (width()/height(),
    // buildPreviewMetadata()'s "resolution") in sync too, e.g. undoing a crop.
    m_Statistics.width = static_cast<uint16_t>(m_StackedImageMat.cols);
    m_Statistics.height = static_cast<uint16_t>(m_StackedImageMat.rows);

    if (m_WCSHandle != nullptr)
    {
        // Restore the reference pixel cropStack() may have adjusted — same header
        // records it updates after a crop, kept consistent here too.
        m_WCSHandle->crpix[0] = m_UndoCrpix1;
        m_WCSHandle->crpix[1] = m_UndoCrpix2;
        updateRecordValue("CRPIX1", m_WCSHandle->crpix[0], "CRPIX1");
        updateRecordValue("CRPIX2", m_WCSHandle->crpix[1], "CRPIX2");
    }

    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the restored image");
        return false;
    }
    return true;
}

bool FITSData::setStackedImage(const cv::Mat &image, QString &error, const struct wcsprm *sourceWcs)
{
    if (image.empty())
    {
        error = QStringLiteral("Cannot adopt an empty image");
        return false;
    }
    if (image.depth() != CV_32F || (image.channels() != 1 && image.channels() != 3))
    {
        error = QStringLiteral("setStackedImage expects a CV_32F image with 1 or 3 channels");
        return false;
    }

    m_StackedImageMat = image;
    m_StackStatistics.stats.width = image.cols;
    m_StackStatistics.stats.height = image.rows;
    m_Statistics.width = static_cast<uint16_t>(image.cols);
    m_Statistics.height = static_cast<uint16_t>(image.rows);
    m_Statistics.channels = image.channels();

    if (m_WCSHandle != nullptr)
    {
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_nwcs = 0;
        m_WCSHandle = nullptr;
    }

    // Deep-copy the caller's WCS (e.g. ChannelBlendOperation::blendRGB()'s outRefWcs)
    // the same way stackSetupWCS() does for a real stack, so a blend result gets a WCS
    // of its own rather than aliasing a pointer some other session's FITSData owns and
    // may free independently.
    if (sourceWcs != nullptr)
    {
        m_WCSHandle = new struct wcsprm;
        m_WCSHandle->flag = -1; // Allocate space
        int status = 0;
        if ((status = wcssub(1, sourceWcs, 0x0, 0x0, m_WCSHandle)) != 0)
        {
            qCDebug(KSTARS_FITS) << QString("setStackedImage wcssub error %1 %2").arg(status).arg(wcs_errmsg[status]);
            delete m_WCSHandle;
            m_WCSHandle = nullptr;
        }
        else if ((status = wcsset(m_WCSHandle)) != 0)
        {
            qCDebug(KSTARS_FITS) << QString("setStackedImage wcsset error %1 %2").arg(status).arg(wcs_errmsg[status]);
            wcsvfree(&m_nwcs, &m_WCSHandle);
            m_nwcs = 0;
            m_WCSHandle = nullptr;
        }
    }

    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to encode the adopted image");
        return false;
    }

    if (m_WCSHandle != nullptr)
    {
        // Keep the header records consistent with the adopted WCS, same as
        // stackSetupWCS() does after building it in the first place.
        updateRecordValue("EQUINOX", m_WCSHandle->equinox, "EQUINOX");
        updateRecordValue("CRVAL1", m_WCSHandle->crval[0], "CRVAL1");
        updateRecordValue("CRVAL2", m_WCSHandle->crval[1], "CRVAL2");
        updateRecordValue("RADECSYS", QString(m_WCSHandle->radesys), "RADECSYS");
        updateRecordValue("CTYPE1", QString(m_WCSHandle->ctype[0]), "CTYPE1");
        updateRecordValue("CTYPE2", QString(m_WCSHandle->ctype[1]), "CTYPE2");
        updateRecordValue("CRPIX1", m_WCSHandle->crpix[0], "CRPIX1");
        updateRecordValue("CRPIX2", m_WCSHandle->crpix[1], "CRPIX2");
        updateWCSMatrixRecords();
    }

    return true;
}

bool FITSData::applySaturation(double amt, QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to adjust saturation on — stack it first");
        return false;
    }
    snapshotForUndo();
    if (!SaturationOperation::apply(m_StackedImageMat, amt, error))
        return false;
    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the saturation-adjusted image");
        return false;
    }
    return true;
}

bool FITSData::applyContrast(double amt, QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to adjust contrast on — stack it first");
        return false;
    }
    snapshotForUndo();
    if (!ContrastOperation::apply(m_StackedImageMat, amt, error))
        return false;
    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the contrast-adjusted image");
        return false;
    }
    return true;
}

bool FITSData::applyDenoise(double amt, DenoiseMethod method, double chromaAmt, QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to denoise — stack it first");
        return false;
    }
    snapshotForUndo();
    if (!DenoiseOperation::apply(m_StackedImageMat, amt, method, chromaAmt, error))
        return false;
    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the denoised image");
        return false;
    }
    return true;
}

bool FITSData::applyBGE(double strength, QString &error)
{
    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to process — stack it first");
        return false;
    }
    snapshotForUndo();
    if (!BGEOperation::apply(m_StackedImageMat, strength, error))
        return false;
    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the background-extracted image");
        return false;
    }
    return true;
}

bool FITSData::applyPhotometricCalibration(double strength, double maxCatalogMagnitude, double matchRadiusArcsec,
        QString &error, int &starsDetected, int &starsMatched)
{
    starsDetected = 0;
    starsMatched = 0;

    if (m_StackedImageMat.empty())
    {
        error = QStringLiteral("No stacked image to color-calibrate — stack it first");
        return false;
    }
    if (m_StackedImageMat.channels() != 3)
    {
        error = QStringLiteral("Photometric color calibration requires an RGB image");
        return false;
    }
    if (m_WCSHandle == nullptr)
    {
        error = QStringLiteral("No WCS available — this image must come from a plate-solved stack, or a blend "
                               "whose inputs were plate-solved");
        return false;
    }

    auto *starComponent = KStarsData::Instance()->skyComposite()->starComponent();
    if (!starComponent)
    {
        error = QStringLiteral("Star catalog is not available");
        return false;
    }

    // Located like any other KStars data file — see StarComponent::addDeepStarCatalogIfExists()'s
    // identical use of KSPaths::locate() for deepstars.dat. KStars' own bundled
    // catalog frequently has no usable B-V for non-named stars (see
    // PhotometricCatalog's class comment), so this file is required, not an optional
    // caller-supplied extra: without it, most detected stars would only ever get the
    // "no usable photometry" neutral-gray fallback below, not a real correction.
    const QString photometricCatalogPath = KSPaths::locate(QStandardPaths::AppLocalDataLocation,
                                           QStringLiteral("photometriccatalog.bin"));
    if (photometricCatalogPath.isEmpty())
    {
        error = QStringLiteral("Photometric catalog not found — download the Tycho2 Photometric Catalog first "
                               "(expected at ~/.local/share/kstars/photometriccatalog.bin)");
        return false;
    }

    QString catalogError;
    if (!PhotometricCatalog::load(photometricCatalogPath, catalogError))
    {
        error = catalogError;
        return false;
    }

    QString detectError;
    const auto detected = PhotometricCalibrationOperation::detectStars(m_StackedImageMat, detectError);
    starsDetected = static_cast<int>(detected.size());
    if (detected.empty())
    {
        if (!detectError.isEmpty())
        {
            error = detectError;
            return false;
        }
        return true; // no star-like blobs found — nothing to do
    }

    // Same DATE-OBS-or-now epoch as the field-star annotation code above (see
    // objectsInImage()) — starsInAperture() filters by apparent (not J2000) RA/Dec, so
    // an epoch is needed either way.
    KSNumbers *num = nullptr;
    QVariant date;
    if (getRecordValue("DATE-OBS", date))
    {
        QString tsString(date.toString());
        tsString = tsString.remove('\'').trimmed();
        tsString += "Z";
        QDateTime ts = QDateTime::fromString(tsString, Qt::ISODate);
        if (ts.isValid())
            num = new KSNumbers(KStarsDateTime(ts).djd());
    }
    if (num == nullptr)
        num = new KSNumbers(KStarsData::Instance()->ut().djd());

    const double matchRadiusDeg = matchRadiusArcsec / 3600.0;
    std::vector<PhotometricCalibrationOperation::StarMatch> matches;
    int catalogMatchCount = 0;

    for (const auto &star : detected)
    {
        SkyPoint skyPoint;
        if (!pixelToWCS(QPointF(star.pixel.x, star.pixel.y), skyPoint))
            continue;
        // pixelToWCS() only sets RA0/Dec0 (J2000); starsInAperture() filters by
        // angular distance using the apparent RA/Dec, so that must be derived too.
        skyPoint.updateCoordsNow(num);

        QList<StarObject *> candidates;
        starComponent->starsInAperture(candidates, skyPoint, matchRadiusDeg, static_cast<float>(maxCatalogMagnitude));

        StarObject *best = nullptr;
        double bestSeparationDeg = matchRadiusDeg;
        for (auto *candidate : candidates)
        {
            const double separation = skyPoint.angularDistanceTo(candidate).Degrees();
            if (separation <= bestSeparationDeg)
            {
                bestSeparationDeg = separation;
                best = candidate;
            }
        }

        // sentinel for "undefined" — see StarObject::getBVIndex()
        const float bv = best ? best->getBVIndex() : 99.9f;

        float targetR, targetG, targetB;
        if (bv < 90.0f)
        {
            PhotometricCalibrationOperation::colorFromBVIndex(bv, targetR, targetG, targetB);
            catalogMatchCount++;
        }
        else
        {
            // KStars' own catalog either found nothing here, or found a match with no
            // usable photometry (a real, observed gap on installs carrying only the
            // stock unnamedstars.dat/deepstars.dat files) — fall back to the
            // supplementary (RA, Dec, V, B-V) catalog, keyed on the same J2000
            // RA0/Dec0 pixelToWCS() already computed.
            bool gotColor = false;
            if (PhotometricCatalog::isLoaded())
            {
                float supplementalV, supplementalBv;
                if (PhotometricCatalog::findNearest(skyPoint.ra0().Degrees(), skyPoint.dec0().Degrees(),
                                                    matchRadiusDeg, supplementalV, supplementalBv))
                {
                    PhotometricCalibrationOperation::colorFromBVIndex(supplementalBv, targetR, targetG, targetB);
                    gotColor = true;
                    catalogMatchCount++;
                }
            }
            if (!gotColor)
            {
                // No real photometry available at all for this detected star (no
                // catalog covers it, or none of the ones consulted have a color for
                // it). A real field packs far more visible stars than any catalog
                // lookup can realistically resolve one-by-one, so most detected stars
                // land here — leaving them untouched would mean they keep whatever
                // chroma bias the channel-combine/denoise/saturation pipeline gave
                // them (confirmed on real data: a systematic ~2% green deficit versus
                // R/B, reading as a magenta/reddish cast across nearly every star).
                // Pulling them toward neutral gray instead is strictly better than
                // that known bias, even without knowing this particular star's real
                // color.
                targetR = targetG = targetB = 1.0f / 3.0f;
            }
        }

        PhotometricCalibrationOperation::StarMatch match;
        match.pixel = star.pixel;
        match.radiusPx = star.radiusPx;
        match.targetR = targetR;
        match.targetG = targetG;
        match.targetB = targetB;
        matches.push_back(match);
    }

    delete num;
    starsMatched = static_cast<int>(matches.size());

    qCInfo(KSTARS_FITS) << QString("Photometric calibration: %1 star(s) detected, %2 corrected "
                                   "(%3 via real catalog color, %4 via neutral fallback)")
                        .arg(detected.size()).arg(matches.size()).arg(catalogMatchCount)
                        .arg(matches.size() - catalogMatchCount);

    if (matches.empty())
        return true; // nothing matched — not an error, just nothing to correct

    snapshotForUndo();
    if (!PhotometricCalibrationOperation::apply(m_StackedImageMat, matches, strength, error))
        return false;

    if (!convertMatToFITS(m_StackedImageMat))
    {
        error = QStringLiteral("Failed to re-encode the color-calibrated image");
        return false;
    }

    return true;
}

bool FITSData::processNextSub(LiveStackFile &sub)
{
    // Signal the Wait Load stage complete (i.e. we're now going to load the sub) to Stack Monitor
    QVector<LiveStackFile> subs { sub };
    QVector<LiveStackStageInfo> infos { LiveStackStageInfo::fromNow(-1, LSStage::WaitLoad, LSStatus::LSStatusOK) };
    Q_EMIT updateStackMon(subs, infos);

    m_CurrentStack->setupNextSub(sub);
    m_StackFITSAsync = stackFITSSub;
    qCDebug(KSTARS_FITS) << "Loading sub" << sub.file;

    // Lambda to load the sub in the background
    QFuture<bool> future = QtConcurrent::run([this, sub]() -> bool
    {
        double snr = -1.0;
        bool ok = stackLoadImage(sub.file);
        if (!ok)
            qCDebug(KSTARS_FITS) << QString("Unable to load sub %1").arg(sub.file);
        else
        {
            bool plateSolving = (m_LiveStackData.alignMethod == StackAlignMethod::PLATE_SOLVE);
            if (plateSolving && m_StackSubIndex <= 0)
            {
                // 1st time solving, or solving had a problem so use WCS from sub header.
                // stackLoadWCS() only provides an optional position hint for the plate solver;
                // its failure (e.g. fresh sub with no WCS in header) must NOT prevent addSub().
                if (stackLoadWCS())
                    // Scale from the effective CD matrix, not CDELTia — for the CDi_ja header
                    // a solved sub carries, CDELTia is wcsset()'s unity fill-in and would hand
                    // the solver a 3600"/px hint that matches no index file at all.
                    setStackSubSolution(m_StackWCSHandle->crval[0], m_StackWCSHandle->crval[1],
                                        wcsPixelScale(m_StackWCSHandle) * 3600.0, -1, -1);
                else
                {
                    // Fall back to the simpler RA/DEC/SCALE keywords that Ekos capture writes
                    // into every sub. These are not full WCS but give the plate solver enough of
                    // a positional/scale hint to avoid a blind (zero-hint) solve, which will
                    // always fail because useScale(true, 0, 0) matches no index file at all.
                    QVariant raVal, decVal, scaleVal;
                    const bool hasRA  = getRecordValue("RA",    raVal,    true);
                    const bool hasDec = getRecordValue("DEC",   decVal,   true);
                    const bool hasSc  = getRecordValue("SCALE", scaleVal, true);
                    if (hasRA && hasDec)
                    {
                        const double ra  = raVal.toDouble();
                        const double dec = decVal.toDouble();
                        const double sc  = hasSc ? scaleVal.toDouble() : 0.0;
                        setStackSubSolution(ra, dec, sc, -1, -1);
                        qCDebug(KSTARS_FITS) << QString("WCS hint from header keywords: RA=%1 DEC=%2 pixscale=%3")
                                             .arg(ra).arg(dec).arg(sc);
                    }
                }
            }

            if (ok)
                ok = m_CurrentStack->addSub((void *) m_StackImageBuffer, m_StackStatistics.cvType,
                                            m_StackStatistics.stats.width, m_StackStatistics.stats.height,
                                            m_StackStatistics.stats.bytesPerPixel, snr);
        }

        // Signal the Loaded stage complete to Stack Monitor
        QVariantMap extraData;
        extraData.insert("morc", m_StackStatistics.stats.channels);
        extraData.insert("snr", snr);
        QVector<LiveStackStageInfo> infos { LiveStackStageInfo::fromNow(-1, LSStage::Loaded,
                                            (ok) ? LSStatus::LSStatusOK : LSStatus::LSStatusError, extraData) };
        QVector<LiveStackFile> subs { sub };
        Q_EMIT updateStackMon(subs, infos);
        return ok;
    });

    m_StackFITSWatcher.setFuture(future);
    return true;
}

void FITSData::processAlignMaster(const QString &alignMaster)
{
    m_StackFITSAsync = stackFITSAlignMaster;
    qCDebug(KSTARS_FITS) << "Loading align master" << alignMaster;

    // Lambda to load the align master in the background
    QFuture<bool> future = QtConcurrent::run([this, alignMaster]() -> bool
    {
        bool load = stackLoadImage(alignMaster);
        if (!load)
            qCDebug(KSTARS_FITS) << QString("Unable to load align master");
        return load;
    });

    m_StackFITSWatcher.setFuture(future);
}

void FITSData::processMasters()
{
    auto currentChannel = channelForStack(m_CurrentStack);

    // Dark
    if (!m_DarksLoadedMap.value(currentChannel, true))
    {
        // Lets see if we have a dark to load for the current channel
        QString dark = m_DarkChannelMap.value(currentChannel, "");
        if (dark.isEmpty())
            m_DarksLoadedMap.insert(currentChannel, true);
        else
        {
            m_StackFITSAsync = stackFITSDark;
            qCDebug(KSTARS_FITS) << "Loading master dark" << dark;

            // Lambda to load the dark in the background
            QFuture<bool> future = QtConcurrent::run([this, dark]() -> bool
            {
                bool load = stackLoadImage(dark);
                if (!load)
                    qCDebug(KSTARS_FITS) << QString("Unable to load master dark");
                else
                {
                    int width = m_StackStatistics.stats.width;
                    int height = m_StackStatistics.stats.height;
                    int bytesPerPixel = m_StackStatistics.stats.bytesPerPixel;
                    int cvType = m_StackStatistics.cvType;
                    m_CurrentStack->addMaster(true, (void *) m_StackImageBuffer, width, height, bytesPerPixel, cvType);
                }
                return load;
            });

            m_StackFITSWatcher.setFuture(future);
            return;
        }
    }

    // Flat
    if (!m_FlatsLoadedMap.value(currentChannel, true))
    {
        // Lets see if we have a flat to load
        QString flat = m_FlatChannelMap.value(currentChannel, "");
        if (flat.isEmpty())
            m_FlatsLoadedMap.insert(currentChannel, true);
        else
        {
            m_StackFITSAsync = stackFITSFlat;
            qCDebug(KSTARS_FITS) << "Loading master flat" << flat;

            // Lambda to load the dark in the background
            QFuture<bool> future = QtConcurrent::run([this, flat]() -> bool
            {
                bool load = stackLoadImage(flat);
                if (!load)
                    qCDebug(KSTARS_FITS) << QString("Unable to load master flat");
                else
                {
                    int width = m_StackStatistics.stats.width;
                    int height = m_StackStatistics.stats.height;
                    int bytesPerPixel = m_StackStatistics.stats.bytesPerPixel;
                    int cvType = m_StackStatistics.cvType;
                    m_CurrentStack->addMaster(false, (void *) m_StackImageBuffer, width, height, bytesPerPixel, cvType);
                }
                return load;
            });

            m_StackFITSWatcher.setFuture(future);
            return;
        }
    }
    nextStackAction();
}

// Callback when a FITS file has been asynchronously loaded. This happens when:
// 1. A new sub is loaded
// 2. A dark or flat master is loaded
// This function checks the result and takes the next action
void FITSData::stackFITSLoaded()
{
    StackFITSAsyncType action = m_StackFITSAsync;
    m_StackFITSAsync = stackFITSNone;

    // Check for user cancel request
    if (m_CancelRequest || m_StackFITSWatcher.isCanceled())
    {
        if (m_CancelRequest)
        {
            qCDebug(KSTARS_FITS) << "In-flight stacking operation cancelled";
            m_CancelRequest = false;
        }

        if (m_StackFITSWatcher.isCanceled())
        {
            qCDebug(KSTARS_FITS) << "Cancelled stack file loading thread";
            m_StackFITSWatcherCancel = false;
        }
        checkCancelStack();
        return;
    }

    bool plateSolving = (m_LiveStackData.alignMethod == StackAlignMethod::PLATE_SOLVE);
    auto currentChannel = channelForStack(m_CurrentStack);
    switch (action)
    {
        case stackFITSDark:
            m_DarksLoadedMap.insert(currentChannel, true);
            processMasters();
            break;

        case stackFITSFlat:
            m_FlatsLoadedMap.insert(currentChannel, true);
            processMasters();
            break;

        case stackFITSAlignMaster:
            if (m_StackFITSWatcher.result())
            {
                // Get the OBJECT & EXPOSURE keywords for later use
                QVariant value;
                QString target;
                if (getRecordValue("OBJECT", value, true))
                    target = value.toString();
                double exposure = 0;
                if (getRecordValue("EXPTIME", value, true))
                    exposure = value.toDouble();
                initLiveStackMetadata(target, exposure);

                if (plateSolving)
                {
                    // Next step in the chain is to plate solve
                    qCDebug(KSTARS_FITS) << "Starting to plate solve align master...";
                    Q_EMIT plateSolveSub(m_StackSubRa, m_StackSubDec, m_StackSubPixscale, m_StackSubIndex,
                                         m_StackSubHealpix, m_CurrentStack->getStackData().weighting);
                    return;
                }
            }
            else
                // Something has gone wrong with the align master
                qCDebug(KSTARS_FITS) << "Failed to process align master";
            m_AlignMasterProcessed = true;
            nextStackAction();
            break;

        case stackFITSSub:
            if (m_StackFITSWatcher.result())
            {
                if (plateSolving)
                {
                    // Next step in the chain is to plate solve
                    qCDebug(KSTARS_FITS) << "Starting to plate solve sub...";
                    Q_EMIT plateSolveSub(m_StackSubRa, m_StackSubDec, m_StackSubPixscale, m_StackSubIndex,
                                         m_StackSubHealpix, m_CurrentStack->getStackData().weighting);
                    return;
                }
                // We're not plate solving so update sub status to good and emit stats
                m_CurrentStack->addSubStatus(true);
                {
                    int totalStacked = 0;
                    for (auto &stack : m_Stacks)
                        if (stack) totalStacked += stack->getNumSubsStacked();
                    Q_EMIT stackUpdateStats(true, totalStacked, m_StackDirWatcher->getCurrentFiles().size(),
                                            m_CurrentStack->getMeanSubSNR(), m_CurrentStack->getMinSubSNR(),
                                            m_CurrentStack->getMaxSubSNR());
                }
            }
            else
            {
                // Something has gone wrong with this sub so mark it failed and move to the next action
                qCDebug(KSTARS_FITS) << "Failed to process sub.";
                m_CurrentStack->addSubStatus(false);
                {
                    int totalStacked = 0;
                    for (auto &stack : m_Stacks)
                        if (stack) totalStacked += stack->getNumSubsStacked();
                    Q_EMIT stackUpdateStats(false, totalStacked, m_StackDirWatcher->getCurrentFiles().size(),
                                            m_CurrentStack->getMeanSubSNR(), m_CurrentStack->getMinSubSNR(),
                                            m_CurrentStack->getMaxSubSNR());
                }
            }
            nextStackAction();
            break;

        default:
            qCDebug(KSTARS_FITS) << QString("%1 Unknown m_StackFITSAsync %2").arg(__FUNCTION__).arg(m_StackFITSAsync);
    }
}

void FITSData::initLiveStackMetadata(const QString origTarget, const double exposure)
{
    if (origTarget.isEmpty())
        m_LiveStackMetadata.targetName = "New Target";
    else
    {
        QString target = origTarget;
        KStarsData *data = KStarsData::Instance();
        if (data)
        {
            QRegularExpression re;
            re.setPatternOptions(QRegularExpression::CaseInsensitiveOption);

            // We need to get the origTarget into a standard form before trying catalog lookups
            // Initial Cleanup: Treat underscore as a metadata terminator
            // "M 101_UV\IR" -> "M 101"
            if (target.contains('_'))
                target = target.section('_', 0, 0).trimmed();

            // Standardize spaces
            re.setPattern("  +");
            target.replace(re, " ");

            // Catalog Spacing (e.g. "M42" -> "M 42")
            re.setPattern("^(m|ngc|ic)\\s*\\d*$");
            if (target.contains(re))
            {
                re.setPattern("\\s*(\\d+)");
                target.replace(re, " \\1");
                target = target.trimmed();
            }

            // Comet formatting
            re.setPattern("^(c|p)\\s*((19|20).*)");
            if (target.contains(re))
            {
                if (target.at(0).toLower() == 'c')
                    target.replace(re, "c/\\2");
                else
                    target.replace(re, "p/\\2");
            }

            SkyObject *obj = data->objectNamed(target);

            if (!obj)
            {
                m_LiveStackMetadata.targetName = origTarget;
                qCDebug(KSTARS_FITS) << QString("Target lookup failed for %1 -> %2").arg(origTarget).arg(target);
            }
            else
            {
                qCDebug(KSTARS_FITS) << QString("Target lookup for %1 -> %2").arg(origTarget).arg(target);
                m_LiveStackMetadata.targetName = target;
                m_LiveStackMetadata.name = obj->translatedName();
                m_LiveStackMetadata.name2 = obj->translatedName2();
                m_LiveStackMetadata.longName = obj->translatedLongName();
                m_LiveStackMetadata.typeName = obj->typeName();
                m_LiveStackMetadata.magnitude = obj->mag();
                m_LiveStackMetadata.constellation = data->skyComposite()->constellationBoundary()->constellationName(obj);
            }
        }
    }
    m_LiveStackMetadata.exposureTime = exposure;
}

void FITSData::updateLiveStackMetadata()
{
    int numStacked = 0;
    for (auto &stack : m_Stacks)
    {
        if (stack)
            numStacked += stack->getNumSubsStacked();
    }

    m_LiveStackMetadata.subCount = numStacked;
    m_LiveStackMetadata.totalIntegration = numStacked * m_LiveStackMetadata.exposureTime;
}

// Update plate solving status
void FITSData::solverDone(const bool timedOut, const bool success, const double hfr, const int numStars)
{
    qCDebug(KSTARS_FITS) << QString("Solve done: timedOut=%1 success=%2 hfr=%3 numStars=%4 subPos=%5")
                         .arg(timedOut).arg(success).arg(hfr).arg(numStars).arg(m_StackSubPos);
    bool ok = success && !timedOut;

    // This plate solving result could be on a sub to be stacked, or the align master, or the sub could
    // be both a sub to be stacked and the align master
    bool sub = (m_StackSubPos >= 0 && m_StackSubPos < m_StackSubs.size());

    bool alignMaster = !sub;
    if (sub)
        alignMaster = m_AlignMasterChosen && m_StackSubs[m_StackSubPos].file == m_LiveStackData.alignMaster;

    QString alignMasterStr = alignMaster ? " (align master)" : "";
    if (ok)
        qCDebug(KSTARS_FITS) << QString("Plate solve complete%1").arg(alignMasterStr);
    else
        qCDebug(KSTARS_FITS) << QString("Plate solve failed %1 Success: %2 TimedOut: %3").arg(alignMasterStr)
                             .arg(success).arg(timedOut);

    if (!ok && alignMaster)
    {
        // If we can't plate solve a regular sub we can just skip it but if we can't plate solve the align
        // master that's a problem so reset the align master selection and pick the next sub as align master
        m_AlignMasterChosen = false;
        m_LiveStackData.alignMaster = "";
    }
    else if (ok && alignMaster && !m_AlignMasterProcessed)
    {
        // Re-validate m_StackWCSHandle right here rather than trusting `ok` alone — it's
        // a single member reused across every sub's stackLoadWCS() call in this channel's
        // session, so if another sub's solve-completion callback runs (e.g. via a queued
        // connection) between when THIS sub's WCS was validated and when this handler
        // actually executes, it could already have been overwritten. Same sanity check
        // stackLoadWCS() itself already applies (see its own comment) — reused here as a
        // last-resort guard against baking a stale/bogus WCS (e.g. a wcslib-default
        // 1 deg/px scale) into this channel's stack.
        if (!wcsHasPlateSolution(m_StackWCSHandle))
        {
            qCWarning(KSTARS_FITS) << "Align master WCS is stale or invalid at consumption time — "
                                      "skipping, next successfully-solved sub can still become align master.";
            return;
        }

        // This is the Align Master so load the WCS info into all fitsstacks
        m_AlignMasterProcessed = true;

        // Take a deep copy of the WCS state
        auto wcsStackAlign = new struct wcsprm;
        wcsStackAlign->flag = -1; // Allocate space
        int status = 0;
        if ((status = wcssub(1, m_StackWCSHandle, 0x0, 0x0, wcsStackAlign)) != 0)
        {
            qCDebug(KSTARS_FITS) << QString("%1 wcssub error processing %1 %2")
                                 .arg(__FUNCTION__).arg(status)
                                 .arg(wcs_errmsg[status]);
            delete wcsStackAlign;
            return;
        }
        if ((status = wcsset(wcsStackAlign)) != 0)
        {
            qCDebug(KSTARS_FITS) << QString("%1 wcsset error processing %1 %2")
                                 .arg(__FUNCTION__).arg(status)
                                 .arg(wcs_errmsg[status]);
            int n = 1;
            wcsvfree(&n, &wcsStackAlign);
            return;
        }

        // Create a shared pointer with deleter
        m_StackAlignMasterWCS = QSharedPointer<wcsprm>(wcsStackAlign, [](wcsprm * ptr)
        {
            if (ptr)
            {
                int n = 1;
                wcsvfree(&n, &ptr);
            }
        });

        // Get the OBJECT & EXPOSURE keywords for later use
        QVariant value;
        QString target;
        if (getRecordValue("OBJECT", value, true))
            target = value.toString();
        double exposure = 0;
        if (getRecordValue("EXPTIME", value, true))
            exposure = value.toDouble();
        initLiveStackMetadata(target, exposure);

        // Now add the align master to all the stacks
        for (auto &stack : m_Stacks)
            stack->addAlignMasterWCS(m_StackAlignMasterWCS);
    }

    if (sub)
    {
        // This is a sub to be stacked so add it...
        if (ok)
            ok = m_CurrentStack->solverDone(m_StackWCSHandle, timedOut, success, hfr, numStars);

        {
            int totalStacked = 0;
            for (auto &stack : m_Stacks)
                if (stack) totalStacked += stack->getNumSubsStacked();
            Q_EMIT stackUpdateStats(ok, totalStacked, m_StackDirWatcher->getCurrentFiles().size(),
                                    m_CurrentStack->getMeanSubSNR(), m_CurrentStack->getMinSubSNR(),
                                    m_CurrentStack->getMaxSubSNR());
        }

        // Signal the Plate Solved stage complete to Stack Monitor
        QVariantMap extraData;
        if (alignMaster)
            extraData.insert("alignMaster", alignMaster);
        extraData.insert("numStars", numStars);
        extraData.insert("hfr", hfr);
        QVector<LiveStackStageInfo> infos { LiveStackStageInfo::fromNow(-1, LSStage::PlateSolved,
                                            (ok) ? LSStatus::LSStatusOK : LSStatus::LSStatusError, extraData) };
        QVector<LiveStackFile> subs { m_StackSubs[m_StackSubPos] };
        Q_EMIT updateStackMon(subs, infos);
    }
    nextStackAction();
}

// Current stack action is complete so do next action... either process next sub or stack
void FITSData::nextStackAction()
{
    auto currentChannel = channelForStack(m_CurrentStack);
    bool done = false;
    while (!done)
    {
        // Check whether a user cancel request has been received
        if (m_CancelRequest)
        {
            m_CancelRequest = false;
            checkCancelStack();
            return;
        }

        m_StackSubPos++;
        if (m_StackSubs.size() > m_StackSubPos)
        {
            // If alignment master not already sorted out - use 1st sub
            if (!m_AlignMasterChosen)
            {
                m_AlignMasterChosen = true;
                m_LiveStackData.alignMaster = m_StackSubs[m_StackSubPos].file;
                Q_EMIT alignMasterChosen(m_StackSubs[m_StackSubPos].file);
            }
            done = processNextSub(m_StackSubs[m_StackSubPos]);
        }
        else
        {
            done = true;
            // Load the align master and plate solve it
            if (!m_AlignMasterProcessed)
            {
                processAlignMaster(m_LiveStackData.alignMaster);
                return;
            }

            // Now load calibration masters (if any)
            if (!m_DarksLoadedMap.value(currentChannel) || !m_FlatsLoadedMap.value(currentChannel))
            {
                processMasters();
                return;
            }

            // Stack... either an initial stack or add 1 or more subs to an existing stack
            QFuture<bool> future;
            if (m_CurrentStack->getInitialStackDone())
            {
                qCDebug(KSTARS_FITS) << "Starting incremental stack...";
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                future = QtConcurrent::run(&FITSStack::stackn, m_CurrentStack.get());
#else
                future = QtConcurrent::run(m_CurrentStack.get(), &FITSStack::stackn);
#endif
            }
            else
            {
                qCDebug(KSTARS_FITS) << "Starting initial stack...";
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                future = QtConcurrent::run(&FITSStack::stack, m_CurrentStack.get());
#else
                future = QtConcurrent::run(m_CurrentStack.get(), &FITSStack::stack);
#endif
            }
            m_StackWatcher.setFuture(future);
        }
    }
}

// Callback when an asynchronous stacking operation completes. This happens on:
// 1. Initial stack
// 2. Incremental stack
void FITSData::stackProcessDone()
{
    if (m_CurrentStack)
        m_CurrentStack->setStackInProgress(false);

    // Handle cancel scenarios
    if (m_CancelRequest || m_StackWatcher.isCanceled())
    {
        if (m_CancelRequest)
        {
            qCDebug(KSTARS_FITS) << "In-flight stacking operation cancelled";
            m_CancelRequest = false;
        }
        if (m_StackWatcher.isCanceled())
        {
            qCDebug(KSTARS_FITS) << "Stacking threads cancelled";
            m_StackWatcherCancel = false;
        }
        checkCancelStack();
        return;
    }

    // Log and check stack success
    if (!m_StackWatcher.result())
        qCDebug(KSTARS_FITS) << "Stacking operation failed";

    updateLiveStackMetadata();

    // A batch only needs its result once the last batch is in: combining and encoding
    // after every batch would cost time and memory for an image nobody sees.
    if (m_StackBatchMode && !m_StackQ.isEmpty())
    {
        incrementalStack();
        return;
    }

    prepareStackBufferAsync();

    // If more subs were already queued when this batch was kicked off (a batch
    // post-processing folder with more files than numInMem, or several new
    // live-capture subs landing between watcher polls), the only thing that
    // would otherwise drain m_StackQ is a *live* filesystem-watch event noticing
    // a genuinely new file arrive — which never fires for files that already
    // existed before watching began. Continue explicitly instead of silently
    // stalling forever with subs still queued (incrementalStack() is a no-op
    // when the queue is already empty, which is the normal live-capture case,
    // so this doesn't change existing behavior there).
    incrementalStack();
}

// Setup the call to prepareStackBuffer and run in background
void FITSData::prepareStackBufferAsync()
{
    // Avoid overlapping prepare tasks
    if (m_StackPrepareFuture.isRunning())
    {
        qCDebug(KSTARS_FITS) << "Prepare stack buffer already running, skipping.";
        return;
    }

    qCDebug(KSTARS_FITS) << "Starting prepareStackBuffer...";

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    m_StackPrepareFuture = QtConcurrent::run(&FITSData::prepareStackBuffer, this);
#else
    m_StackPrepareFuture = QtConcurrent::run(this, &FITSData::prepareStackBuffer);
#endif

    // Watch for completion
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher]()
    {
        watcher->deleteLater();
        if (watcher->future().result())
        {
            if (m_StackBatchMode && !isStackingActive())
                releaseStackBatchState();
            qCDebug(KSTARS_FITS) << "Stack buffer ready. Emitting stackReady().";
            Q_EMIT stackReady();
        }
        else
        {
            qCDebug(KSTARS_FITS) << "prepareStackBuffer() produced no usable result — emitting stackFailed().";
            Q_EMIT stackFailed("Stacking produced no usable result — every sub may have failed "
                               "calibration/alignment/plate-solving, or the combine came back empty");
        }
    });
    watcher->setFuture(m_StackPrepareFuture);
}

void FITSData::stackSetupWCS()
{
    if (m_WCSHandle != nullptr)
    {
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_nwcs = 0;
        m_WCSHandle = nullptr;
    }

    if (!m_CurrentStack)
    {
        qCDebug(KSTARS_FITS) << QString("%1 called but no m_Stack").arg(__FUNCTION__);
        return;
    }

    const struct wcsprm * wcsRef = m_CurrentStack->getWCSStackImage();
    if (!wcsRef)
    {
        qCDebug(KSTARS_FITS) << QString("%1 stack returned nullptr to image WCS").arg(__FUNCTION__);
        return;
    }

    // Take a deep copy of the WCS state
    m_WCSHandle = new struct wcsprm;
    m_WCSHandle->flag = -1; // Allocate space
    int status = 0;
    if ((status = wcssub(1, wcsRef, 0x0, 0x0, m_WCSHandle)) != 0)
    {
        qCDebug(KSTARS_FITS) << QString("%1 wcssub error processing %1 %2").arg(__FUNCTION__).arg(status)
                             .arg(wcs_errmsg[status]);
        delete m_WCSHandle;
        m_WCSHandle = nullptr;
        return;
    }
    if ((status = wcsset(m_WCSHandle)) != 0)
    {
        qCDebug(KSTARS_FITS) << QString("%1 wcsset error processing %1 %2").arg(__FUNCTION__).arg(status)
                             .arg(wcs_errmsg[status]);
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_nwcs = 0;
        m_WCSHandle = nullptr;
        return;
    }

    // Keep header consistent with changes to WCS structure - needed if we save the image
    updateRecordValue("EQUINOX", m_WCSHandle->equinox, "EQUINOX");
    updateRecordValue("CRVAL1", m_WCSHandle->crval[0], "CRVAL1");
    updateRecordValue("CRVAL2", m_WCSHandle->crval[1], "CRVAL2");

    updateRecordValue("RADECSYS", QString(m_WCSHandle->radesys), "RADECSYS");
    updateRecordValue("CTYPE1", QString(m_WCSHandle->ctype[0]), "CTYPE1");
    updateRecordValue("CTYPE2", QString(m_WCSHandle->ctype[1]), "CTYPE2");

    updateRecordValue("CRPIX1", m_WCSHandle->crpix[0], "CRPIX1");
    updateRecordValue("CRPIX2", m_WCSHandle->crpix[1], "CRPIX2");

    updateWCSMatrixRecords();

    m_ObjectsSearched = false;
    m_CatObjectsSearched = false;
    m_WCSState = Success;
    HasWCS = true;
}
#endif // #if !KSTARS_LITE

namespace
{
// Common code for reporting fits read errors. Always returns false.
QString fitsErrorToString(int status)
{
    char error_status[512] = {0};
    fits_report_error(stderr, status);
    fits_get_errstatus(status, error_status);
    QString message = error_status;
    return message;
}
}

bool FITSData::privateLoad(const QByteArray &buffer)
{
    m_isTemporary = m_Filename.startsWith(KSPaths::writableLocation(QStandardPaths::TempLocation));
    cacheHFR = -1;
    cacheEccentricity = -1;

    if (m_Extension.contains("fit") || m_Extension.contains("fz"))
        return loadFITSImage(buffer);
    if (m_Extension.contains("xisf"))
        return loadXISFImage(buffer);
    if (QImageReader::supportedImageFormats().contains(m_Extension.toLatin1()))
        return loadCanonicalImage(buffer);
    else if (RAWFormats.contains(m_Extension))
        return loadRAWImage(buffer);

    return false;
}

bool FITSData::loadFITSImage(const QByteArray &buffer, const bool isCompressed)
{
    int status = 0, anynull = 0;
    long naxes[3];

    m_HistogramConstructed = false;

    if (m_Extension.contains(".fz") || isCompressed)
    {
        fpstate fpvar;
        fp_init (&fpvar);
        bool rc = false;

        if (buffer.isEmpty())
        {
            // Store so we don't lose.
            m_compressedFilename = m_Filename;
            QString uncompressedFile = QDir::tempPath() + QString("/%1").arg(QUuid::createUuid().toString().remove(
                                           QRegularExpression("[-{}]")));

            m_MemFileBuffer = nullptr;
            m_MemFileBufferSize = 0;
            m_MemFileBufferOwned = true;
            rc = fp_unpack_file_to_fits(m_Filename.toLocal8Bit().data(), &fptr, &m_MemFileBuffer, &m_MemFileBufferSize, fpvar) == 0;
            if (rc)
                m_Filename = uncompressedFile;
        }
        else
        {
            m_PackBufferSize = 100000;
            free(m_PackBuffer);
            m_PackBuffer = (uint8_t *)malloc(m_PackBufferSize);
            rc = fp_unpack_data_to_data(buffer.data(), buffer.size(), &m_PackBuffer, &m_PackBufferSize, fpvar) == 0;

            // Sync m_MemFileBuffer immediately after fp_unpack_data_to_data: CFITSIO may have
            // realloc()'d m_PackBuffer to a new address. By setting m_MemFileBuffer here (before
            // the rc check) we ensure releaseMemFileBuffer() can free the buffer on ALL exit
            // paths -- both the rc==false branch below and any subsequent error returns.
            m_MemFileBuffer = reinterpret_cast<void *>(m_PackBuffer);
            m_MemFileBufferSize = m_PackBufferSize;
            m_MemFileBufferOwned = (m_PackBuffer != nullptr);

            if (rc)
            {
                if (fits_open_memfile(&fptr, m_Filename.toLocal8Bit().data(), READONLY, &m_MemFileBuffer, &m_MemFileBufferSize, 0,
                                      nullptr, &status))
                {
                    releaseMemFileBuffer();
                    m_LastError = i18n("Error reading fits buffer: %1.", fitsErrorToString(status));
                    return false;
                }
            }
        }

        if (rc == false)
        {
            releaseMemFileBuffer();
            m_LastError = i18n("Failed to unpack compressed fits");
            qCCritical(KSTARS_FITS) << m_LastError;
            return false;
        }

        m_isTemporary = true;
        m_isCompressed = true;
        if (buffer.isEmpty())
        {
            int hduStatus = 0;
            int hduCount = 1;
            LONGLONG headStart = 0, dataStart = 0, dataEnd = 0;
            // Use public CFITSIO APIs; do not read internal fields like fptr->Fptr->logfilesize.
            if (fits_get_num_hdus(fptr, &hduCount, &hduStatus) == 0 &&
                    fits_movabs_hdu(fptr, hduCount, nullptr, &hduStatus) == 0 &&
                    fits_get_hduaddrll(fptr, &headStart, &dataStart, &dataEnd, &hduStatus) == 0)
                m_Statistics.size = dataEnd;
            else
                m_Statistics.size = 0;
        }
        else
            m_Statistics.size = m_MemFileBufferSize;

    }
    else if (buffer.isEmpty())
    {
        // Use open diskfile as it does not use extended file names which has problems opening
        // files with [ ] or ( ) in their names.
        if (fits_open_diskfile(&fptr, m_Filename.toLocal8Bit(), READONLY, &status))
        {
            m_LastError = i18n("Error opening fits file %1 : %2", m_Filename, fitsErrorToString(status));
            return false;
        }

        m_Statistics.size = QFile(m_Filename).size();
    }
    else
    {
        // Read the FITS file from a memory buffer.
        m_MemFileBufferOwned = false;
        m_MemFileBuffer = const_cast<void *>(reinterpret_cast<const void *>(buffer.data()));
        m_MemFileBufferSize = buffer.size();
        if (fits_open_memfile(&fptr, m_Filename.toLocal8Bit().data(), READONLY,
                              &m_MemFileBuffer, &m_MemFileBufferSize, 0, nullptr, &status))
        {
            m_LastError = i18n("Error reading fits buffer: %1", fitsErrorToString(status));
            return false;
        }

        m_Statistics.size = m_MemFileBufferSize;
    }

    // Size probing may change current HDU; always continue from the first image HDU.
    if (fits_movabs_hdu(fptr, 1, IMAGE_HDU, &status))
    {
        status = 0;
        fits_close_file(fptr, &status);
        fptr = nullptr;
        releaseMemFileBuffer();
        m_LastError = i18n("Could not locate image HDU: %1", fitsErrorToString(status));
        return false;
    }

    if (fits_get_img_param(fptr, 3, &m_FITSBITPIX, &(m_Statistics.ndim), naxes, &status))
    {
        status = 0;
        fits_close_file(fptr, &status);
        fptr = nullptr;
        releaseMemFileBuffer();
        m_LastError = i18n("FITS file open error (fits_get_img_param): %1", fitsErrorToString(status));
        return false;
    }

    // Reload if it is transparently compressed.
    if ((fits_is_compressed_image(fptr, &status) || m_Statistics.ndim <= 0) && !isCompressed)
    {
        loadCommon(m_Filename);
        qCDebug(KSTARS_FITS) << "Image is compressed. Reloading...";
        return loadFITSImage(buffer, true);
    }

    if (m_Statistics.ndim < 2)
    {
        m_LastError = i18n("1D FITS images are not supported in KStars.");
        qCCritical(KSTARS_FITS) << m_LastError;
        status = 0;
        fits_close_file(fptr, &status);
        fptr = nullptr;
        releaseMemFileBuffer();
        return false;
    }

    switch (m_FITSBITPIX)
    {
        case BYTE_IMG:
            m_Statistics.dataType      = TBYTE;
            m_Statistics.bytesPerPixel = sizeof(uint8_t);
            break;
        case SHORT_IMG:
            // Read SHORT image as USHORT
            m_FITSBITPIX               = USHORT_IMG;
            m_Statistics.dataType      = TUSHORT;
            m_Statistics.bytesPerPixel = sizeof(int16_t);
            break;
        case USHORT_IMG:
            m_Statistics.dataType      = TUSHORT;
            m_Statistics.bytesPerPixel = sizeof(uint16_t);
            break;
        case LONG_IMG:
            // Read LONG image as ULONG
            m_FITSBITPIX               = ULONG_IMG;
            m_Statistics.dataType      = TULONG;
            m_Statistics.bytesPerPixel = sizeof(int32_t);
            break;
        case ULONG_IMG:
            m_Statistics.dataType      = TULONG;
            m_Statistics.bytesPerPixel = sizeof(uint32_t);
            break;
        case FLOAT_IMG:
            m_Statistics.dataType      = TFLOAT;
            m_Statistics.bytesPerPixel = sizeof(float);
            break;
        case LONGLONG_IMG:
            m_Statistics.dataType      = TLONGLONG;
            m_Statistics.bytesPerPixel = sizeof(int64_t);
            break;
        case DOUBLE_IMG:
            m_Statistics.dataType      = TDOUBLE;
            m_Statistics.bytesPerPixel = sizeof(double);
            break;
        default:
            m_LastError = i18n("Bit depth %1 is not supported.", m_FITSBITPIX);
            qCCritical(KSTARS_FITS) << m_LastError;
            return false;
    }

    if (m_Statistics.ndim < 3)
        naxes[2] = 1;

    if (naxes[0] == 0 || naxes[1] == 0)
    {
        m_LastError = i18n("Image has invalid dimensions %1x%2", naxes[0], naxes[1]);
        qCCritical(KSTARS_FITS) << m_LastError;
        status = 0;
        fits_close_file(fptr, &status);
        fptr = nullptr;
        releaseMemFileBuffer();
        return false;
    }

    m_Statistics.width               = naxes[0];
    m_Statistics.height              = naxes[1];
    m_Statistics.samples_per_channel = m_Statistics.width * m_Statistics.height;
    roiCenter.setX(m_Statistics.width / 2);
    roiCenter.setY(m_Statistics.height / 2);
    if(m_Statistics.width % 2)
        roiCenter.setX(roiCenter.x() + 1);
    if(m_Statistics.height % 2)
        roiCenter.setY(roiCenter.y() + 1);

    clearImageBuffers();

    m_Statistics.channels = naxes[2];

    // Channels always set to #1 if we are not required to process 3D Cubes
    // Or if mode is not FITS_NORMAL (guide, focus..etc)
    // Live Stacking doesn't obey the auto3DCube setting as users can select colour options
    // in other ways
    if (m_Mode != FITS_LIVESTACKING)
    {
        if ( (m_Mode != FITS_NORMAL && m_Mode != FITS_CALIBRATE) || !Options::auto3DCube())
            m_Statistics.channels = 1;
    }

    // Statistic keeps per-channel values in fixed 3-element arrays, so a cube
    // with more planes than that can only be handled as a mono image.
    if (naxes[2] > 3)
    {
        qCWarning(KSTARS_FITS) << "FITS cube with" << naxes[2] << "planes, using the first plane only.";
        m_Statistics.channels = 1;
    }

    m_ImageBufferSize = m_Statistics.samples_per_channel * m_Statistics.channels * m_Statistics.bytesPerPixel;
    m_ImageBuffer = new uint8_t[m_ImageBufferSize];
    if (m_ImageBuffer == nullptr)
    {
        qCWarning(KSTARS_FITS) << "FITSData: Not enough memory for image_buffer channel. Requested: "
                               << m_ImageBufferSize << " bytes.";
        clearImageBuffers();
        status = 0;
        fits_close_file(fptr, &status);
        fptr = nullptr;
        releaseMemFileBuffer();
        return false;
    }

    rotCounter     = 0;
    flipHCounter   = 0;
    flipVCounter   = 0;
    long nelements = m_Statistics.samples_per_channel * m_Statistics.channels;

    if (fits_read_img(fptr, m_Statistics.dataType, 1, nelements, nullptr, m_ImageBuffer, &anynull, &status))
    {
        m_LastError = i18n("Error reading image: %1", fitsErrorToString(status));
        return false;
    }

    parseHeader();

    // Get UTC date time
    QVariant value;
    if (getRecordValue("DATE-OBS", value) && value.isValid())
    {
        QDateTime ts = value.toDateTime();
        m_DateTime = KStarsDateTime(ts.date(), ts.time());
    }

    // Only check for debayed IF the original naxes[2] is 1
    // which is for single channels.
    const bool mosaic = naxes[2] == 1 && m_Statistics.channels == 1 && Options::autoDebayer();

    // A frame just captured into memory is only debayered for display: the camera saves the raw data.
    // Keep that from costing more memory than it is worth, see BayerUtils::previewDebayerMode().
    PreviewDebayer previewMode = PreviewDebayer::Full;
    m_SuperpixelPreview = false;
    if (mosaic && !buffer.isEmpty() && (m_Mode == FITS_NORMAL || m_Mode == FITS_CALIBRATE))
    {
        QVariant frameType;
        if (!getRecordValue("FRAME", frameType))
            getRecordValue("IMAGETYP", frameType);
        const double fullDebayerBytes = 2.0 * m_Statistics.samples_per_channel * 3 * m_Statistics.bytesPerPixel;
        const double availableBytes = KSUtils::getAvailableRAM();
        previewMode = BayerUtils::previewDebayerMode(frameType.toString(), fullDebayerBytes, availableBytes);

        if (previewMode == PreviewDebayer::None && !frameType.toString().contains("dark", Qt::CaseInsensitive)
                && !frameType.toString().contains("bias", Qt::CaseInsensitive))
            qCWarning(KSTARS_FITS) << "Not enough memory to debayer the preview, showing the raw frame. Required:"
                                   << KFormat().formatByteSize(fullDebayerBytes) << "Available:"
                                   << KFormat().formatByteSize(availableBytes);
    }

    if (mosaic && previewMode != PreviewDebayer::None && checkDebayerFITS())
    {
        // Save bayer image on disk in case we need to save it later since debayer destorys this data
        if (m_isTemporary && m_TemporaryDataFile.open())
        {
            m_TemporaryDataFile.write(buffer);
            m_TemporaryDataFile.close();
            m_Filename = m_TemporaryDataFile.fileName();
        }

        if (previewMode == PreviewDebayer::Superpixel ? debayerSuperpixel() : debayer())
            calculateStats(false, false);
    }
    else
        calculateStats(false, false);

    // A superpixel preview is half the size of the frame described by its WCS header
    if ((m_Mode == FITS_NORMAL || m_Mode == FITS_ALIGN) && !m_SuperpixelPreview)
        loadWCS();
#if !defined (KSTARS_LITE)
    else if (m_Mode == FITS_LIVESTACKING &&
             m_LiveStackData.alignMethod == StackAlignMethod::PLATE_SOLVE)
        stackSetupWCS();
#endif // !KSTARS_LITE

    starsSearched = false;

    return true;
}

#if !defined (KSTARS_LITE)
bool FITSData::stackLoadImage(QString filename)
{
    QFileInfo info(filename);
    QString extension = info.completeSuffix().toLower();

    if (extension.contains("fit") || extension.contains("fz"))
        return stackLoadFITSImage(filename);
    if (extension.contains("xisf"))
        return stackLoadXISFImage(filename);

    qCDebug(KSTARS_FITS) << QString("File %1 has unknown extension %2. Ignoring...").arg(filename).arg(extension);
    return false;
}

// Load a FITS image temporarily for stacking so no need to setup all the global
// variables required for a "normal" load
bool FITSData::stackLoadFITSImage(QString filename, const bool isCompressed)
{
    int status = 0, anynull = 0;

    // We're done with the previous file now so we can close it, discarding changes
    if (m_Stackfptr != nullptr)
    {
        fits_close_file(m_Stackfptr, &status);
        if (status != 0)
            qCDebug(KSTARS_FITS) << QString("Error %1 closing file %2").arg(fitsErrorToString(status)).arg(filename);
        m_Stackfptr = nullptr;
        releaseStackMemFileBuffer();
        status = 0;
    }

    QFileInfo info(filename);
    QString extension = info.completeSuffix().toLower();

    if (extension.contains(".fz") || isCompressed)
    {
        fpstate fpvar;
        fp_init (&fpvar);
        bool rc = false;

        QString uncompressedFile = QDir::tempPath() + QString("/%1").arg(QUuid::createUuid().toString().remove(
                                       QRegularExpression("[-{}]")));

        m_StackMemFileBuffer = nullptr;
        m_StackMemFileBufferSize = 0;
        m_StackMemFileBufferOwned = true;
        rc = fp_unpack_file_to_fits(filename.toLocal8Bit().data(), &m_Stackfptr, &m_StackMemFileBuffer,
                                    &m_StackMemFileBufferSize, fpvar) == 0;
        if (rc)
            filename = uncompressedFile;
        else
        {
            releaseStackMemFileBuffer();
            qCDebug(KSTARS_FITS) << QString("Failed to unpack compressed fits file %1").arg(filename);
            return false;
        }
    }
    else
    {
        // Use open diskfile as it does not use extended file names which has problems opening
        // files with [ ] or ( ) in their names.
        if (fits_open_diskfile(&m_Stackfptr, filename.toLocal8Bit(), READONLY, &status))
        {
            qCDebug(KSTARS_FITS) << QString("Error %1 opening fits file %2").arg(fitsErrorToString(status)).arg(filename);
            return false;
        }
    }

    if (fits_movabs_hdu(m_Stackfptr, 1, IMAGE_HDU, &status))
    {
        qCDebug(KSTARS_FITS) << QString("Error %1 locating image HDU in %2").arg(fitsErrorToString(status)).arg(filename);
        return false;
    }

    int FITSBITPIX;
    long naxes[3];
    if (fits_get_img_param(m_Stackfptr, 3, &FITSBITPIX, &m_StackStatistics.stats.ndim, naxes, &status))
    {
        qCDebug(KSTARS_FITS) << QString("Error %1 getting image params for %2").arg(fitsErrorToString(status)).arg(filename);
        return false;
    }

    // Reload if it is transparently compressed.
    if ((fits_is_compressed_image(m_Stackfptr, &status) || m_StackStatistics.stats.ndim <= 0) && !isCompressed)
    {
        qCDebug(KSTARS_FITS) << "Image is compressed. Reloading...";
        return stackLoadFITSImage(filename, true);
    }

    if (m_StackStatistics.stats.ndim < 2)
    {
        qCDebug(KSTARS_FITS) << QString("1D FITS image %1 detected. These are not supported").arg(filename);
        return false;
    }

    if (m_StackStatistics.stats.ndim < 3)
        naxes[2] = 1;

    if (naxes[0] == 0 || naxes[1] == 0)
    {
        qCDebug(KSTARS_FITS) << QString("Image %1 has invalid dimensions %2x%3")
                             .arg(filename).arg(naxes[0]).arg(naxes[1]);
        return false;
    }

    // Stacking handles mono and RGB subs only, like stackLoadXISFImage(). The per-channel statistics
    // are kept in fixed 3-element arrays, so a cube with more planes would overrun them.
    if (naxes[2] != 1 && naxes[2] != 3)
    {
        qCDebug(KSTARS_FITS) << QString("Image %1 has %2 planes, it is neither mono nor color. Ignoring...")
                             .arg(filename).arg(naxes[2]);
        return false;
    }

    m_StackStatistics.stats.width               = naxes[0];
    m_StackStatistics.stats.height              = naxes[1];
    m_StackStatistics.stats.channels            = naxes[2];
    m_StackStatistics.stats.samples_per_channel = m_StackStatistics.stats.width * m_StackStatistics.stats.height;

    switch (FITSBITPIX)
    {
        case BYTE_IMG:
            m_StackStatistics.stats.dataType      = TBYTE;
            m_StackStatistics.stats.bytesPerPixel = sizeof(uint8_t);
            m_StackStatistics.cvType              = CV_MAKETYPE(CV_8U, m_StackStatistics.stats.channels);
            break;
        case SHORT_IMG:
            // Process a signed short image as unsigned
            m_StackStatistics.stats.dataType      = TUSHORT;
            m_StackStatistics.stats.bytesPerPixel = sizeof(int16_t);
            m_StackStatistics.cvType              = CV_MAKETYPE(CV_16U, m_StackStatistics.stats.channels);
            break;
        case USHORT_IMG:
            m_StackStatistics.stats.dataType      = TUSHORT;
            m_StackStatistics.stats.bytesPerPixel = sizeof(uint16_t);
            m_StackStatistics.cvType              = CV_MAKETYPE(CV_16U, m_StackStatistics.stats.channels);
            break;
        case LONG_IMG:
            // Process a signed long image as unsigned
            m_StackStatistics.stats.dataType      = TULONG;
            m_StackStatistics.stats.bytesPerPixel = sizeof(int32_t);
            m_StackStatistics.cvType              = -1;
            qCDebug(KSTARS_FITS) << "OpenCV does not support unsigned long datatype";
            return false;
        case ULONG_IMG:
            m_StackStatistics.stats.dataType      = TULONG;
            m_StackStatistics.stats.bytesPerPixel = sizeof(uint32_t);
            m_StackStatistics.cvType              = -1;
            qCDebug(KSTARS_FITS) << "OpenCV does not support unsigned long datatype";
            return false;
        case FLOAT_IMG:
            m_StackStatistics.stats.dataType      = TFLOAT;
            m_StackStatistics.stats.bytesPerPixel = sizeof(float);
            m_StackStatistics.cvType              = CV_MAKETYPE(CV_32F, m_StackStatistics.stats.channels);
            break;
        case LONGLONG_IMG:
            m_StackStatistics.stats.dataType      = TLONGLONG;
            m_StackStatistics.stats.bytesPerPixel = sizeof(int64_t);
            m_StackStatistics.cvType              = -1;
            qCDebug(KSTARS_FITS) << "OpenCV does not support long long datatype";
            return false;
        case DOUBLE_IMG:
            m_StackStatistics.stats.dataType      = TDOUBLE;
            m_StackStatistics.stats.bytesPerPixel = sizeof(double);
            m_StackStatistics.cvType              = CV_MAKETYPE(CV_64F, m_StackStatistics.stats.channels);
            break;
        default:
            m_StackStatistics.cvType              = -1;
            qCDebug(KSTARS_FITS) << QString("File %1 has bit depth %2 This is not supported")
                                 .arg(filename).arg(FITSBITPIX);
            return false;
    }

    uint32_t stackImageBufferSize = m_StackStatistics.stats.samples_per_channel * m_StackStatistics.stats.channels *
                                    m_StackStatistics.stats.bytesPerPixel;
    if (stackImageBufferSize != m_StackImageBufferSize)
    {
        if (m_StackImageBuffer != nullptr)
            delete[] m_StackImageBuffer;
        m_StackImageBuffer = new uint8_t[stackImageBufferSize];

        if (m_StackImageBuffer != nullptr)
            m_StackImageBufferSize = stackImageBufferSize;
        else
        {
            qCDebug(KSTARS_FITS) << "FITSData: Not enough memory for stack_image_buffer channel. Requested: "
                                 << stackImageBufferSize << " bytes.";
            m_StackImageBufferSize = 0;
            return false;
        }
    }

    long nelements = m_StackStatistics.stats.samples_per_channel * m_StackStatistics.stats.channels;
    if (fits_read_img(m_Stackfptr, m_StackStatistics.stats.dataType, 1, nelements, nullptr, m_StackImageBuffer, &anynull,
                      &status))
    {
        qCDebug(KSTARS_FITS) << QString("Error %1 reading image: %2").arg(fitsErrorToString(status)).arg(filename);
        return false;
    }

    if (!parseHeader(true))
    {
        qCDebug(KSTARS_FITS) << QString("Error parsing FITS header in %1").arg(filename);
        return false;
    }

    // Debayer if necessary
    BayerParameters bayerParams = setupBayerParams(true);

    if (naxes[2] == 1 && m_StackStatistics.stats.channels == 1 && Options::autoDebayer() &&
            stackCheckDebayerFITS(bayerParams))
    {
        if (Options::stackDebayerEngine() == static_cast<int>(DebayerEngine::OpenCV))
        {
            if (m_StackStatistics.stats.dataType == TUSHORT)
                debayerCV<uint16_t>(bayerParams, true);
            else if (m_StackStatistics.stats.dataType == TBYTE)
                debayerCV<uint8_t>(bayerParams, true);
            else
                qCDebug(KSTARS_FITS) << QString("Unsupported datatype for openCV debayering: %1")
                                     .arg(m_StackStatistics.stats.dataType);
        }
        else // dc1394 mode
        {
            if (m_StackStatistics.stats.dataType == TUSHORT)
                stackDebayer<uint16_t>(bayerParams);
            else if (m_StackStatistics.stats.dataType == TBYTE)
                stackDebayer<uint8_t>(bayerParams);
            else
                qCDebug(KSTARS_FITS) << QString("Unsupported bit depth for debayering: %1 bytes per pixel")
                                     .arg(m_StackStatistics.stats.bytesPerPixel);
        }
    }
    // In multi-channel mode we on only want single channel images so reject any that aren't
    if (m_StackMultiC && m_StackStatistics.stats.channels != 1)
    {
        qCDebug(KSTARS_FITS) << QString("Image %1 has channels=%2. Inconsistent with multi-channel stack - ignoring...")
                             .arg(filename).arg(naxes[2]);
        return false;
    }
    return true;
}

bool FITSData::stackLoadXISFImage(QString filename)
{
#ifdef HAVE_XISF
    try
    {
        LibXISF::XISFReader xisfReader;
        xisfReader.open(filename.toStdString());

        if (xisfReader.imagesCount() == 0)
        {
            qCDebug(KSTARS_FITS) << QString("File %1 contains no images").arg(filename);
            return false;
        }

        const LibXISF::Image &image = xisfReader.getImage(0);

        m_StackStatistics.stats.width = image.width();
        m_StackStatistics.stats.height = image.height();
        m_StackStatistics.stats.channels = image.channelCount();
        m_StackStatistics.stats.samples_per_channel = m_StackStatistics.stats.width * m_StackStatistics.stats.height;

        // Lets look at the type of image
        LibXISF::Image::ColorSpace cs = image.colorSpace();
        bool mono = (cs == LibXISF::Image::Gray && m_StackStatistics.stats.channels == 1);
        bool color = (cs == LibXISF::Image::RGB && m_StackStatistics.stats.channels == 3);

        // In multi-channel mode we on only want single channel images so reject any that aren't
        if (m_StackMultiC && !mono)
        {
            qCDebug(KSTARS_FITS) << QString("Image %1 is not mono. Inconsistent with multi-channel mode - ignoring...")
                                 .arg(filename);
            return false;
        }

        if (!mono && !color)
        {
            qCDebug(KSTARS_FITS) << QString("Image %1 is neither mono nor color. Ignoring...").arg(filename);
            return false;
        }

        switch (image.sampleFormat())
        {
            case LibXISF::Image::UInt8:
                m_StackStatistics.stats.dataType      = TBYTE;
                m_StackStatistics.stats.bytesPerPixel = sizeof(LibXISF::UInt8);
                m_StackStatistics.cvType              = CV_MAKETYPE(CV_8U, m_StackStatistics.stats.channels);
                break;
            case LibXISF::Image::UInt16:
                m_StackStatistics.stats.dataType      = TUSHORT;
                m_StackStatistics.stats.bytesPerPixel = sizeof(LibXISF::UInt16);
                m_StackStatistics.cvType              = CV_MAKETYPE(CV_16U, m_StackStatistics.stats.channels);
                break;
            case LibXISF::Image::UInt32:
                m_StackStatistics.stats.dataType      = TULONG;
                m_StackStatistics.stats.bytesPerPixel = sizeof(LibXISF::UInt32);
                m_StackStatistics.cvType              = -1;
                qCDebug(KSTARS_FITS) << "OpenCV does not support unsigned long datatype";
                return false;
            case LibXISF::Image::Float32:
                m_StackStatistics.stats.dataType      = TFLOAT;
                m_StackStatistics.stats.bytesPerPixel = sizeof(LibXISF::Float32);
                m_StackStatistics.cvType              = CV_MAKETYPE(CV_32F, m_StackStatistics.stats.channels);
                break;
            case LibXISF::Image::Float64:
                m_StackStatistics.stats.dataType      = TDOUBLE;
                m_StackStatistics.stats.bytesPerPixel = sizeof(LibXISF::Float64);
                m_StackStatistics.cvType              = CV_MAKETYPE(CV_64F, m_StackStatistics.stats.channels);
                break;
            default:
                qCDebug(KSTARS_FITS) << QString("Sample format %1 is not supported")
                                     .arg(LibXISF::Image::sampleFormatString(image.sampleFormat()).c_str());
                return false;
        }

        m_StackHeaderRecords.clear();
        auto &fitsKeywords = image.fitsKeywords();
        for(auto &fitsKeyword : fitsKeywords)
            m_StackHeaderRecords.push_back({QString::fromStdString(fitsKeyword.name),
                                            QString::fromStdString(fitsKeyword.value),
                                            QString::fromStdString(fitsKeyword.comment)});

        // We need to call setupWCSParams to reformat WCS keywords properly
        setupWCSParams(true);

        m_StackImageBufferSize = image.imageDataSize();
        m_StackStatistics.stats.size = m_StackImageBufferSize;
        m_StackImageBuffer = new uint8_t[m_StackImageBufferSize];
        std::memcpy(m_StackImageBuffer, image.imageData(), m_StackImageBufferSize);

        const auto &cfa = image.colorFilterArray();

        if (!cfa.pattern.empty())
        {
            const QString pattern = QString::fromUtf8(cfa.pattern.c_str());

            // CFA images must be treated as single-channel
            m_StackStatistics.stats.channels = 1;

            // Only debayer if image is single-channel CFA
            BayerParameters bayerParams = setupBayerParams(true);
            if (Options::autoDebayer() && stackCheckDebayerXISF(pattern, bayerParams))
            {
                if (Options::stackDebayerEngine() == static_cast<int>(DebayerEngine::OpenCV))
                {
                    if (m_StackStatistics.stats.dataType == TUSHORT)
                        debayerCV<uint16_t>(bayerParams, true);
                    else if (m_StackStatistics.stats.dataType == TBYTE)
                        debayerCV<uint8_t>(bayerParams, true);
                    else
                        qCDebug(KSTARS_FITS) << QString("Unsupported datatype for openCV debayering: %1")
                                             .arg(m_StackStatistics.stats.dataType);
                }
                else // dc1394 mode
                {
                    if (m_StackStatistics.stats.dataType == TUSHORT)
                        stackDebayer<uint16_t>(bayerParams);
                    else if (m_StackStatistics.stats.dataType == TBYTE)
                        stackDebayer<uint8_t>(bayerParams);
                    else
                        qCDebug(KSTARS_FITS) << QString("Unsupported bit depth for debayering: %1 bytes per pixel")
                                             .arg(m_StackStatistics.stats.bytesPerPixel);
                }
            }
        }
    }
    catch (LibXISF::Error &error)
    {
        m_LastError = i18n("XISF file open error: ") + error.what();
        return false;
    }
    return true;
#else
    Q_UNUSED(filename)
    return false;
#endif

}

bool FITSData::stackLoadWCS()
{
    if (m_StackWCSHandle != nullptr)
    {
        wcsvfree(&m_Stacknwcs, &m_StackWCSHandle);
        m_Stacknwcs = 0;
        m_StackWCSHandle = nullptr;
    }

    // Create any WCS params that may be missing
    stackCreateWCSParams();

    // Get the FITS header in a format to do WCS processing...
    // We hold m_StackHeaderRecords with strings without quotes because when writing a FITS
    // header for example, CFITSIO quotes strings automatically. However, here the WCS function
    // wcspih expects strings to be quoted else it fails silently so we must add quotes
    int status = 0, nreject = 0, nkeyrec = 1;
    QByteArray header_str;
    static const QSet<QString> wcsKeysNeedingQuotes = { "CTYPE1", "CTYPE2", "RADECSYS" };

    for (auto &fitsKeyword : m_StackHeaderRecords)
    {
        QByteArray rec;
        rec.append(fitsKeyword.key.leftJustified(8, ' ').toLatin1());
        rec.append("= ");

        QString valueStr = fitsKeyword.value.toString();
        if (wcsKeysNeedingQuotes.contains(fitsKeyword.key))
        {
            // Quote only if not already quoted
            if (!valueStr.startsWith('\'') || !valueStr.endsWith('\''))
                valueStr = '\'' + valueStr + '\'';
        }

        rec.append(valueStr.toLatin1());
        rec.append(" / ");
        rec.append(fitsKeyword.comment.toLatin1());
        header_str.append(rec.leftJustified(80, ' ', true));
        nkeyrec++;
    }

    header_str.append(QByteArray("END").leftJustified(80));

    // Do the WCS processing...
    if ((status = wcspih(header_str.data(), nkeyrec, WCSHDR_all, 0, &nreject, &m_Stacknwcs, &m_StackWCSHandle)) != 0)
    {
        wcsvfree(&m_Stacknwcs, &m_StackWCSHandle);
        m_StackWCSHandle = nullptr;
        m_Stacknwcs = 0;
        qCDebug(KSTARS_FITS) << QString("Error %1 getting WCS header")
                             .arg(fitsErrorToString(status));
        return false;
    }

    if (m_StackWCSHandle == nullptr)
    {
        qCDebug(KSTARS_FITS) << QString("No world coordinate systems found");
        return false;
    }

    cdfix(m_StackWCSHandle);
    if ((status = wcsset(m_StackWCSHandle)) != 0)
    {
        wcsvfree(&m_Stacknwcs, &m_StackWCSHandle);
        m_StackWCSHandle = nullptr;
        m_Stacknwcs = 0;
        qCDebug(KSTARS_FITS) << QString("wcsset error %1").arg(wcs_errmsg[status]);
        return false;
    }

    // FIXME: wcspih() above goes through EVEN if no WCS is present, so we're adding this to
    // return for now. A raw, never-plate-solved sub must be rejected here or wcslib's
    // fill-in 3600"/pixel scale gets fed to the plate solver, guaranteeing every solve fails.
    // Checked only after wcsset(), which is what turns a CDi_ja header - what every solved
    // sub actually carries - into a matrix wcsHasPlateSolution() can read; checking before it
    // rejected every genuinely solved sub, since CDELTia is still at its 1.0 default then.
    if (!wcsHasPlateSolution(m_StackWCSHandle))
    {
        wcsvfree(&m_Stacknwcs, &m_StackWCSHandle);
        m_StackWCSHandle = nullptr;
        m_Stacknwcs = 0;
        qCDebug(KSTARS_FITS) << QString("No world coordinate systems found (check)");
        return false;
    }
    return true;
}

// Check that we have all the WCS keywords we need - otherwise create them
// Indi should set these up normally but if stacking subs from elsewhere these may be omitted
void FITSData::stackCreateWCSParams()
{
    // The pixel scale/rotation half of a WCS may be expressed either as CDELT1/CDELT2 (+ an
    // optional PC matrix) or as a CD matrix (CD1_1/CD1_2/CD2_1/CD2_2) - both are valid FITS WCS
    // conventions and wcslib's cdfix() (called from stackLoadWCS()) normalizes either into the
    // same internal form, so a CD matrix must count as satisfying this requirement too. Treating
    // it as missing just because CDELT1/CDELT2 aren't present would synthesize a placeholder WCS
    // on top of what's already a perfectly good, previously-solved one.
    const QSet<QString> requiredKeys = { "CTYPE1", "CTYPE2", "CRVAL1", "CRVAL2", "CRPIX1", "CRPIX2" };
    const QSet<QString> cdMatrixKeys = { "CD1_1", "CD1_2", "CD2_1", "CD2_2" };

    QSet<QString> found;
    for (auto &fitsKeyword : m_StackHeaderRecords)
    {
        if (requiredKeys.contains(fitsKeyword.key) || cdMatrixKeys.contains(fitsKeyword.key)
                || fitsKeyword.key == "CDELT1" || fitsKeyword.key == "CDELT2")
            found.insert(fitsKeyword.key);
    }

    const bool hasCore = found.contains(requiredKeys);
    const bool hasScale = (found.contains("CDELT1") && found.contains("CDELT2")) || found.contains(cdMatrixKeys);

    if (!hasCore || !hasScale)
        setupWCSParams(true);
}
#endif // !KSTARS_LITE

bool FITSData::loadXISFImage(const QByteArray &buffer)
{
    m_HistogramConstructed = false;
    clearImageBuffers();

#ifdef HAVE_XISF
    try
    {
        LibXISF::XISFReader xisfReader;
        if (buffer.isEmpty())
        {
            xisfReader.open(m_Filename.toStdString());
        }
        else
        {
            LibXISF::ByteArray byteArray(buffer.constData(), buffer.size());
            xisfReader.open(byteArray);
        }

        if (xisfReader.imagesCount() == 0)
        {
            m_LastError = i18n("File contain no images");
            return false;
        }

        const LibXISF::Image &image = xisfReader.getImage(0);

        switch (image.sampleFormat())
        {
            case LibXISF::Image::UInt8:
                m_Statistics.dataType = TBYTE;
                m_Statistics.bytesPerPixel = sizeof(LibXISF::UInt8);
                m_FITSBITPIX = TBYTE;
                break;
            case LibXISF::Image::UInt16:
                m_Statistics.dataType = TUSHORT;
                m_Statistics.bytesPerPixel = sizeof(LibXISF::UInt16);
                m_FITSBITPIX = TUSHORT;
                break;
            case LibXISF::Image::UInt32:
                m_Statistics.dataType = TULONG;
                m_Statistics.bytesPerPixel = sizeof(LibXISF::UInt32);
                m_FITSBITPIX = TULONG;
                break;
            case LibXISF::Image::Float32:
                m_Statistics.dataType = TFLOAT;
                m_Statistics.bytesPerPixel = sizeof(LibXISF::Float32);
                m_FITSBITPIX = TFLOAT;
                break;
            default:
                m_LastError = i18n("Sample format %1 is not supported.", LibXISF::Image::sampleFormatString(image.sampleFormat()).c_str());
                qCCritical(KSTARS_FITS) << m_LastError;
                return false;
        }

        m_Statistics.width = image.width();
        m_Statistics.height = image.height();
        m_Statistics.samples_per_channel = m_Statistics.width * m_Statistics.height;
        m_Statistics.channels = image.channelCount();
        // Statistic keeps per-channel values in fixed 3-element arrays, so an image
        // with more channels than that can only be handled as a mono image.
        if (image.channelCount() > 3)
        {
            qCWarning(KSTARS_FITS) << "XISF image with" << image.channelCount()
                                   << "channels, using the first channel only.";
            m_Statistics.channels = 1;
        }
        m_Statistics.size = buffer.size();
        roiCenter.setX(m_Statistics.width / 2);
        roiCenter.setY(m_Statistics.height / 2);
        if(m_Statistics.width % 2)
            roiCenter.setX(roiCenter.x() + 1);
        if(m_Statistics.height % 2)
            roiCenter.setY(roiCenter.y() + 1);

        m_HeaderRecords.clear();
        auto &fitsKeywords = image.fitsKeywords();
        for(auto &fitsKeyword : fitsKeywords)
            m_HeaderRecords.push_back({QString::fromStdString(fitsKeyword.name),
                                       QString::fromStdString(fitsKeyword.value),
                                       QString::fromStdString(fitsKeyword.comment)});

        setupWCSParams();

        // Only keep the channels in use, so the buffer matches the image geometry again when it is saved
        const size_t usedSize = static_cast<size_t>(m_Statistics.samples_per_channel) * m_Statistics.channels *
                                m_Statistics.bytesPerPixel;
        m_ImageBufferSize = std::min<size_t>(image.imageDataSize(), usedSize);
        m_ImageBuffer = new uint8_t[m_ImageBufferSize];
        std::memcpy(m_ImageBuffer, image.imageData(), m_ImageBufferSize);

        // Debayer if required
        const auto &cfa = image.colorFilterArray();
        if (!cfa.pattern.empty())
        {
            const QString pattern = QString::fromUtf8(cfa.pattern.c_str());

            // CFA images must be treated as single-channel
            m_Statistics.channels = 1;

            // Only debayer if image is single-channel CFA
            if (Options::autoDebayer() && checkDebayerXISF(pattern))
            {
                // Save raw CFA image if temporary, same as FITS
                if (m_isTemporary && m_TemporaryDataFile.open())
                {
                    m_TemporaryDataFile.write(buffer);
                    m_TemporaryDataFile.close();
                    m_Filename = m_TemporaryDataFile.fileName();
                }
                debayer();
            }
        }
        calculateStats(false, false);
        loadWCS();
    }
    catch (LibXISF::Error &error)
    {
        m_LastError = i18n("XISF file open error: ") + error.what();
        return false;
    }
    return true;
#else
    Q_UNUSED(buffer)
    return false;
#endif

}

bool FITSData::saveXISFImage(const QString &newFilename)
{
#ifdef HAVE_XISF
    try
    {
        LibXISF::XISFWriter xisfWriter;
        LibXISF::Image image;
        image.setGeometry(m_Statistics.width, m_Statistics.height, m_Statistics.channels);
        if (m_Statistics.channels > 1)
            image.setColorSpace(LibXISF::Image::RGB);

        bool scaleRequired = false;
        switch (m_FITSBITPIX)
        {
            case BYTE_IMG:
                image.setSampleFormat(LibXISF::Image::UInt8);
                break;
            case USHORT_IMG:
                image.setSampleFormat(LibXISF::Image::UInt16);
                break;
            case ULONG_IMG:
                image.setSampleFormat(LibXISF::Image::UInt32);
                break;
            case FLOAT_IMG:
                image.setSampleFormat(LibXISF::Image::Float32);
                if (m_Mode == FITS_LIVESTACKING)
                    scaleRequired = true;
                break;
            default:
                m_LastError = i18n("Bit depth %1 is not supported.", m_FITSBITPIX);
                qCCritical(KSTARS_FITS) << m_LastError;
                return false;
        }

        std::memcpy(image.imageData(), m_ImageBuffer, m_ImageBufferSize);
        for (auto &fitsKeyword : m_HeaderRecords)
            image.addFITSKeyword({fitsKeyword.key.toUtf8().data(), fitsKeyword.value.toString().toUtf8().data(), fitsKeyword.comment.toUtf8().data()});

        if (scaleRequired)
        {
            // The convention for XISF float data is that it's normalised 0 - 1.0
            // Normalization on the XISF copy, not the stack buffer
            float* xisfPixels = reinterpret_cast<float*>(image.imageData());

            size_t totalSamples = static_cast<size_t>(m_Statistics.samples_per_channel) * m_Statistics.channels;

            // Determine scaling factor
            float scaleFactor;
            if (m_StackStatistics.stats.bytesPerPixel == 2)
                scaleFactor = 65535.0f;
            else if (m_StackStatistics.stats.bytesPerPixel == 1)
                scaleFactor = 255.0f;
            else
                scaleFactor = 1.0f;

            for (int i = 0; i < m_Statistics.channels; i++)
                scaleFactor = std::max(scaleFactor, static_cast<float>(m_Statistics.max[i]));

            for (size_t i = 0; i < totalSamples; i++)
                xisfPixels[i] /= scaleFactor;
        }
        xisfWriter.writeImage(image);
        xisfWriter.save(newFilename.toStdString());
        m_Filename = newFilename;
    }
    catch (LibXISF::Error &err)
    {
        m_LastError = i18n("Error saving XISF image") + err.what();
        return false;
    }
    return true;
#else
    Q_UNUSED(newFilename)
    return false;
#endif
}

bool FITSData::loadCanonicalImage(const QByteArray &buffer)
{
    QImage imageFromFile;
    if (!buffer.isEmpty())
    {
        if(!imageFromFile.loadFromData(reinterpret_cast<const uint8_t * >(buffer.data()), buffer.size()))
        {
            qCCritical(KSTARS_FITS) << "Failed to open image.";
            return false;
        }

        m_Statistics.size = buffer.size();
    }
    else
    {
        if(!imageFromFile.load(m_Filename.toLocal8Bit()))
        {
            qCCritical(KSTARS_FITS) << "Failed to open image.";
            return false;
        }

        m_Statistics.size = QFileInfo(m_Filename).size();
    }

    //imageFromFile = imageFromFile.convertToFormat(QImage::Format_RGB32);

    // Note: This will need to be changed.  I think QT only loads 8 bpp images.
    // Also the depth method gives the total bits per pixel in the image not just the bits per
    // pixel in each channel.
    m_FITSBITPIX = BYTE_IMG;
    switch (m_FITSBITPIX)
    {
        case BYTE_IMG:
            m_Statistics.dataType      = TBYTE;
            m_Statistics.bytesPerPixel = sizeof(uint8_t);
            break;
        case SHORT_IMG:
            // Read SHORT image as USHORT
            m_Statistics.dataType      = TUSHORT;
            m_Statistics.bytesPerPixel = sizeof(int16_t);
            break;
        case USHORT_IMG:
            m_Statistics.dataType      = TUSHORT;
            m_Statistics.bytesPerPixel = sizeof(uint16_t);
            break;
        case LONG_IMG:
            // Read LONG image as ULONG
            m_Statistics.dataType      = TULONG;
            m_Statistics.bytesPerPixel = sizeof(int32_t);
            break;
        case ULONG_IMG:
            m_Statistics.dataType      = TULONG;
            m_Statistics.bytesPerPixel = sizeof(uint32_t);
            break;
        case FLOAT_IMG:
            m_Statistics.dataType      = TFLOAT;
            m_Statistics.bytesPerPixel = sizeof(float);
            break;
        case LONGLONG_IMG:
            m_Statistics.dataType      = TLONGLONG;
            m_Statistics.bytesPerPixel = sizeof(int64_t);
            break;
        case DOUBLE_IMG:
            m_Statistics.dataType      = TDOUBLE;
            m_Statistics.bytesPerPixel = sizeof(double);
            break;
        default:
            m_LastError = QString("Bit depth %1 is not supported.").arg(m_FITSBITPIX);
            qCCritical(KSTARS_FITS) << m_LastError;
            return false;
    }

    m_Statistics.width = static_cast<uint16_t>(imageFromFile.width());
    m_Statistics.height = static_cast<uint16_t>(imageFromFile.height());
    m_Statistics.channels = imageFromFile.format() == QImage::Format_Grayscale8 ? 1 : 3;
    m_Statistics.samples_per_channel = m_Statistics.width * m_Statistics.height;
    clearImageBuffers();
    m_ImageBufferSize = m_Statistics.samples_per_channel * m_Statistics.channels * static_cast<uint16_t>
                        (m_Statistics.bytesPerPixel);
    m_ImageBuffer = new uint8_t[m_ImageBufferSize];
    if (m_ImageBuffer == nullptr)
    {
        m_LastError = i18n("FITSData: Not enough memory for image_buffer channel. Requested: %1 bytes ", m_ImageBufferSize);
        qCCritical(KSTARS_FITS) << m_LastError;
        clearImageBuffers();
        return false;
    }

    if (m_Statistics.channels == 1)
    {
        memcpy(m_ImageBuffer, imageFromFile.bits(), m_ImageBufferSize);
    }
    else
    {

        auto debayered_buffer = reinterpret_cast<uint8_t *>(m_ImageBuffer);
        auto * original_bayered_buffer = reinterpret_cast<uint8_t *>(imageFromFile.bits());

        // Data in RGBA, with bytes in the order of B,G,R we need to copy them into 3 layers for FITS
        uint8_t * rBuff = debayered_buffer;
        uint8_t * gBuff = debayered_buffer + (m_Statistics.width * m_Statistics.height);
        uint8_t * bBuff = debayered_buffer + (m_Statistics.width * m_Statistics.height * 2);

        int imax = m_Statistics.samples_per_channel * 4 - 4;
        for (int i = 0; i <= imax; i += 4)
        {
            *rBuff++ = original_bayered_buffer[i + 2];
            *gBuff++ = original_bayered_buffer[i + 1];
            *bBuff++ = original_bayered_buffer[i + 0];
        }
    }

    m_HeaderRecords.clear();
    setupWCSParams();

    calculateStats(false, false);
    loadWCS();
    return true;
}

bool FITSData::loadRAWImage(const QByteArray &buffer)
{
#if !defined(KSTARS_LITE) && !defined(HAVE_LIBRAW)
    m_LastError = i18n("Unable to find dcraw and cjpeg. Please install the required tools to convert CR2/NEF to JPEG.");
    return false;
#else

    int ret = 0;
    // Creation of image processing object
    LibRaw RawProcessor;

    // Let us open the file/buffer
    if (buffer.isEmpty())
    {
        // Open file
        if ((ret = RawProcessor.open_file(m_Filename.toLocal8Bit().constData())) != LIBRAW_SUCCESS)
        {
            m_LastError = i18n("Cannot open file %1: %2", m_Filename, libraw_strerror(ret));
            RawProcessor.recycle();
            return false;
        }

        m_Statistics.size = QFileInfo(m_Filename).size();
    }
    // Open Buffer
    else
    {
        if ((ret = RawProcessor.open_buffer(const_cast<void *>(reinterpret_cast<const void *>(buffer.data())),
                                            buffer.size())) != LIBRAW_SUCCESS)
        {
            m_LastError = i18n("Cannot open buffer: %1", libraw_strerror(ret));
            RawProcessor.recycle();
            return false;
        }

        m_Statistics.size = buffer.size();
    }

    // Let us unpack the thumbnail
    if ((ret = RawProcessor.unpack()) != LIBRAW_SUCCESS)
    {
        m_LastError = i18n("Cannot unpack_thumb: %1", libraw_strerror(ret));
        RawProcessor.recycle();
        return false;
    }

    if ((ret = RawProcessor.dcraw_process()) != LIBRAW_SUCCESS)
    {
        m_LastError = i18n("Cannot dcraw_process: %1", libraw_strerror(ret));
        RawProcessor.recycle();
        return false;
    }

    libraw_processed_image_t *image = RawProcessor.dcraw_make_mem_image(&ret);
    if (ret != LIBRAW_SUCCESS)
    {
        m_LastError = i18n("Cannot load to memory: %1", libraw_strerror(ret));
        RawProcessor.recycle();
        return false;
    }

    RawProcessor.recycle();

    m_Statistics.bytesPerPixel = image->bits / 8;
    // We only support two types now
    if (m_Statistics.bytesPerPixel == 1)
        m_Statistics.dataType = TBYTE;
    else
        m_Statistics.dataType = TUSHORT;
    m_Statistics.width = image->width;
    m_Statistics.height = image->height;
    m_Statistics.channels = image->colors;
    m_Statistics.samples_per_channel = m_Statistics.width * m_Statistics.height;
    clearImageBuffers();
    m_ImageBufferSize = m_Statistics.samples_per_channel * m_Statistics.channels * m_Statistics.bytesPerPixel;
    m_ImageBuffer = new uint8_t[m_ImageBufferSize];
    if (m_ImageBuffer == nullptr)
    {
        m_LastError = i18n("FITSData: Not enough memory for image_buffer channel. Requested: %1 bytes ", m_ImageBufferSize);
        qCCritical(KSTARS_FITS) << m_LastError;
        libraw_dcraw_clear_mem(image);
        clearImageBuffers();
        return false;
    }

    auto destination_buffer = reinterpret_cast<uint8_t *>(m_ImageBuffer);
    auto source_buffer = reinterpret_cast<uint8_t *>(image->data);

    // For mono, we memcpy directly
    if (image->colors == 1)
    {
        memcpy(destination_buffer, source_buffer, m_ImageBufferSize);
    }
    else
    {
        // Data in RGB24, with bytes in the order of R,G,B. We copy them copy them into 3 layers for FITS
        uint8_t * rBuff = destination_buffer;
        uint8_t * gBuff = destination_buffer + (m_Statistics.width * m_Statistics.height);
        uint8_t * bBuff = destination_buffer + (m_Statistics.width * m_Statistics.height * 2);

        int imax = m_Statistics.samples_per_channel * 3 - 3;
        for (int i = 0; i <= imax; i += 3)
        {
            *rBuff++ = source_buffer[i + 0];
            *gBuff++ = source_buffer[i + 1];
            *bBuff++ = source_buffer[i + 2];
        }
    }
    libraw_dcraw_clear_mem(image);

    m_HeaderRecords.clear();
    setupWCSParams();

    calculateStats(false, false);
    loadWCS();
    return true;
#endif
}

bool FITSData::saveImage(const QString &newFilename)
{
    if (newFilename == m_Filename)
        return true;

    const QString ext = QFileInfo(newFilename).suffix();

    if (ext == "jpg" || ext == "png")
    {
        double min, max;
        QImage fitsImage = FITSToImage(newFilename);
        getMinMax(&min, &max);

        if (min == max)
        {
            fitsImage.fill(Qt::white);
        }
        else if (channels() == 1)
        {
            fitsImage = QImage(width(), height(), QImage::Format_Indexed8);

            fitsImage.setColorCount(256);
            for (int i = 0; i < 256; i++)
                fitsImage.setColor(i, qRgb(i, i, i));
        }
        else
        {
            fitsImage = QImage(width(), height(), QImage::Format_RGB32);
        }

        double dataMin = m_Statistics.mean[0] - m_Statistics.stddev[0];
        double dataMax = m_Statistics.mean[0] + m_Statistics.stddev[0] * 3;

        double bscale = 255. / (dataMax - dataMin);
        double bzero  = (-dataMin) * (255. / (dataMax - dataMin));

        // Long way to do this since we do not want to use templated functions here
        switch (m_Statistics.dataType)
        {
            case TBYTE:
                convertToQImage<uint8_t>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            case TSHORT:
                convertToQImage<int16_t>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            case TUSHORT:
                convertToQImage<uint16_t>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            case TLONG:
                convertToQImage<int32_t>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            case TULONG:
                convertToQImage<uint32_t>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            case TFLOAT:
                convertToQImage<float>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            case TLONGLONG:
                convertToQImage<int64_t>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            case TDOUBLE:
                convertToQImage<double>(dataMin, dataMax, bscale, bzero, fitsImage);
                break;

            default:
                break;
        }

        fitsImage.save(newFilename, ext.toLatin1().constData());

        m_Filename = newFilename;
        qCInfo(KSTARS_FITS) << "Saved image file:" << m_Filename;
        return true;
    }

    if (m_isCompressed)
    {
        m_LastError = i18n("Saving compressed files is not supported.");
        return false;
    }

    int status = 0;
    long nelements;
    fitsfile * new_fptr = nullptr;

    if (ext == "xisf")
    {
        if(fptr)
        {
            fits_close_file(fptr, &status);
            fptr = nullptr;
        }
        rotCounter = flipHCounter = flipVCounter = 0;
        return saveXISFImage(newFilename);
    }

    //    if (HasDebayer && m_Filename.isEmpty() == false)
    //    {
    //        fits_flush_file(fptr, &status);
    //        /* close current file */
    //        if (fits_close_file(fptr, &status))
    //        {
    //            recordLastError(status);
    //            return status;
    //        }

    //        // Skip "!" in the beginning of the new file name
    //        QString finalFileName(newFilename);

    //        finalFileName.remove('!');

    //        // Remove first otherwise copy will fail below if file exists
    //        QFile::remove(finalFileName);

    //        if (!QFile::copy(m_Filename, finalFileName))
    //        {
    //            qCCritical(KSTARS_FITS()) << "FITS: Failed to copy " << m_Filename << " to " << finalFileName;
    //            fptr = nullptr;
    //            return false;
    //        }

    //        m_Filename = finalFileName;

    //        // Use open diskfile as it does not use extended file names which has problems opening
    //        // files with [ ] or ( ) in their names.
    //        fits_open_diskfile(&fptr, m_Filename.toLocal8Bit(), READONLY, &status);
    //        fits_movabs_hdu(fptr, 1, IMAGE_HDU, &status);

    //        return true;
    //    }

    // Read the image back into buffer in case we debyayed
    nelements = m_Statistics.samples_per_channel * m_Statistics.channels;

    /* Create a new file, overwriting existing.
     * Use a local new_fptr so that fptr is not modified until we are sure the
     * new file has been created successfully.  This preserves the original code
     * style and keeps FITSData in a fully usable state on any failure path
     * (e.g. directory missing, sandbox restriction, disk full). */
    if (fits_create_file(&new_fptr, QString("!%1").arg(newFilename).toLocal8Bit(), &status))
    {
        m_LastError = i18n("Failed to create file: %1", fitsErrorToString(status));
        // fptr is unchanged — FITSData stays fully usable after a failed save.
        return false;
    }

    status = 0;

    /* New file created successfully — release the old handle and switch over. */
    if (fptr)
    {
        int closeStatus = 0;
        fits_close_file(fptr, &closeStatus);
    }
    fptr = new_fptr;

    // Create image
    long naxis = m_Statistics.channels == 1 ? 2 : 3;
    long naxes[3] = {m_Statistics.width, m_Statistics.height, naxis};

    // JM 2020-12-28: Here we to use bitpix values
    if (fits_create_img(fptr, m_FITSBITPIX, naxis, naxes, &status))
    {
        m_LastError = i18n("Failed to create image: %1", fitsErrorToString(status));
        return false;
    }

    /* Write keywords */

    // Minimum
    if (fits_update_key(fptr, TDOUBLE, "DATAMIN", &(m_Statistics.min), "Minimum value", &status))
    {
        m_LastError = i18n("Failed to update key: %1", fitsErrorToString(status));
        return false;
    }

    // Maximum
    if (fits_update_key(fptr, TDOUBLE, "DATAMAX", &(m_Statistics.max), "Maximum value", &status))
    {
        m_LastError = i18n("Failed to update key: %1", fitsErrorToString(status));
        return false;
    }

    // KStars Min, for 3 channels
    fits_write_key(fptr, TDOUBLE, "MIN1", &m_Statistics.min[0], "Min Channel 1", &status);
    if (channels() > 1)
    {
        fits_write_key(fptr, TDOUBLE, "MIN2", &m_Statistics.min[1], "Min Channel 2", &status);
        fits_write_key(fptr, TDOUBLE, "MIN3", &m_Statistics.min[2], "Min Channel 3", &status);
    }

    // KStars max, for 3 channels
    fits_write_key(fptr, TDOUBLE, "MAX1", &m_Statistics.max[0], "Max Channel 1", &status);
    if (channels() > 1)
    {
        fits_write_key(fptr, TDOUBLE, "MAX2", &m_Statistics.max[1], "Max Channel 2", &status);
        fits_write_key(fptr, TDOUBLE, "MAX3", &m_Statistics.max[2], "Max Channel 3", &status);
    }

    // Mean
    if (m_Statistics.mean[0] > 0)
    {
        fits_write_key(fptr, TDOUBLE, "MEAN1", &m_Statistics.mean[0], "Mean Channel 1", &status);
        if (channels() > 1)
        {
            fits_write_key(fptr, TDOUBLE, "MEAN2", &m_Statistics.mean[1], "Mean Channel 2", &status);
            fits_write_key(fptr, TDOUBLE, "MEAN3", &m_Statistics.mean[2], "Mean Channel 3", &status);
        }
    }

    // Median
    if (m_Statistics.median[0] > 0)
    {
        fits_write_key(fptr, TDOUBLE, "MEDIAN1", &m_Statistics.median[0], "Median Channel 1", &status);
        if (channels() > 1)
        {
            fits_write_key(fptr, TDOUBLE, "MEDIAN2", &m_Statistics.median[1], "Median Channel 2", &status);
            fits_write_key(fptr, TDOUBLE, "MEDIAN3", &m_Statistics.median[2], "Median Channel 3", &status);
        }
    }

    // Standard Deviation
    if (m_Statistics.stddev[0] > 0)
    {
        fits_write_key(fptr, TDOUBLE, "STDDEV1", &m_Statistics.stddev[0], "Standard Deviation Channel 1", &status);
        if (channels() > 1)
        {
            fits_write_key(fptr, TDOUBLE, "STDDEV2", &m_Statistics.stddev[1], "Standard Deviation Channel 2", &status);
            fits_write_key(fptr, TDOUBLE, "STDDEV3", &m_Statistics.stddev[2], "Standard Deviation Channel 3", &status);
        }
    }

    // Skip first 10 standard records and copy the rest.
    for (int i = 10; i < m_HeaderRecords.count(); i++)
    {
        QString key = m_HeaderRecords[i].key;
        // Keep the Latin-1 bytes alive while fits_write_key() reads the comment
        const QByteArray commentBytes = m_HeaderRecords[i].comment.toLatin1();
        const char *comment = commentBytes.constData();
        QVariant value = m_HeaderRecords[i].value;

        // Handle common WCS numeric keywords explicitly to ensure they are saved correctly -
        // records are held as strings, so a keyword missing from this list is written as a
        // string-valued one that no WCS parser will accept. The CDi_ja matrix belongs here
        // too: it is what updateWCSMatrixRecords() writes the scale/rotation as.
        if (key == "CRPIX1" || key == "CRPIX2" ||
                key == "CRVAL1" || key == "CRVAL2" ||
                key == "CDELT1" || key == "CDELT2" ||
                key == "CROTA1" || key == "CROTA2" ||
                key == "CD1_1" || key == "CD1_2" ||
                key == "CD2_1" || key == "CD2_2")
        {
            double number = value.toDouble();
            fits_write_key(fptr, TDOUBLE, key.toLatin1().constData(), &number, comment, &status);
        }
        else
        {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            switch (value.typeId())
            {
                case QMetaType::Int:
                {
                    int number = value.toInt();
                    fits_write_key(fptr, TINT, key.toLatin1().constData(), &number, comment, &status);
                }
                break;

                case QMetaType::Double:
                {
                    double number = value.toDouble();
                    fits_write_key(fptr, TDOUBLE, key.toLatin1().constData(), &number, comment, &status);
                }
                break;

                case QMetaType::QString:
                default:
                {
                    char valueBuffer[256] = {0};
                    strncpy(valueBuffer, value.toString().toLatin1().constData(), 256 - 1);
                    fits_write_key(fptr, TSTRING, key.toLatin1().constData(), valueBuffer, comment, &status);
                }
            }
#else
            switch (value.type())
            {
                case QVariant::Int:
                {
                    int number = value.toInt();
                    fits_write_key(fptr, TINT, key.toLatin1().constData(), &number, comment, &status);
                }
                break;

                case QVariant::Double:
                {
                    double number = value.toDouble();
                    fits_write_key(fptr, TDOUBLE, key.toLatin1().constData(), &number, comment, &status);
                }
                break;

                case QVariant::String:
                default:
                {
                    char valueBuffer[256] = {0};
                    strncpy(valueBuffer, value.toString().toLatin1().constData(), 256 - 1);
                    fits_write_key(fptr, TSTRING, key.toLatin1().constData(), valueBuffer, comment, &status);
                }
            }
#endif
        }
    }

    // ISO Date
    if (fits_write_date(fptr, &status))
    {
        m_LastError = i18n("Failed to update date: %1", fitsErrorToString(status));
        return false;
    }

    QString history =
        QString("Modified by KStars on %1").arg(QDateTime::currentDateTime().toString("yyyy-MM-ddThh:mm:ss"));
    // History
    if (fits_write_history(fptr, history.toLatin1(), &status))
    {
        m_LastError = i18n("Failed to update history: %1", fitsErrorToString(status));
        return false;
    }

    int rot = 0, mirror = 0;
    if (rotCounter > 0)
    {
        rot = (90 * rotCounter) % 360;
        if (rot < 0)
            rot += 360;
    }
    if (flipHCounter % 2 != 0 || flipVCounter % 2 != 0)
        mirror = 1;

    if ((rot != 0) || (mirror != 0))
        rotWCSFITS(rot, mirror);

    rotCounter = flipHCounter = flipVCounter = 0;

    // Here we need to use the actual data type
    if (fits_write_img(fptr, m_Statistics.dataType, 1, nelements, m_ImageBuffer, &status))
    {
        m_LastError = i18n("Failed to write image: %1", fitsErrorToString(status));
        return false;
    }

    m_Filename = newFilename;

    fits_flush_file(fptr, &status);

    qCInfo(KSTARS_FITS) << "Saved FITS file:" << m_Filename;

    return true;
}

void FITSData::clearImageBuffers()
{
    delete[] m_ImageBuffer;
    m_ImageBuffer = nullptr;
    if(m_ImageRoiBuffer != nullptr )
    {
        delete[] m_ImageRoiBuffer;
        m_ImageRoiBuffer = nullptr;

    }
    //m_BayerBuffer = nullptr;
}

void FITSData::makeRoiBuffer(QRect roi)
{
    if (!roi.isValid())
        return;

    uint32_t channelSize = roi.height() * roi.width();
    if(channelSize  > m_Statistics.samples_per_channel || channelSize == 1)
    {
        return;
    }
    if(m_ImageRoiBuffer != nullptr )
    {
        delete[] m_ImageRoiBuffer;
        m_ImageRoiBuffer = nullptr;
    }
    int xoffset = roi.topLeft().x() - 1;
    int yoffset = roi.topLeft().y() - 1;
    uint32_t bpp = m_Statistics.bytesPerPixel;
    m_ImageRoiBuffer = new uint8_t[roi.height()*roi.width()*m_Statistics.channels * m_Statistics.bytesPerPixel]();
    for(int n = 0 ; n < m_Statistics.channels ; n++)
    {
        for(int i = 0; i < roi.height(); i++)
        {
            size_t i1 = n * channelSize * bpp +  i * roi.width() * bpp;
            size_t i2 = n * m_Statistics.samples_per_channel * bpp + (yoffset + i) * width() * bpp + xoffset * bpp;
            memcpy(&m_ImageRoiBuffer[i1],
                   &m_ImageBuffer[i2],
                   roi.width() * bpp);
        }

    }
    memcpy(&m_ROIStatistics, &m_Statistics, sizeof(FITSImage::Statistic));
    m_ROIStatistics.samples_per_channel = roi.height() * roi.width();
    m_ROIStatistics.width = roi.width();
    m_ROIStatistics.height = roi.height();
    calculateStats(false, true);
}

void FITSData::setupWCSParams(const bool stack)
{
    FITSImage::Solution solution;
    if (parseSolution(solution, stack))
    {
        const bool eastToTheRight = solution.parity == FITSImage::POSITIVE ? false : true;
        updateWCSHeaderData(solution.orientation, solution.ra, solution.dec, solution.pixscale, eastToTheRight, stack);

        QVariant value;
        bool validObservationDate = false;

        if (getRecordValue("DATE-OBS", value, stack))
        {
            QString tsString(value.toString());
            tsString = tsString.remove('\'').trimmed();
            // Add Zulu time to indicate UTC
            tsString += "Z";

            QDateTime ts = QDateTime::fromString(tsString, Qt::ISODate);

            if (ts.isValid())
            {
                validObservationDate = true;
                m_DateTime = KStarsDateTime(ts.date(), ts.time());
            }
        }

        // Set to current datetime if no valid observation datetime. Not 100% accurate but close enough in most cases
        if (!validObservationDate)
            m_DateTime = KStarsDateTime::currentDateTimeUtc();
    }
}

void FITSData::calculateStats(bool refresh, bool roi)
{
    // Calculate min max
    if(roi == false)
    {
        calculateMinMax(refresh);
        calculateMedian(refresh);

        // Try to read mean/median/stddev if in file
        if (refresh == false && fptr)
        {
            int status = 0;
            int nfound = 0;
            if (fits_read_key_dbl(fptr, "MEAN1", &m_Statistics.mean[0], nullptr, &status) == 0)
                nfound++;
            // NB. These could fail if missing, which is OK.
            fits_read_key_dbl(fptr, "MEAN2", & m_Statistics.mean[1], nullptr, &status);
            fits_read_key_dbl(fptr, "MEAN3", &m_Statistics.mean[2], nullptr, &status);

            status = 0;
            if (fits_read_key_dbl(fptr, "STDDEV1", &m_Statistics.stddev[0], nullptr, &status) == 0)
                nfound++;
            // NB. These could fail if missing, which is OK.
            fits_read_key_dbl(fptr, "STDDEV2", &m_Statistics.stddev[1], nullptr, &status);
            fits_read_key_dbl(fptr, "STDDEV3", &m_Statistics.stddev[2], nullptr, &status);

            // If all is OK, we're done
            if (nfound == 2)
                return;
        }

        // Get standard deviation and mean in one run
        switch (m_Statistics.dataType)
        {
            case TBYTE:
                calculateStdDev<uint8_t>();
                break;

            case TSHORT:
                calculateStdDev<int16_t>();
                break;

            case TUSHORT:
                calculateStdDev<uint16_t>();
                break;

            case TLONG:
                calculateStdDev<int32_t>();
                break;

            case TULONG:
                calculateStdDev<uint32_t>();
                break;

            case TFLOAT:
                calculateStdDev<float>();
                break;

            case TLONGLONG:
                calculateStdDev<int64_t>();
                break;

            case TDOUBLE:
                calculateStdDev<double>();
                break;

            default:
                return;
        }

        // FIXME That's not really SNR, must implement a proper solution for this value
        m_Statistics.SNR = m_Statistics.mean[0] / m_Statistics.stddev[0];
    }
    else
    {
        calculateMinMax(refresh, roi);
        calculateMedian(refresh, roi);

        switch (m_ROIStatistics.dataType)
        {
            case TBYTE:
                calculateStdDev<uint8_t>(roi);
                break;

            case TSHORT:
                calculateStdDev<int16_t>(roi);
                break;

            case TUSHORT:
                calculateStdDev<uint16_t>(roi);
                break;

            case TLONG:
                calculateStdDev<int32_t>(roi);
                break;

            case TULONG:
                calculateStdDev<uint32_t>(roi);
                break;

            case TFLOAT:
                calculateStdDev<float>(roi);
                break;

            case TLONGLONG:
                calculateStdDev<int64_t>(roi);
                break;

            case TDOUBLE:
                calculateStdDev<double>(roi);
                break;

            default:
                return;
        }
    }
}

void FITSData::calculateMinMax(bool refresh, bool roi)
{
    if(roi == false)
    {
        int status, nfound = 0;

        status = 0;

        // Only fetch from header if we have a single channel
        // Otherwise, calculate manually.
        if (fptr != nullptr && !refresh)
        {

            status = 0;

            if (fits_read_key_dbl(fptr, "DATAMIN", &(m_Statistics.min[0]), nullptr, &status) == 0)
                nfound++;
            else if (fits_read_key_dbl(fptr, "MIN1", &(m_Statistics.min[0]), nullptr, &status) == 0)
                nfound++;

            // NB. These could fail if missing, which is OK.
            fits_read_key_dbl(fptr, "MIN2", &m_Statistics.min[1], nullptr, &status);
            fits_read_key_dbl(fptr, "MIN3", &m_Statistics.min[2], nullptr, &status);

            status = 0;

            if (fits_read_key_dbl(fptr, "DATAMAX", &(m_Statistics.max[0]), nullptr, &status) == 0)
                nfound++;
            else if (fits_read_key_dbl(fptr, "MAX1", &(m_Statistics.max[0]), nullptr, &status) == 0)
                nfound++;

            // NB. These could fail if missing, which is OK.
            fits_read_key_dbl(fptr, "MAX2", &m_Statistics.max[1], nullptr, &status);
            fits_read_key_dbl(fptr, "MAX3", &m_Statistics.max[2], nullptr, &status);

            // If we found both keywords, no need to calculate them, unless they are both zeros
            if (nfound == 2 && !(m_Statistics.min[0] == 0 && m_Statistics.max[0] == 0))
                return;
        }

        m_Statistics.min[0] = 1.0E30;
        m_Statistics.max[0] = -1.0E30;

        m_Statistics.min[1] = 1.0E30;
        m_Statistics.max[1] = -1.0E30;

        m_Statistics.min[2] = 1.0E30;
        m_Statistics.max[2] = -1.0E30;

        switch (m_Statistics.dataType)
        {
            case TBYTE:
                calculateMinMax<uint8_t>();
                break;

            case TSHORT:
                calculateMinMax<int16_t>();
                break;

            case TUSHORT:
                calculateMinMax<uint16_t>();
                break;

            case TLONG:
                calculateMinMax<int32_t>();
                break;

            case TULONG:
                calculateMinMax<uint32_t>();
                break;

            case TFLOAT:
                calculateMinMax<float>();
                break;

            case TLONGLONG:
                calculateMinMax<int64_t>();
                break;

            case TDOUBLE:
                calculateMinMax<double>();
                break;

            default:
                break;
        }
    }
    else
    {
        m_ROIStatistics.min[0] = 1.0E30;
        m_ROIStatistics.max[0] = -1.0E30;

        m_ROIStatistics.min[1] = 1.0E30;
        m_ROIStatistics.max[1] = -1.0E30;

        m_ROIStatistics.min[2] = 1.0E30;
        m_ROIStatistics.max[2] = -1.0E30;

        switch (m_Statistics.dataType)
        {
            case TBYTE:
                calculateMinMax<uint8_t>(roi);
                break;

            case TSHORT:
                calculateMinMax<int16_t>(roi);
                break;

            case TUSHORT:
                calculateMinMax<uint16_t>(roi);
                break;

            case TLONG:
                calculateMinMax<int32_t>(roi);
                break;

            case TULONG:
                calculateMinMax<uint32_t>(roi);
                break;

            case TFLOAT:
                calculateMinMax<float>(roi);
                break;

            case TLONGLONG:
                calculateMinMax<int64_t>(roi);
                break;

            case TDOUBLE:
                calculateMinMax<double>(roi);
                break;

            default:
                break;
        }

    }
}

void FITSData::calculateMedian(bool refresh, bool roi)
{
    if(!roi)
    {
        int status, nfound = 0;

        status = 0;

        // Only fetch from header if we have a single channel
        // Otherwise, calculate manually.
        if (fptr != nullptr && !refresh)
        {
            status = 0;
            if (fits_read_key_dbl(fptr, "MEDIAN1", &m_Statistics.median[0], nullptr, &status) == 0)
                nfound++;

            // NB. These could fail if missing, which is OK.
            fits_read_key_dbl(fptr, "MEDIAN2", &m_Statistics.median[1], nullptr, &status);
            fits_read_key_dbl(fptr, "MEDIAN3", &m_Statistics.median[2], nullptr, &status);

            if (nfound == 1)
                return;
        }

        m_Statistics.median[RED_CHANNEL] = 0;
        m_Statistics.median[GREEN_CHANNEL] = 0;
        m_Statistics.median[BLUE_CHANNEL] = 0;

        switch (m_Statistics.dataType)
        {
            case TBYTE:
                calculateMedian<uint8_t>();
                break;

            case TSHORT:
                calculateMedian<int16_t>();
                break;

            case TUSHORT:
                calculateMedian<uint16_t>();
                break;

            case TLONG:
                calculateMedian<int32_t>();
                break;

            case TULONG:
                calculateMedian<uint32_t>();
                break;

            case TFLOAT:
                calculateMedian<float>();
                break;

            case TLONGLONG:
                calculateMedian<int64_t>();
                break;

            case TDOUBLE:
                calculateMedian<double>();
                break;

            default:
                break;
        }
    }
    else
    {
        m_ROIStatistics.median[RED_CHANNEL] = 0;
        m_ROIStatistics.median[GREEN_CHANNEL] = 0;
        m_ROIStatistics.median[BLUE_CHANNEL] = 0;

        switch (m_ROIStatistics.dataType)
        {
            case TBYTE:
                calculateMedian<uint8_t>(roi);
                break;

            case TSHORT:
                calculateMedian<int16_t>(roi);
                break;

            case TUSHORT:
                calculateMedian<uint16_t>(roi);
                break;

            case TLONG:
                calculateMedian<int32_t>(roi);
                break;

            case TULONG:
                calculateMedian<uint32_t>(roi);
                break;

            case TFLOAT:
                calculateMedian<float>(roi);
                break;

            case TLONGLONG:
                calculateMedian<int64_t>(roi);
                break;

            case TDOUBLE:
                calculateMedian<double>(roi);
                break;

            default:
                break;
        }

    }
}

template <typename T>
void FITSData::calculateMedian(bool roi)
{
    auto * buffer = reinterpret_cast<T *>(roi ? m_ImageRoiBuffer : m_ImageBuffer);
    const uint32_t samplesPerChannel = roi ? m_ROIStatistics.samples_per_channel : m_Statistics.samples_per_channel;
    if (buffer == nullptr || samplesPerChannel == 0)
        return;

    // Each channel's median is estimated from at most about maxMedianSize evenly spaced pixels. The step is odd:
    // with an even step across an even width, every sample of a raw colour mosaic would fall on the same column
    // parity, i.e. on only two of the four photosites of its 2x2 pattern.
    const uint32_t maxMedianSize = 500000;
    uint32_t step = static_cast<uint32_t>((static_cast<uint64_t>(samplesPerChannel) + maxMedianSize - 1) / maxMedianSize);
    if (step % 2 == 0)
        step++;

    // Samples are kept as double: exact for every integer pixel type, and not truncating float data.
    std::vector<double> samples;
    samples.reserve(samplesPerChannel / step + 1);

    for (uint8_t n = 0; n < m_Statistics.channels; n++)
    {
        samples.clear();
        const T *oneChannel = buffer + static_cast<size_t>(n) * samplesPerChannel;
        for (uint64_t upto = 0; upto < samplesPerChannel; upto += step)
            samples.push_back(oneChannel[upto]);

        // Median by selection rather than a full sort; for an even count it is the mean of the two middle values,
        // as in RobustStatistics/GSL's median of sorted data.
        const size_t middle = samples.size() / 2;
        std::nth_element(samples.begin(), samples.begin() + middle, samples.end());
        double median = samples[middle];
        if (samples.size() % 2 == 0)
            median = (median + *std::max_element(samples.begin(), samples.begin() + middle)) / 2.0;

        roi ? m_ROIStatistics.median[n] = median : m_Statistics.median[n] = median;
    }
}

template <typename T>
QPair<T, T> FITSData::getParitionMinMax(uint32_t start, uint32_t stride, bool roi)
{
    auto * buffer = reinterpret_cast<T *>(roi ? m_ImageRoiBuffer : m_ImageBuffer);
    T min = std::numeric_limits<T>::max();
    T max = std::numeric_limits<T>::lowest();

    uint32_t end = start + stride;

    for (uint32_t i = start; i < end; i++)
    {
        min = qMin(buffer[i], min);
        max = qMax(buffer[i], max);
        //        if (buffer[i] < min)
        //            min = buffer[i];
        //        else if (buffer[i] > max)
        //            max = buffer[i];
    }

    return qMakePair(min, max);
}

template <typename T>
void FITSData::calculateMinMax(bool roi)
{
    // Create N threads
    const uint8_t nThreads = 16;

    for (int n = 0; n < m_Statistics.channels; n++)
    {
        // Each channel starts afresh, so it does not inherit the extremes of the previous ones
        T min = std::numeric_limits<T>::max();
        T max = std::numeric_limits<T>::lowest();

        uint32_t cStart = n * (roi ? m_ROIStatistics.samples_per_channel : m_Statistics.samples_per_channel);

        // Calculate how many elements we process per thread
        uint32_t tStride = (roi ? m_ROIStatistics.samples_per_channel : m_Statistics.samples_per_channel) / nThreads;

        // Calculate the final stride since we can have some left over due to division above
        uint32_t fStride = tStride + ((roi ? m_ROIStatistics.samples_per_channel : m_Statistics.samples_per_channel) -
                                      (tStride * nThreads));

        // Start location for inspecting elements
        uint32_t tStart = cStart;

        // List of futures
        QList<QFuture<QPair<T, T>>> futures;

        for (int i = 0; i < nThreads; i++)
        {
            // Run threads
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            futures.append(QtConcurrent::run(&FITSData::getParitionMinMax<T>, this, tStart, (i == (nThreads - 1)) ? fStride : tStride,
                                             roi));
#else
            futures.append(QtConcurrent::run(this, &FITSData::getParitionMinMax<T>, tStart, (i == (nThreads - 1)) ? fStride : tStride,
                                             roi));
#endif
            tStart += tStride;
        }

        // Now wait for results
        for (int i = 0; i < nThreads; i++)
        {
            QPair<T, T> result = futures[i].result();
            min = qMin(result.first, min);
            max = qMax(result.second, max);
        }

        if(!roi)
        {
            m_Statistics.min[n] = min;
            m_Statistics.max[n] = max;
        }
        else
        {
            m_ROIStatistics.min[n] = min;
            m_ROIStatistics.max[n] = max;
        }
    }

}

// This struct is used when returning results from the threaded getSumAndSquaredSum calculations
// used to compute the mean and variance of the image.
struct SumData
{
    double sum;
    double squaredSum;
    double numSamples;
    SumData(double s, double sq, int n) : sum(s), squaredSum(sq), numSamples(n) {}
    SumData() : sum(0), squaredSum(0), numSamples(0) {}
};

template < typename T >
SumData getSumAndSquaredSum(uint32_t start, uint32_t stride, uint8_t *buff)
{
    auto * buffer = reinterpret_cast < T * > (buff);
    const uint32_t end = start + stride;
    double sum = 0;
    double squaredSum = 0;
    for (uint32_t i = start; i < end; i++)
    {
        double sample = buffer[i];
        sum += sample;
        squaredSum += sample * sample;
    }
    const double numSamples = end - start;
    return SumData(sum, squaredSum, numSamples);
}

template < typename T >
void FITSData::calculateStdDev(bool roi )
{
    // Create N threads
    const uint8_t nThreads = 16;

    for (int n = 0; n < m_Statistics.channels; n++)
    {
        uint32_t cStart = n * (roi ? m_ROIStatistics.samples_per_channel : m_Statistics.samples_per_channel);

        // Calculate how many elements we process per thread
        uint32_t tStride = (roi ? m_ROIStatistics.samples_per_channel : m_Statistics.samples_per_channel) / nThreads;

        // Calculate the final stride since we can have some left over due to division above
        uint32_t fStride = tStride + ((roi ? m_ROIStatistics.samples_per_channel : m_Statistics.samples_per_channel) -
                                      (tStride * nThreads));

        // Start location for inspecting elements
        uint32_t tStart = cStart;

        // List of futures
        QList < QFuture < SumData>> futures;

        for (int i = 0; i < nThreads; i++)
        {
            // Run threads
            uint8_t *buff = roi ? m_ImageRoiBuffer : m_ImageBuffer;
            futures.append(QtConcurrent::run(&getSumAndSquaredSum < T >, tStart,
                                             (i == (nThreads - 1)) ? fStride : tStride, buff));
            tStart += tStride;
        }

        // Now wait for results
        double sum = 0, squared_sum = 0;
        double numSamples = 0;
        for (int i = 0; i < nThreads; i++)
        {
            const SumData result = futures[i].result();
            sum += result.sum;
            squared_sum += result.squaredSum;
            numSamples += result.numSamples;

        }
        if (numSamples <= 0) continue;
        const double mean = sum / numSamples;
        const double variance = squared_sum / numSamples - mean * mean;
        if(!roi)
        {
            m_Statistics.mean[n]   = mean;
            m_Statistics.stddev[n] = sqrt(variance);
        }
        else
        {
            m_ROIStatistics.mean[n] = mean;
            m_ROIStatistics.stddev[n] = sqrt(variance);
        }
    }
}

QVector < double > FITSData::createGaussianKernel(int size, double sigma)
{
    QVector < double > kernel(size * size);
    kernel.fill(0.0, size * size);

    double kernelSum = 0.0;
    int fOff = (size - 1) / 2;
    double normal = 1.0 / (2.0 * M_PI * sigma * sigma);
    for (int y = -fOff; y <= fOff; y++)
    {
        for (int x = -fOff; x <= fOff; x++)
        {
            double distance = ((y * y) + (x * x)) / (2.0 * sigma * sigma);
            int index = (y + fOff) * size + (x + fOff);
            kernel[index] = normal * qExp(-distance);
            kernelSum += kernel.at(index);
        }
    }
    for (int y = 0; y < size; y++)
    {
        for (int x = 0; x < size; x++)
        {
            int index = y * size + x;
            kernel[index] = kernel.at(index) * 1.0 / kernelSum;
        }
    }

    return kernel;
}

template < typename T >
void FITSData::convolutionFilter(const QVector < double > &kernel, int kernelSize)
{
    T * imagePtr = reinterpret_cast < T * > (m_ImageBuffer);

    // Create variable for pixel data for each kernel
    T gt = 0;

    // This is how much your center pixel is offset from the border of your kernel
    int fOff = (kernelSize - 1) / 2;

    // Start with the pixel that is offset fOff from top and fOff from the left side
    // this is so entire kernel is on your image
    for (int offsetY = 0; offsetY < m_Statistics.height; offsetY++)
    {
        for (int offsetX = 0; offsetX < m_Statistics.width; offsetX++)
        {
            // reset gray value to 0
            gt = 0;
            // position of the kernel center pixel
            int byteOffset = offsetY * m_Statistics.width + offsetX;

            // kernel calculations
            for (int filterY = -fOff; filterY <= fOff; filterY++)
            {
                for (int filterX = -fOff; filterX <= fOff; filterX++)
                {
                    if ((offsetY + filterY) >= 0 && (offsetY + filterY) < m_Statistics.height
                            && ((offsetX + filterX) >= 0 && (offsetX + filterX) < m_Statistics.width ))
                    {

                        int calcOffset = byteOffset + filterX + filterY * m_Statistics.width;
                        int index = (filterY + fOff) * kernelSize + (filterX + fOff);
                        double kernelValue = kernel.at(index);
                        gt += (imagePtr[calcOffset]) * kernelValue;
                    }
                }
            }

            // set new data in the other byte array for your image data
            imagePtr[byteOffset] = gt;
        }
    }
}

template < typename T >
void FITSData::gaussianBlur(int kernelSize, double sigma)
{
    // Size must be an odd number!
    if (kernelSize % 2 == 0)
    {
        kernelSize--;
        qCInfo(KSTARS_FITS) << "Warning, size must be an odd number, correcting size to " << kernelSize;
    }
    // Edge must be a positive number!
    if (kernelSize < 1)
    {
        kernelSize = 1;
    }

    QVector < double > gaussianKernel = createGaussianKernel(kernelSize, sigma);
    convolutionFilter < T > (gaussianKernel, kernelSize);
}

void FITSData::setMinMax(double newMin, double newMax, uint8_t channel)
{
    m_Statistics.min[channel] = newMin;
    m_Statistics.max[channel] = newMax;
}

bool FITSData::parseHeader(const bool stack)
{
    char * header = nullptr;
    int status = 0, nkeys = 0;

    if (fits_hdr2str(stack ? m_Stackfptr : fptr, 0, nullptr, 0, &header, &nkeys, &status))
    {
        fits_report_error(stderr, status);
        free(header);
        return false;
    }

    stack ? m_StackHeaderRecords.clear() : m_HeaderRecords.clear();
    for (int i = 0; i < nkeys; i++)
    {
        char card[FLEN_CARD];
        memcpy(card, header + i * 80, 80);
        card[80] = '\0';

        char keyname[FLEN_KEYWORD] = {0};
        char value[FLEN_VALUE] = {0};
        char comment[FLEN_COMMENT] = {0};
        int length = 0;
        int statusKey = 0;
        int statusVal = 0;

        fits_get_keyname(card, keyname, &length, &statusKey);
        fits_parse_value(card, value, comment, &statusVal);

        Record oneRecord;
        oneRecord.key = QString::fromLatin1(keyname).trimmed();
        oneRecord.comment = QString::fromLatin1(comment).trimmed();

        if (statusVal != 0)
        {
            // Fallback for non-standard commentary cards
            QString rawCard = QString::fromLatin1(card, 80);
            if (rawCard.length() > 8)
                oneRecord.comment = rawCard.mid(8).trimmed();
        }
        else
        {
            QString valStr = QString::fromLatin1(value).trimmed();
            if (valStr.startsWith('\'') && valStr.endsWith('\'') && valStr.length() >= 2)
            {
                valStr = valStr.mid(1, valStr.length() - 2).trimmed();
                valStr.replace("''", "'");
                oneRecord.value = valStr;
            }
            else if (!valStr.isEmpty())
            {
                oneRecord.value = valStr;
                bool ok = false;

                // Is it Integer?
                oneRecord.value.toInt(&ok);
                if (ok)
                {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                    oneRecord.value.convert(QMetaType(QMetaType::Int));
#else
                    oneRecord.value.convert(QMetaType::Int);
#endif
                }
                else
                {
                    // Is it double?
                    oneRecord.value.toDouble(&ok);
                    if (ok)
                    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                        oneRecord.value.convert(QMetaType(QMetaType::Double));
#else
                        oneRecord.value.convert(QMetaType::Double);
#endif
                    }
                }
            }
        }

        stack ? m_StackHeaderRecords.append(oneRecord) : m_HeaderRecords.append(oneRecord);
    }

    free(header);

    return true;
}

bool FITSData::getRecordValue(const QString &key, QVariant &value, const bool stack) const
{
    auto &headerRecords = (stack) ? m_StackHeaderRecords : m_HeaderRecords;
    auto result = std::find_if(headerRecords.begin(), headerRecords.end(), [&key](const Record & oneRecord)
    {
        return (oneRecord.key == key && oneRecord.value.isValid());
    });

    if (result != headerRecords.end())
    {
        value = (*result).value;
        return true;
    }
    return false;
}

void FITSData::updateRecordValue(const QString &key, QVariant value, const QString &comment, const bool stack)
{
    auto &headerRecords = (stack) ? m_StackHeaderRecords : m_HeaderRecords;
    auto result = std::find_if(headerRecords.begin(), headerRecords.end(), [&key](const Record & oneRecord)
    {
        return (oneRecord.key == key && oneRecord.value.isValid());
    });

    if (result != headerRecords.end())
    {
        (*result).value = value;
    }
    else
    {
        // Add item as penultimate entry (END is usually the last one).
        FITSData::Record record = {key, value.toString(), comment};
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        headerRecords.insert(std::max((qsizetype)0, headerRecords.size() - 1), record);
#else
        headerRecords.insert(std::max(0, headerRecords.size() - 1), record);
#endif
    }
}

bool FITSData::parseSolution(FITSImage::Solution &solution, const bool stack) const
{
    dms angleValue;
    bool raOK = false, deOK = false, coordOK = false, scaleOK = false;
    QVariant value;

    // Reset all
    solution.fieldWidth = solution.fieldHeight = solution.pixscale = solution.ra = solution.dec = -1;
    solution.raError = solution.decError = solution.orientation = 0.0;
    solution.parity = FITSImage::NEGATIVE;

    // RA
    if (getRecordValue("OBJCTRA", value, stack))
    {
        angleValue = dms::fromString(value.toString(), false);
        solution.ra = angleValue.Degrees();
        raOK = true;
    }
    else if (getRecordValue("RA", value, stack))
    {
        solution.ra = value.toDouble(&raOK);
    }

    // DE
    if (getRecordValue("OBJCTDEC", value, stack))
    {
        angleValue = dms::fromString(value.toString(), true);
        solution.dec = angleValue.Degrees();
        deOK = true;
    }
    else if (getRecordValue("DEC", value, stack))
    {
        solution.dec = value.toDouble(&deOK);
    }

    coordOK = raOK && deOK;

    // PixScale
    double scale = -1;
    if (getRecordValue("SCALE", value, stack))
    {
        scale = value.toDouble();
    }

    double focal_length = -1;
    if (getRecordValue("FOCALLEN", value, stack))
    {
        focal_length = value.toDouble();
    }

    double pixsize1 = -1, pixsize2 = -1;
    // Pixel Size 1
    if (getRecordValue("PIXSIZE1", value, stack))
    {
        pixsize1 = value.toDouble();
    }
    else if (getRecordValue("XPIXSZ", value, stack))
    {
        pixsize1 = value.toDouble();
    }
    // Pixel Size 2
    if (getRecordValue("PIXSIZE2", value, stack))
    {
        pixsize2 = value.toDouble();
    }
    else if (getRecordValue("YPIXSZ", value, stack))
    {
        pixsize2 = value.toDouble();
    }

    int binx = 1, biny = 1;
    // Binning X
    if (getRecordValue("XBINNING", value, stack))
    {
        binx = value.toDouble();
    }
    // Binning Y
    if (getRecordValue("YBINNING", value, stack))
    {
        biny = value.toDouble();
    }

    if (pixsize1 > 0 && pixsize2 > 0)
    {
        double width = stack ? m_StackStatistics.stats.width : m_Statistics.width;
        double height = stack ? m_StackStatistics.stats.height : m_Statistics.height;
        // If we have scale, then that's it
        if (scale > 0)
        {
            // Arcsecs per pixel
            solution.pixscale = scale;
            // Arcmins
            solution.fieldWidth = (width * scale) / 60.0;
            // Arcmins, and account for pixel ratio if non-squared.
            solution.fieldHeight = (height * scale * (pixsize2 / pixsize1)) / 60.0;
        }
        else if (focal_length > 0)
        {
            // Arcmins
            solution.fieldWidth = ((206264.8062470963552 * width * (pixsize1 / 1000.0)) / (focal_length * binx)) / 60.0;
            // Arsmins
            solution.fieldHeight = ((206264.8062470963552 * height * (pixsize2 / 1000.0)) / (focal_length * biny)) / 60.0;
            // Arcsecs per pixel
            solution.pixscale = (206264.8062470963552 * (pixsize1 / 1000.0)) / (focal_length * binx);
        }

        scaleOK = true;
    }

    return (coordOK || scaleOK);
}

QFuture < bool > FITSData::findStars(StarAlgorithm algorithm, const QRect &trackingBox)
{
    if (m_StarFindFuture.isRunning())
        m_StarFindFuture.waitForFinished();

    starAlgorithm = algorithm;
    qDeleteAll(starCenters);
    starCenters.clear();
    starsSearched = true;

    switch (algorithm)
    {
        case ALGORITHM_SEP:
        {
            m_StarDetector.reset(new FITSSEPDetector(this));
            m_StarDetector->setSettings(m_SourceExtractorSettings);
            if (m_Mode == FITS_NORMAL && trackingBox.isNull())
            {
                if (Options::quickHFR())
                {
                    //Just finds stars in the center 25% of the image.
                    const int w = getStatistics().width;
                    const int h = getStatistics().height;
                    QRect middle(static_cast < int > (w * 0.25), static_cast < int > (h * 0.25), w / 2, h / 2);
                    m_StarFindFuture = m_StarDetector->findSources(middle);
                    return m_StarFindFuture;
                }
            }
            m_StarFindFuture = m_StarDetector->findSources(trackingBox);
            return m_StarFindFuture;
        }

        case ALGORITHM_GRADIENT:
        default:
        {
            m_StarDetector.reset(new FITSGradientDetector(this));
            m_StarDetector->setSettings(m_SourceExtractorSettings);
            m_StarFindFuture = m_StarDetector->findSources(trackingBox);
            return m_StarFindFuture;
        }

        case ALGORITHM_CENTROID:
        {
#ifndef KSTARS_LITE
            m_StarDetector.reset(new FITSCentroidDetector(this));
            m_StarDetector->setSettings(m_SourceExtractorSettings);
            // We need JMIndex calculated from histogram
            if (!isHistogramConstructed())
                constructHistogram();
            m_StarDetector->configure("JMINDEX", m_JMIndex);
            m_StarFindFuture = m_StarDetector->findSources(trackingBox);
            return m_StarFindFuture;
        }
#else
            {
                m_StarDetector.reset(new FITSCentroidDetector(this));
                m_StarFindFuture = starDetector->findSources(trackingBox);
                return m_StarFindFuture;
            }
#endif

        case ALGORITHM_THRESHOLD:
        {
            m_StarDetector.reset(new FITSThresholdDetector(this));
            m_StarDetector->setSettings(m_SourceExtractorSettings);
            m_StarDetector->configure("THRESHOLD_PERCENTAGE", Options::focusThreshold());
            m_StarFindFuture =  m_StarDetector->findSources(trackingBox);
            return m_StarFindFuture;
        }

        case ALGORITHM_BAHTINOV:
        {
            m_StarDetector.reset(new FITSBahtinovDetector(this));
            m_StarDetector->setSettings(m_SourceExtractorSettings);
            m_StarDetector->configure("NUMBER_OF_AVERAGE_ROWS", Options::focusMultiRowAverage());
            m_StarFindFuture = m_StarDetector->findSources(trackingBox);
            return m_StarFindFuture;
        }
    }
}

int FITSData::filterStars(QSharedPointer < ImageMask > mask)
{
    if (mask.isNull() == false)
    {
        starCenters.erase(std::remove_if(starCenters.begin(), starCenters.end(),
                                         [&](Edge * edge)
        {
            return (mask->isVisible(edge->x, edge->y) == false);
        }), starCenters.end());
    }

    return starCenters.count();

}

double FITSData::getHFR(HFRType type)
{
    if (starCenters.empty())
        return -1;

    if (cacheHFR >= 0 && cacheHFRType == type)
        return cacheHFR;

    m_SelectedHFRStar.invalidate();

    if (type == HFR_MAX)
    {

        int maxVal   = 0;
        int maxIndex = 0;
        for (int i = 0; i < starCenters.count(); i++)
        {
            if (starCenters[i]->HFR > maxVal)
            {
                maxIndex = i;
                maxVal   = starCenters[i]->HFR;
            }
        }

        m_SelectedHFRStar = *starCenters[maxIndex];
        cacheHFR = starCenters[maxIndex]->HFR;
        cacheHFRType = type;
        return cacheHFR;
    }
    else if (type == HFR_HIGH)
    {
        // Reject all stars within 10% of border
        int minX = width() / 10;
        int minY = height() / 10;
        int maxX = width() - minX;
        int maxY = height() - minY;
        starCenters.erase(std::remove_if(starCenters.begin(), starCenters.end(), [minX, minY, maxX, maxY](Edge * oneStar)
        {
            return (oneStar->x < minX || oneStar->x > maxX || oneStar->y < minY || oneStar->y > maxY);
        }), starCenters.end());
        // Top 5%
        if (starCenters.empty())
            return -1;

        m_SelectedHFRStar = *starCenters[static_cast < int > (starCenters.size() * 0.05)];
        cacheHFR = m_SelectedHFRStar.HFR;
        cacheHFRType = type;
        return cacheHFR;
    }
    else if (type == HFR_MEDIAN)
    {
        std::nth_element(starCenters.begin(), starCenters.begin() + starCenters.size() / 2, starCenters.end());
        m_SelectedHFRStar = *starCenters[starCenters.size() / 2];

        cacheHFR = m_SelectedHFRStar.HFR;
        cacheHFRType = type;
        return cacheHFR;
    }

    // We may remove saturated stars from the HFR calculation, if we have enough stars.
    // No real way to tell the scale, so only remove saturated stars with range 0 -> 2**16
    // for non-byte types. Unsigned types and floating types, or really any pixels whose
    // range isn't 0-64 (or 0-255 for bytes) won't have their saturated stars removed.
    const int saturationValue = m_Statistics.dataType == TBYTE ? 250 : 50000;
    int numSaturated = 0;
    for (auto center : starCenters)
        if (center->val > saturationValue)
            numSaturated++;
    const bool removeSaturatedStars = starCenters.size() - numSaturated > 20;
    if (removeSaturatedStars && numSaturated > 0)
        qCDebug(KSTARS_FITS) << "Removing " << numSaturated << " stars from HFR calculation";

    std::vector < double > HFRs;

    for (auto center : starCenters)
    {
        if (removeSaturatedStars && center->val > saturationValue) continue;

        if (type == HFR_AVERAGE)
            HFRs.push_back(center->HFR);
        else
        {
            // HFR_ADJ_AVERAGE - so adjust the HFR based on the stars brightness
            // HFRadj = HFR.erf(sqrt(ln(peak/background)))/(1 - background/peak)
            // Sanity check inputs to prevent equation blowing up
            if (m_SkyBackground.mean <= 0.0 || center->val < m_SkyBackground.mean)
            {
                HFRs.push_back(center->HFR);
                qCDebug(KSTARS_FITS) << "HFR Adj, sky background " << m_SkyBackground.mean << " star peak " << center->val <<
                                        " not adjusting";
            }
            else
            {
                const double a_div_b = center->val / m_SkyBackground.mean;
                const double factor = erf(sqrt(log(a_div_b))) / (1 - (1 / a_div_b));
                HFRs.push_back(center->HFR * factor);
                qCDebug(KSTARS_FITS) << "HFR Adj, brightness adjusted from " << center->HFR << " to " << center->HFR * factor;
            }
        }
    }

    auto m = Mathematics::RobustStatistics::ComputeLocation(Mathematics::RobustStatistics::LOCATION_SIGMACLIPPING,
             HFRs, 2);

    cacheHFR = m;
    cacheHFRType = HFR_AVERAGE;
    return cacheHFR;
}

double FITSData::getHFR(int x, int y, double scale)
{
    if (starCenters.empty())
        return -1;

    for (int i = 0; i < starCenters.count(); i++)
    {
        const int maxDist = std::max(2, static_cast < int > (0.5 + 2 * starCenters[i]->width / scale));
        const int dx = std::fabs(starCenters[i]->x - x);
        const int dy = std::fabs(starCenters[i]->y - y);
        if (dx <= maxDist && dy <= maxDist)
        {
            m_SelectedHFRStar = *starCenters[i];
            return starCenters[i]->HFR;
        }
    }

    return -1;
}

double FITSData::getEccentricity()
{
    if (starCenters.empty())
        return -1;
    if (cacheEccentricity >= 0)
        return cacheEccentricity;
    std::vector < float > eccs;
    for (const auto &s : starCenters)
        eccs.push_back(s->ellipticity);
    int middle = eccs.size() / 2;
    std::nth_element(eccs.begin(), eccs.begin() + middle, eccs.end());
    float medianEllipticity = eccs[middle];

    // SEP gives us the ellipticity (flattening) directly.
    // To get the eccentricity, use this formula:
    // e = sqrt(ellipticity * (2 - ellipticity))
    // https://en.wikipedia.org/wiki/Eccentricity_(mathematics)#Ellipses
    const float eccentricity = sqrt(medianEllipticity * (2 - medianEllipticity));
    cacheEccentricity = eccentricity;
    return eccentricity;
}

// Pass a star extraction abort request along to the extraction process
void FITSData::abortStarDetection()
{
    if (m_StarDetector)
        m_StarDetector->abort();
}

void FITSData::applyFilter(FITSScale type, uint8_t * image, QVector < double > * min, QVector < double > * max)
{
    if (type == FITS_NONE)
        return;

    QVector < double > dataMin(3);
    QVector < double > dataMax(3);

    if (min)
        dataMin = *min;
    if (max)
        dataMax = *max;

    switch (type)
    {
        case FITS_AUTO_STRETCH:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = m_Statistics.mean[i] - m_Statistics.stddev[i];
                dataMax[i] = m_Statistics.mean[i] + m_Statistics.stddev[i] * 3;
            }
        }
        break;

        case FITS_HIGH_CONTRAST:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = m_Statistics.mean[i] + m_Statistics.stddev[i];
                dataMax[i] = m_Statistics.mean[i] + m_Statistics.stddev[i] * 3;
            }
        }
        break;

        case FITS_HIGH_PASS:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = m_Statistics.mean[i];
            }
        }
        break;

        default:
            break;
    }

    switch (m_Statistics.dataType)
    {
        case TBYTE:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < 0 ? 0 : dataMin[i];
                dataMax[i] = dataMax[i] > UINT8_MAX ? UINT8_MAX : dataMax[i];
            }
            applyFilter < uint8_t > (type, image, &dataMin, &dataMax);
        }
        break;

        case TSHORT:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < INT16_MIN ? INT16_MIN : dataMin[i];
                dataMax[i] = dataMax[i] > INT16_MAX ? INT16_MAX : dataMax[i];
            }
            applyFilter < uint16_t > (type, image, &dataMin, &dataMax);
        }

        break;

        case TUSHORT:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < 0 ? 0 : dataMin[i];
                dataMax[i] = dataMax[i] > UINT16_MAX ? UINT16_MAX : dataMax[i];
            }
            applyFilter < uint16_t > (type, image, &dataMin, &dataMax);
        }
        break;

        case TLONG:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < INT_MIN ? INT_MIN : dataMin[i];
                dataMax[i] = dataMax[i] > INT_MAX ? INT_MAX : dataMax[i];
            }
            applyFilter < uint16_t > (type, image, &dataMin, &dataMax);
        }
        break;

        case TULONG:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < 0 ? 0 : dataMin[i];
                dataMax[i] = dataMax[i] > UINT_MAX ? UINT_MAX : dataMax[i];
            }
            applyFilter < uint16_t > (type, image, &dataMin, &dataMax);
        }
        break;

        case TFLOAT:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < FLT_MIN ? FLT_MIN : dataMin[i];
                dataMax[i] = dataMax[i] > FLT_MAX ? FLT_MAX : dataMax[i];
            }
            applyFilter < float > (type, image, &dataMin, &dataMax);
        }
        break;

        case TLONGLONG:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < LLONG_MIN ? LLONG_MIN : dataMin[i];
                dataMax[i] = dataMax[i] > LLONG_MAX ? LLONG_MAX : dataMax[i];
            }

            applyFilter < long > (type, image, &dataMin, &dataMax);
        }
        break;

        case TDOUBLE:
        {
            for (int i = 0; i < 3; i++)
            {
                dataMin[i] = dataMin[i] < DBL_MIN ? DBL_MIN : dataMin[i];
                dataMax[i] = dataMax[i] > DBL_MAX ? DBL_MAX : dataMax[i];
            }
            applyFilter < double > (type, image, &dataMin, &dataMax);
        }

        break;

        default:
            return;
    }

    if (min != nullptr)
        *min = dataMin;
    if (max != nullptr)
        *max = dataMax;

    Q_EMIT dataChanged();
}

template < typename T >
void FITSData::applyFilter(FITSScale type, uint8_t * targetImage, QVector < double > * targetMin,
                           QVector < double > * targetMax)
{
    bool calcStats = false;
    T * image = nullptr;

    if (targetImage)
        image = reinterpret_cast < T * > (targetImage);
    else
    {
        image     = reinterpret_cast < T * > (m_ImageBuffer);
        calcStats = true;
    }

    T min[3], max[3];
    for (int i = 0; i < 3; i++)
    {
        min[i] = (*targetMin)[i] < std::numeric_limits < T>::min() ? std::numeric_limits < T >::min() : (*targetMin)[i];
        max[i] = (*targetMax)[i] > std::numeric_limits < T >::max() ? std::numeric_limits < T >::max() : (*targetMax)[i];
    }


    // Create N threads
    const uint8_t nThreads = 16;

    uint32_t width  = m_Statistics.width;
    uint32_t height = m_Statistics.height;

    //QTime timer;
    //timer.start();
    switch (type)
    {
        case FITS_AUTO:
        case FITS_LINEAR:
        case FITS_AUTO_STRETCH:
        case FITS_HIGH_CONTRAST:
        case FITS_LOG:
        case FITS_SQRT:
        case FITS_HIGH_PASS:
        {
            // List of futures
            QList < QFuture < void>> futures;
            QVector < double > coeff(3);

            if (type == FITS_LOG)
            {
                for (int i = 0; i < 3; i++)
                    coeff[i] = max[i] / std::log(1 + max[i]);
            }
            else if (type == FITS_SQRT)
            {
                for (int i = 0; i < 3; i++)
                    coeff[i] = max[i] / sqrt(max[i]);
            }

            for (int n = 0; n < m_Statistics.channels; n++)
            {
                if (type == FITS_HIGH_PASS)
                    min[n] = m_Statistics.mean[n];

                uint32_t cStart = n * m_Statistics.samples_per_channel;

                // Calculate how many elements we process per thread
                uint32_t tStride = m_Statistics.samples_per_channel / nThreads;

                // Calculate the final stride since we can have some left over due to division above
                uint32_t fStride = tStride + (m_Statistics.samples_per_channel - (tStride * nThreads));

                T * runningBuffer = image + cStart;

                if (type == FITS_LOG)
                {
                    for (int i = 0; i < nThreads; i++)
                    {
                        // Run threads
                        futures.append(QtConcurrent::map(runningBuffer, (runningBuffer + ((i == (nThreads - 1)) ? fStride : tStride)), [min, max,
                                                         coeff, n](T & a)
                        {
                            a = qBound(min[n], static_cast < T > (round(coeff[n] * std::log(1 + qBound(min[n], a, max[n])))), max[n]);
                        }));

                        runningBuffer += tStride;
                    }
                }
                else if (type == FITS_SQRT)
                {
                    for (int i = 0; i < nThreads; i++)
                    {
                        // Run threads
                        futures.append(QtConcurrent::map(runningBuffer, (runningBuffer + ((i == (nThreads - 1)) ? fStride : tStride)), [min, max,
                                                         coeff, n](T & a)
                        {
                            a = qBound(min[n], static_cast < T > (round(coeff[n] * a)), max[n]);
                        }));
                    }

                    runningBuffer += tStride;
                }
                else
                {
                    for (int i = 0; i < nThreads; i++)
                    {
                        // Run threads
                        futures.append(QtConcurrent::map(runningBuffer, (runningBuffer + ((i == (nThreads - 1)) ? fStride : tStride)), [min, max,
                                                         n](T & a)
                        {
                            a = qBound(min[n], a, max[n]);
                        }));
                        runningBuffer += tStride;
                    }
                }
            }

            for (int i = 0; i < nThreads * m_Statistics.channels; i++)
                futures[i].waitForFinished();

            if (calcStats)
            {
                for (int i = 0; i < 3; i++)
                {
                    m_Statistics.min[i] = min[i];
                    m_Statistics.max[i] = max[i];
                }
                calculateStdDev < T > ();
            }
        }
        break;

        case FITS_EQUALIZE:
        {
#ifndef KSTARS_LITE
            if (!isHistogramConstructed())
                constructHistogram();

            T bufferVal                    = 0;

            double coeff = 255.0 / (height * width);
            uint32_t row = 0;
            uint32_t index = 0;

            for (int i = 0; i < m_Statistics.channels; i++)
            {
                uint32_t offset = i * m_Statistics.samples_per_channel;
                for (uint32_t j = 0; j < height; j++)
                {
                    row = offset + j * width;
                    for (uint32_t k = 0; k < width; k++)
                    {
                        index     = k + row;
                        bufferVal = (image[index] - min[i]) / m_HistogramBinWidth[i];

                        if (bufferVal >= m_CumulativeFrequency[i].size())
                            bufferVal = m_CumulativeFrequency[i].size() - 1;

                        image[index] = qBound(min[i], static_cast < T > (round(coeff * m_CumulativeFrequency[i][bufferVal])), max[i]);
                    }
                }
            }
#endif
        }
        if (calcStats)
            calculateStats(true, false);
        break;

        // Based on http://www.librow.com/articles/article-1
        case FITS_MEDIAN:
        {
            uint8_t BBP      = m_Statistics.bytesPerPixel;
            auto * extension = new T[(width + 2) * (height + 2)];
            //   Check memory allocation
            if (!extension)
                return;
            //   Create image extension
            for (uint32_t ch = 0; ch < m_Statistics.channels; ch++)
            {
                uint32_t offset = ch * m_Statistics.samples_per_channel;
                uint32_t N = width, M = height;

                for (uint32_t i = 0; i < M; ++i)
                {
                    memcpy(extension + (N + 2) * (i + 1) + 1, image + (N * i) + offset, N * BBP);
                    extension[(N + 2) * (i + 1)]     = image[N * i + offset];
                    extension[(N + 2) * (i + 2) - 1] = image[N * (i + 1) - 1 + offset];
                }
                //   Fill first line of image extension
                memcpy(extension, extension + N + 2, (N + 2) * BBP);
                //   Fill last line of image extension
                memcpy(extension + (N + 2) * (M + 1), extension + (N + 2) * M, (N + 2) * BBP);
                //   Call median filter implementation

                N = width + 2;
                M = height + 2;

                //   Move window through all elements of the image
                for (uint32_t m = 1; m < M - 1; ++m)
                    for (uint32_t n = 1; n < N - 1; ++n)
                    {
                        //   Pick up window elements
                        int k = 0;
                        float window[9];

                        memset(&window[0], 0, 9 * sizeof(float));
                        for (uint32_t j = m - 1; j < m + 2; ++j)
                            for (uint32_t i = n - 1; i < n + 2; ++i)
                                window[k++] = extension[j * N + i];
                        //   Order elements (only half of them)
                        for (uint32_t j = 0; j < 5; ++j)
                        {
                            //   Find position of minimum element
                            int mine = j;
                            for (uint32_t l = j + 1; l < 9; ++l)
                                if (window[l] < window[mine])
                                    mine = l;
                            //   Put found minimum element in its place
                            const float temp = window[j];
                            window[j]        = window[mine];
                            window[mine]     = temp;
                        }
                        //   Get result - the middle element
                        image[(m - 1) * (N - 2) + n - 1 + offset] = window[4];
                    }
            }

            //   Free memory
            delete[] extension;

            if (calcStats)
                calculateStdDev < T > ();
        }
        break;

        case FITS_GAUSSIAN:
            gaussianBlur < T > (Options::focusGaussianKernelSize(), Options::focusGaussianSigma());
            if (calcStats)
                calculateStats(true, false);
            break;

        case FITS_ROTATE_CW:
            rotFITS < T > (90, 0);
            rotCounter++;
            break;

        case FITS_ROTATE_CCW:
            rotFITS < T > (270, 0);
            rotCounter--;
            break;

        case FITS_MOUNT_FLIP_H:
            rotFITS < T > (0, 1);
            flipHCounter++;
            break;

        case FITS_MOUNT_FLIP_V:
            rotFITS < T > (0, 2);
            flipVCounter++;
            break;

        default:
            break;
    }
}

QList < Edge * > FITSData::getStarCentersInSubFrame(QRect subFrame) const
{
    QList < Edge * > starCentersInSubFrame;
    for (int i = 0; i < starCenters.count(); i++)
    {
        int x = static_cast < int > (starCenters[i]->x);
        int y = static_cast < int > (starCenters[i]->y);
        if(subFrame.contains(x, y))
        {
            starCentersInSubFrame.append(starCenters[i]);
        }
    }
    return starCentersInSubFrame;
}

void FITSData::updateWCSMatrixRecords()
{
    // Keep the header records' scale/rotation consistent with m_WCSHandle, as a CD matrix
    // rather than CDELTia+CROTAi for the reason given where saveStackedImage() writes it:
    // a wcsset()-normalized wcsprm holds the transformation in PCi_ja, leaving CDELTia at
    // unity and CROTAi at zero. Any stale CDELTia/CROTAi already in the header are ignored
    // by both the FITS standard and wcslib once CDi_ja is present, so they can stay.
    double cd[4];
    if (!wcsEffectiveCD(m_WCSHandle, cd))
        return;

    updateRecordValue("CD1_1", cd[0], "CD1_1");
    updateRecordValue("CD1_2", cd[1], "CD1_2");
    updateRecordValue("CD2_1", cd[2], "CD2_1");
    updateRecordValue("CD2_2", cd[3], "CD2_2");
}

bool FITSData::wcsEffectiveCD(const struct wcsprm *wcs, double cd[4])
{
    if (!wcs || wcs->naxis < 2 || !wcs->cdelt || !wcs->pc)
        return false;

    // pc is stored row-major with naxis columns, so element (i,j) is pc[i * naxis + j].
    const int n = wcs->naxis;
    cd[0] = wcs->cdelt[0] * wcs->pc[0];
    cd[1] = wcs->cdelt[0] * wcs->pc[1];
    cd[2] = wcs->cdelt[1] * wcs->pc[n];
    cd[3] = wcs->cdelt[1] * wcs->pc[n + 1];
    return true;
}

double FITSData::wcsPixelScale(const struct wcsprm *wcs)
{
    double cd[4];
    if (!wcsEffectiveCD(wcs, cd))
        return 0.0;
    return std::sqrt(std::fabs(cd[0] * cd[3] - cd[1] * cd[2]));
}

bool FITSData::wcsHasPlateSolution(const struct wcsprm *wcs)
{
    double cd[4];
    if (!wcsEffectiveCD(wcs, cd) || !wcs->crpix)
        return false;

    // An absent CRPIXja defaults to 0.
    if (wcs->crpix[0] == 0)
        return false;

    // An absent CDELTia/PCi_ja/CDi_ja leaves the effective matrix as wcslib's identity
    // default: 1 degree/pixel, no rotation. Reject exactly that, not merely
    // CDELTia == 1.0 - after wcsset() folds a CDi_ja header matrix into PCi_ja that is
    // what CDELTia reads for every genuinely solved sub (see wcsEffectiveCD()).
    if (cd[0] == 1.0 && cd[3] == 1.0 && cd[1] == 0.0 && cd[2] == 0.0)
        return false;

    // A singular matrix maps the whole image to a line or a point and is unusable.
    return (cd[0] * cd[3] - cd[1] * cd[2]) != 0.0;
}

bool FITSData::loadWCS()
{
#if !defined(KSTARS_LITE)

    if (m_WCSState == Success)
    {
        qCWarning(KSTARS_FITS) << "WCS data already loaded";
        return true;
    }

    if (m_WCSHandle != nullptr)
    {
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_nwcs = 0;
        m_WCSHandle = nullptr;
    }

    qCDebug(KSTARS_FITS) << "Started WCS Data Processing...";

    QByteArray header_str;
    int status = 0;
    int nkeyrec = 0, nreject = 0;

    // Determine whether the underlying FITS file is writable.  When fptr was
    // opened READONLY (the normal case for FITSViewer and platesolve), any
    // preceding injectWCS() call will have updated m_HeaderRecords but skipped
    // the CFITSIO fits_update_key() calls to avoid corrupting CFITSIO's internal
    // header-end state.  In that case we must build the WCS header from
    // m_HeaderRecords rather than from fits_hdr2str(), because the on-disk
    // header does not contain the freshly-injected WCS keywords yet.
    // For READWRITE files (e.g. a file saved by FITSData::saveImage()) the
    // keywords have already been flushed to the file so fits_hdr2str() is used
    // as before.
    bool useFptr = false;
    if (fptr)
    {
        int fileMode = READONLY;
        int modeStatus = 0;
        fits_file_mode(fptr, &fileMode, &modeStatus);
        useFptr = (modeStatus == 0 && fileMode == READWRITE);
    }

    if (useFptr)
    {
        char *header = nullptr;
        if (fits_hdr2str(fptr, 1, nullptr, 0, &header, &nkeyrec, &status))
        {
            char errmsg[512];
            fits_get_errstatus(status, errmsg);
            m_LastError = errmsg;
            m_WCSState = Failure;
            return false;
        }
        header_str = QByteArray(header);
        fits_free_memory(header, &status);
    }
    else
    {
        // Build the WCS header from m_HeaderRecords.
        // wcspih() requires string values to be single-quoted (FITS convention),
        // so we add quotes around string-type WCS keywords that need them.
        static const QSet < QString > wcsStringKeys = { "CTYPE1", "CTYPE2", "RADECSYS",
                                                        "OBJCTRA", "OBJCTDEC"
                                                      };
        nkeyrec = 1;
        for (auto &fitsKeyword : m_HeaderRecords)
        {
            QByteArray rec;
            rec.append(fitsKeyword.key.leftJustified(8, ' ').toLatin1());
            rec.append("= ");

            QString valueStr = fitsKeyword.value.toString();
            if (wcsStringKeys.contains(fitsKeyword.key))
            {
                // Add single quotes if not already present
                if (!valueStr.startsWith('\'') || !valueStr.endsWith('\''))
                    valueStr = '\'' + valueStr + '\'';
            }

            rec.append(valueStr.toLatin1());
            rec.append(" / ");
            rec.append(fitsKeyword.comment.toLatin1());
            header_str.append(rec.leftJustified(80, ' ', true));
            nkeyrec++;
        }
        header_str.append(QByteArray("END").leftJustified(80));
    }

    if ((status = wcspih(header_str.data(), nkeyrec, WCSHDR_all, 0, &nreject, &m_nwcs, &m_WCSHandle)) != 0)
    {
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_WCSHandle = nullptr;
        m_nwcs = 0;
        m_LastError = QString("wcspih ERROR %1: %2.").arg(status).arg(wcshdr_errmsg[status]);
        m_WCSState = Failure;
        return false;
    }

    if (m_WCSHandle == nullptr)
    {
        m_LastError = i18n("No world coordinate systems found.");
        m_WCSState = Failure;
        return false;
    }

    cdfix(m_WCSHandle);
    if ((status = wcsset(m_WCSHandle)) != 0)
    {
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_WCSHandle = nullptr;
        m_nwcs = 0;
        m_LastError = QString("wcsset error %1: %2.").arg(status).arg(wcs_errmsg[status]);
        m_WCSState = Failure;
        return false;
    }

    // FIXME: wcspih() above goes through EVEN if no WCS is present, so we're adding this to
    // return for now. Checked only after wcsset() has normalized whichever convention the
    // header used, since a CD-matrix WCS carries no scale in CDELTia until then, and a
    // scale-less "solution" would otherwise reach every caller of getStackWCS() (crop,
    // postprocess_blend_channels' cross-channel registration, postprocess_load_master, ...).
    if (!wcsHasPlateSolution(m_WCSHandle))
    {
        wcsvfree(&m_nwcs, &m_WCSHandle);
        m_WCSHandle = nullptr;
        m_nwcs = 0;
        m_LastError = i18n("No world coordinate systems found.");
        m_WCSState = Failure;
        return false;
    }

    m_ObjectsSearched = false;
    m_CatObjectsSearched = false;
    m_WCSState = Success;
    HasWCS = true;

    qCDebug(KSTARS_FITS) << "Finished WCS Data processing...";

    return true;
#else
    return false;
#endif
}

bool FITSData::wcsToPixel(const SkyPoint &wcsCoord, QPointF &wcsPixelPoint, QPointF &wcsImagePoint)
{
#if !defined(KSTARS_LITE)
    int status, stat[NWCSFIX];
    double imgcrd[NWCSFIX], phi, pixcrd[NWCSFIX], theta, worldcrd[NWCSFIX];

    if (m_WCSHandle == nullptr)
    {
        m_LastError = i18n("No world coordinate systems found.");
        return false;
    }

    worldcrd[0] = wcsCoord.ra0().Degrees();
    worldcrd[1] = wcsCoord.dec0().Degrees();

    if ((status = wcss2p(m_WCSHandle, 1, 2, worldcrd, &phi, &theta, imgcrd, pixcrd, stat)) != 0)
    {
        m_LastError = QString("wcss2p error %1: %2.").arg(status).arg(wcs_errmsg[status]);
        return false;
    }

    wcsImagePoint.setX(imgcrd[0]);
    wcsImagePoint.setY(imgcrd[1]);

    wcsPixelPoint.setX(pixcrd[0]);
    wcsPixelPoint.setY(pixcrd[1]);

    return true;
#else
    Q_UNUSED(wcsCoord);
    Q_UNUSED(wcsPixelPoint);
    Q_UNUSED(wcsImagePoint);
    return false;
#endif
}

bool FITSData::pixelToWCS(const QPointF &wcsPixelPoint, SkyPoint &wcsCoord)
{
#if !defined(KSTARS_LITE)
    int status, stat[NWCSFIX];
    double imgcrd[NWCSFIX], phi, pixcrd[NWCSFIX], theta, world[NWCSFIX];

    if (m_WCSHandle == nullptr)
    {
        m_LastError = i18n("No world coordinate systems found.");
        return false;
    }

    pixcrd[0] = wcsPixelPoint.x();
    pixcrd[1] = wcsPixelPoint.y();

    if ((status = wcsp2s(m_WCSHandle, 1, 2, pixcrd, imgcrd, &phi, &theta, world, stat)) != 0)
    {
        m_LastError = QString("wcsp2s error %1: %2.").arg(status).arg(wcs_errmsg[status]);
        return false;
    }
    else
    {
        wcsCoord.setRA0(world[0] / 15.0);
        wcsCoord.setDec0(world[1]);
    }

    return true;
#else
    Q_UNUSED(wcsPixelPoint);
    Q_UNUSED(wcsCoord);
    return false;
#endif
}

#if !defined(KSTARS_LITE)
bool FITSData::searchObjects()
{
    return (Options::fitsCatalog() == CAT_SKYMAP) ? searchSkyMapObjects() : searchCatObjects();
}

bool FITSData::searchSkyMapObjects()
{
    if (m_ObjectsSearched)
        return true;

    m_ObjectsSearched = true;

    SkyPoint startPoint;
    SkyPoint endPoint;

    pixelToWCS(QPointF(0, 0), startPoint);
    pixelToWCS(QPointF(width() - 1, height() - 1), endPoint);

    return findObjectsInImage(startPoint, endPoint);
}

bool FITSData::searchCatObjects()
{
    if (m_CatObjectsSearched)
        return true;

    m_CatObjectsSearched = true;

    SkyPoint searchCenter;
    double radius;
    QPoint pt;
    bool ok = true;
    if (catROIRadius() > 0)
    {
        // A ROI has been set so this is a request where the user set a ROI
        pt = catROIPt();
        QPoint edgePt = QPoint(pt.x() + catROIRadius(), pt.y());
        SkyPoint searchEdge;
        ok = pixelToWCS(pt, searchCenter);
        if (ok)
            ok = pixelToWCS(edgePt, searchEdge);
        if (ok)
        {
            QVariant date;
            KSNumbers * num = nullptr;

            if (getRecordValue("DATE-OBS", date))
            {
                QString tsString(date.toString());
                tsString = tsString.remove('\'').trimmed();
                // Add Zulu time to indicate UTC
                tsString += "Z";

                QDateTime ts = QDateTime::fromString(tsString, Qt::ISODate);

                if (ts.isValid())
                    num = new KSNumbers(KStarsDateTime(ts).djd());
            }

            //Set to current time if the above does not work.
            if (num == nullptr)
                num = new KSNumbers(KStarsData::Instance()->ut().djd());

            searchCenter.updateCoordsNow(num);
            searchEdge.updateCoordsNow(num);
            radius = searchCenter.angularDistanceTo(&searchEdge).Degrees() * 60; // Arc minutes

            delete num;
        }
    }
    else
    {
        // No ROI setup so this is a first call to use a circle of 0.5 arcmins in the center of the image
        // Lets calculate the number of pixels that correspond to the 0.5 arcmin radius
        pt = QPoint((width() / 2) - 1, (height() / 2) - 1);
        ok = pixelToWCS(pt, searchCenter);
        if (ok)
        {
            radius = 1.0; // Use 1.0 arcmins as a starting point... not too big to avoid getting swamped with objects
            double raEdge = searchCenter.ra0().Degrees() + (radius / 60.0);
            double decEdge = searchCenter.dec0().Degrees();
            SkyPoint searchEdge(raEdge / 15.0, decEdge);
            QPointF edgePoint, pEdge;
            ok = wcsToPixel(searchEdge, pEdge, edgePoint);
            if (ok)
            {
                // Set the ROI which will be drawn
                const double radiusPix = std::hypot((pt.x() - pEdge.x()), pt.y() - pEdge.y());
                setCatSearchROI(pt, radiusPix);
            }
        }
    }
    if (!ok)
    {
        qCDebug(KSTARS_FITS) << "Unable to process Catalog Object request...";
        return false;
    }
    if (Options::fitsCatalog() == CAT_SIMBAD)
        return findSimbadObjectsInImage(searchCenter, radius);
    else
        return false;
}

bool FITSData::findWCSBounds(double &minRA, double &maxRA, double &minDec, double &maxDec)
{
    if (m_WCSHandle == nullptr)
    {
        m_LastError = i18n("No world coordinate systems found.");
        return false;
    }

    maxRA  = -1000;
    minRA  = 1000;
    maxDec = -1000;
    minDec = 1000;

    auto updateMinMax = [&](int x, int y)
    {
        // One coordinate per WCS axis: a color image has a third axis
        int stat[NWCSFIX];
        double imgcrd[NWCSFIX], phi, pixcrd[NWCSFIX] = {0}, theta, world[NWCSFIX];

        pixcrd[0] = x;
        pixcrd[1] = y;

        if (wcsp2s(m_WCSHandle, 1, 2, &pixcrd[0], &imgcrd[0], &phi, &theta, &world[0], &stat[0]))
            return;

        minRA = std::min(minRA, world[0]);
        maxRA = std::max(maxRA, world[0]);
        minDec = std::min(minDec, world[1]);
        maxDec = std::max(maxDec, world[1]);
    };

    // Find min and max values from edges
    for (int y = 0; y < height(); y++)
    {
        updateMinMax(0, y);
        updateMinMax(width() - 1, y);
    }

    for (int x = 1; x < width() - 1; x++)
    {
        updateMinMax(x, 0);
        updateMinMax(x, height() - 1);
    }

    // Check if either pole is in the image
    SkyPoint NCP(0, 90);
    SkyPoint SCP(0, -90);
    QPointF imagePoint, pPoint;
    if (wcsToPixel(NCP, pPoint, imagePoint))
    {
        if (pPoint.x() > 0 && pPoint.x() < width() && pPoint.y() > 0 && pPoint.y() < height())
        {
            maxDec = 90;
        }
    }
    if (wcsToPixel(SCP, pPoint, imagePoint))
    {
        if (pPoint.x() > 0 && pPoint.x() < width() && pPoint.y() > 0 && pPoint.y() < height())
        {
            minDec = -90;
        }
    }
    return true;
}
#endif

#if !defined(KSTARS_LITE)
bool FITSData::findObjectsInImage(SkyPoint startPoint, SkyPoint endPoint)
{
    if (KStarsData::Instance() == nullptr)
        return false;

    int w = width();
    int h = height();
    QVariant date;
    KSNumbers * num = nullptr;

    if (getRecordValue("DATE-OBS", date))
    {
        QString tsString(date.toString());
        tsString = tsString.remove('\'').trimmed();
        // Add Zulu time to indicate UTC
        tsString += "Z";

        QDateTime ts = QDateTime::fromString(tsString, Qt::ISODate);

        if (ts.isValid())
            num = new KSNumbers(KStarsDateTime(ts).djd());
    }

    //Set to current time if the above does not work.
    if (num == nullptr)
        num = new KSNumbers(KStarsData::Instance()->ut().djd());

    startPoint.updateCoordsNow(num);
    endPoint.updateCoordsNow(num);

    m_SkyObjects.clear();

    // Query the catalog independently of what is toggled on for the interactive Sky Map
    // display (e.g. "Show Stars" / "Show Deep Sky Objects"), since those settings have
    // nothing to do with whether the FITS Viewer should be able to annotate this image.
    QList < SkyObject * > list = KStarsData::Instance()->skyComposite()->findObjectsInArea(startPoint, endPoint, true);
    // Note: stars returned here already exclude unnamed catalog stars (see
    // StarComponent::objectsInArea), so what remains are bright, named field stars
    // worth annotating -- similar in spirit to astrometry.net's bright-star overlay.
    list.erase(std::remove_if(list.begin(), list.end(), [](SkyObject * oneObject)
    {
        int type = oneObject->type();
        return (type == SkyObject::PLANET || type == SkyObject::ASTEROID ||
                type == SkyObject::COMET || type == SkyObject::SUPERNOVA || type == SkyObject::MOON ||
                type == SkyObject::SATELLITE);
    }), list.end());

    // The named-star list above is small and curated (magnitude ~8 and brighter), so
    // it frequently has zero coverage in an arbitrary field. Also search KStars' much
    // deeper, on-demand-loaded star catalogs (which carry Henry Draper cross-refs) for
    // additional bright field stars, similar to astrometry.net's HD-catalog overlay.
    if (auto * stars = KStarsData::Instance()->skyComposite()->starComponent())
    {
        SkyPoint centerPoint;
        if (pixelToWCS(QPointF(w / 2.0, h / 2.0), centerPoint))
        {
            // pixelToWCS() only sets RA0/Dec0 (J2000); starsInAperture() filters
            // by angular distance using the apparent RA/Dec, so those must be
            // derived too or every star fails the distance check.
            centerPoint.updateCoordsNow(num);

            const double searchRadius = startPoint.angularDistanceTo(&endPoint).Degrees() / 2.0;
            QList < StarObject * > deepStars;
            stars->starsInAperture(deepStars, centerPoint, searchRadius, 10.0f);
            for (auto * star : deepStars)
            {
                // Skip stars already covered by the named-star list above, and
                // anonymous stars with no HD cross-reference (to avoid clutter).
                // Note: hasName() is *not* the right test here -- StarObject
                // synthesizes "HD ####" as the Name for any star that only has
                // an HD cross-reference (see StarObject's constructor), so
                // hasName() is true for exactly the stars this loop wants to
                // add. hasLatinName() correctly excludes that synthesized name.
                if (star->hasLatinName() || star->getHDIndex() <= 0)
                    continue;
                list.append(star);
            }
        }
    }

    // wcslib reads and writes one coordinate per WCS axis, and a color image has a third axis.
    double world[NWCSFIX] = {0}, phi, theta, imgcrd[NWCSFIX], pixcrd[NWCSFIX];
    int stat[NWCSFIX];
    for (auto &object : list)
    {
        world[0] = object->ra0().Degrees();
        world[1] = object->dec0().Degrees();

        if (wcss2p(m_WCSHandle, 1, 2, &world[0], &phi, &theta, &imgcrd[0], &pixcrd[0], &stat[0]) == 0)
        {
            //The X and Y are set to the found position if it does work.
            int x = pixcrd[0];
            int y = pixcrd[1];
            if (x > 0 && y > 0 && x < w && y < h)
            {
                auto * fitsObject = new FITSSkyObject(object, x, y);

                // For extended objects (galaxies, clusters, nebulae, etc.) with a
                // known angular size, derive the on-screen size/rotation of the
                // annotation ellipse by projecting a point on the major axis
                // through the same WCS transform used for the object's position.
                // This avoids having to reason by hand about image orientation
                // and parity conventions -- the WCS transform already encodes them.
                if (auto * dso = dynamic_cast < CatalogObject * > (object); dso && dso->a() > 0)
                {
                    const double decRad = world[1] * M_PI / 180.0;
                    const double cosDec = qMax(0.01, std::cos(decRad));
                    const double paRad = dso->pa() * M_PI / 180.0;
                    const double halfMajorDeg = dso->a() / 2.0 / 60.0;
                    const double halfMinorDeg = (dso->b() > 0 ? dso->b() : dso->a()) / 2.0 / 60.0;

                    double majorWorld[NWCSFIX] = {0}, minorWorld[NWCSFIX] = {0}, majorPix[NWCSFIX], minorPix[NWCSFIX];
                    majorWorld[0] = world[0] + halfMajorDeg * std::sin(paRad) / cosDec;
                    majorWorld[1] = world[1] + halfMajorDeg * std::cos(paRad);
                    minorWorld[0] = world[0] + halfMinorDeg * std::sin(paRad + M_PI_2) / cosDec;
                    minorWorld[1] = world[1] + halfMinorDeg * std::cos(paRad + M_PI_2);

                    if (wcss2p(m_WCSHandle, 1, 2, &majorWorld[0], &phi, &theta, &imgcrd[0], &majorPix[0], &stat[0]) == 0 &&
                            wcss2p(m_WCSHandle, 1, 2, &minorWorld[0], &phi, &theta, &imgcrd[0], &minorPix[0], &stat[0]) == 0)
                    {
                        const double dx = majorPix[0] - pixcrd[0];
                        const double dy = majorPix[1] - pixcrd[1];
                        const double majorRadiusPixels = std::hypot(dx, dy);
                        const double minorRadiusPixels = std::hypot(minorPix[0] - pixcrd[0], minorPix[1] - pixcrd[1]);
                        const double rotationDegrees = std::atan2(dy, dx) * 180.0 / M_PI;
                        fitsObject->setEllipse(majorRadiusPixels, minorRadiusPixels, rotationDegrees);
                    }
                }

                m_SkyObjects.append(fitsObject);
            }
        }
    }

    delete (num);
    return true;
}

// See https://simbad.u-strasbg.fr/Pages/guide/sim-q.htx and
//     https://simbad.u-strasbg.fr/Pages/guide/sim-url.htx
// for details of how to query Simbad and the various options
//
// Set the epoch from the datetime of the image and ensure that the reply is in this same epoch
bool FITSData::findSimbadObjectsInImage(SkyPoint searchCenter, double radius)
{
    m_CatObjects.clear();
    m_CatUpdateTable = false;

    // Query Simbad
    m_SimbadMirrors = CDSMirrors::baseUrls(CDSMirrors::Service::Simbad);
    m_SimbadMirrorIndex = 0;
    QUrl simbadURL = CDSMirrors::simbadUrl(m_SimbadMirrors.value(0), "/simbad/sim-coo");
    QUrlQuery simbadQuery(simbadURL.query());

    QString coord = QString("%1 %2").arg(searchCenter.ra0().toHMSString(true, true))
                    .arg(searchCenter.dec0().toDMSString(true, true, true));

    QString radiusStr = QString("%1").arg(radius * 60.0, 0, 'f', 5);
    m_CatObjQuery = QString("%1 %2").arg(coord).arg(radiusStr);

    coord.replace("+", "%2B"); // Need to replace the + otherwise it gets lost by URL processing

    QString epoch = QString("J%1").arg(m_DateTime.epoch());

    simbadQuery.addQueryItem("Coord", coord);
    simbadQuery.addQueryItem("Radius", radiusStr);
    simbadQuery.addQueryItem("Radius.unit", "arcsec");
    simbadQuery.addQueryItem("CooFrame", "ICRS");
    simbadQuery.addQueryItem("CooEpoch", epoch);
    simbadQuery.addQueryItem("output.format", "ASCII");
    simbadQuery.addQueryItem("output.max", QString("%1").arg(10000));
    simbadQuery.addQueryItem("list.otypesel", "on");
    simbadQuery.addQueryItem("otypedisp", "3"); // Use Simbad's 3 char object type
    simbadQuery.addQueryItem("list.coo1", "on"); // Display coord 1
    simbadQuery.addQueryItem("frame1", "ICRS");
    simbadQuery.addQueryItem("epoch1", "J2000");
    simbadQuery.addQueryItem("equi1", epoch);
    simbadQuery.addQueryItem("list.spsel", "off"); // Spectral Type
    simbadQuery.addQueryItem("list.sizesel", "on"); // Angular size
    simbadQuery.addQueryItem("list.bibsel", "off"); // Bibliography

    simbadURL.setQuery(simbadQuery);
    m_SimbadQueryURL = simbadURL;

    m_NetworkAccessManager.reset(new QNetworkAccessManager(nullptr));
    connect(m_NetworkAccessManager.get(), &QNetworkAccessManager::finished, this, &FITSData::simbadResponseReady);
    QNetworkReply *response = sendSimbadQuery();
    if (response->error() != QNetworkReply::NoError)
    {
        qCDebug(KSTARS_FITS) << "Error:" << response->errorString() << " occured querying SIMBAD with" << simbadURL;
        m_CatQueryInProgress = false;
        Q_EMIT catalogQueryFailed(i18n("Error querying Simbad"));
        return false;
    }

    m_CatQueryInProgress = true;
    m_CatQueryTimer.setSingleShot(true);
    connect(&m_CatQueryTimer, &QTimer::timeout, this, &FITSData::catTimeout);
    m_CatQueryTimer.start(60 * 1000);
    Q_EMIT loadingCatalogData();
    return true;
}

QNetworkReply * FITSData::sendSimbadQuery()
{
    // Send the same query to the current mirror
    QUrl url = m_SimbadQueryURL;
    const QUrl mirror(m_SimbadMirrors.value(m_SimbadMirrorIndex));
    if (mirror.isValid() && !mirror.host().isEmpty())
    {
        url.setScheme(mirror.scheme());
        url.setHost(mirror.host());
        url.setPort(mirror.port());
    }
    qCDebug(KSTARS_FITS) << "Simbad query:" << url;

    QNetworkReply *response = m_NetworkAccessManager->get(QNetworkRequest(url));
    CDSMirrors::abortAfter(response, CDSMirrors::requestTimeoutMs());
    return response;
}

void FITSData::catTimeout()
{
    m_CatQueryInProgress = false;
    QString text = i18n("Simbad query timed out");
    qCDebug(KSTARS_FITS) << text;
    Q_EMIT catalogQueryFailed(text);
}
#endif

// There are 3 types of responses... zero objects, 1 object and >1 objects. The formats are as follows:
// (Note that Line xx isn't part of the reply, these are added for convenience)
//
// Zero Objects
// Line 0 "!! No astronomical object found : "
//
// 1 Object
// Line 0 "C.D.S.  -  SIMBAD4 rel 1.8  -  2024.09.30CEST14:07:24"
// Line 1 ""
// Line 2 "coord 21:36:49 +57:31:23 (ICRS, J2024.7, 2000.0), radius: 5.71083 arcsec"
// Line 3 "------------------------------------------------------------------------"
// Line 4 ""
// Line 5 "Object EM* LkHA 349C  ---  RS*  ---  OID=@157406   (@@122902,11)  ---  coobox=594"
// Line 6 ""
// Line 7 "Coordinates(ICRS,ep=J2000,eq=J2024.7): 21 36 49.4008740691  +57 31 21.834541600 (Opt ) A [0.0658 0.0673 90] 2020yCat.1350....0G"
// Line 8 "Coordinates(FK4,ep=B1950,eq=1950): 21 35 17.0484337158  +57 17 51.458438447"
// Line 9 "Coordinates(Gal,ep=J2000,eq=2000): 099.0986092951232  +03.9548388170815"
// Line 10 "hierarchy counts: #parents=2, #children=0, #siblings=0"
// Line 11 "Proper motions: -2.232 -5.540 [0.087 0.086 90] A 2020yCat.1350....0G"
// Line 12 "Parallax: 1.0825 [0.0718] A 2020yCat.1350....0G"
// Line 13 "Radial Velocity: ~ [~ ~ ] ~ ~                  "
// Line 14 "Redshift: ~ [~ ~ ] ~ ~                  "
// Line 15 "cz: ~ [~ ~ ] ~ ~                  "
// Line 16 "Flux U : 19.219 [0.083] C 2010ApJ...710..597S"
// Line 17 "Flux V : 15.81 [0.01] B 2012MNRAS.426.2917G"
// Line 18 "Flux G : 14.948605 [0.007309] C 2020yCat.1350....0G"
// Line 19 "Flux R : 14.508 [0.030] C 2010ApJ...710..597S"
// Line 20 "Flux I : 13.094 [0.003] C 2010ApJ...710..597S"
// Line 21 "Flux J : 11.918 [0.022] C 2003yCat.2246....0C"
// Line 22 "Flux H : 10.914 [0.029] C 2003yCat.2246....0C"
// Line 23 "Flux K : 10.355 [0.021] C 2003yCat.2246....0C"
// Line 24 "Flux g : 16.702 [~] D 2020ApJS..249...18C"
// Line 25 "Flux r : 15.057 [~] D 2020ApJS..249...18C"
// Line 26 "Flux i : 14.84 [~] D 2012AJ....143...61N"
// Line 27 "Spectral type: K6 D 2006AJ....132.2135S"
// Line 28 "Morphological type: ~ ~ ~"
// Line 29 "Angular size:     ~     ~   ~ (~)  ~ ~"
// Line 30 ""
// Line 31 "Identifiers (12):"
// Line 32 "   ZTF J213649.40+573121.9              Gaia DR3 2178442322028512512         TIC 469533750                      "
// Line 33 "   CoKu LkHA 349 c                      EM* LkHA 349C                        2MASS J21364941+5731220            "
// Line 34 "   [SHB2004] Trumpler 37 14-141         [MSR2009] IC1396A-29                 [NSW2012] 125                      "
// Line 35 "   CXOIC1396A J213649.39+573122.1       [GFS2012] 173                        Gaia DR2 2178442322028512512       "
// Line 36 ""
// Line 37 "Bibcodes  1850-2024 () (20):"
// Line 38 "  2024MNRAS.532.2108S  2020ApJS..249...18C  2019ApJ...878....7M  2018MNRAS.478.5091F"
// Line 39 "  2012AJ....143...61N  2012MNRAS.426.2917G  2011ApJ...742...39S  2010ApJ...710..597S"
// Line 40 "  2009ApJ...690..683R  2009ApJ...702.1507M  2006AJ....132.2135S  2006ApJ...638..897S"
// Line 41 "  2005A&A...443..535V  2005AJ....130..188S  2004AJ....128..805S  2004ApJS..154..385R"
// Line 42 "  1997A&A...325.1001S  1996ApJ...463L.105M  1995A&A...299..464H  1979ApJS...41..743C"
// Line 43 ""
// Line 44 "Measures (distance:1  PLX:2  PM:2  ROT:1  V*:3  velocities:1  ):"
// Line 45 "distance:1PLX:2PM:2ROT:1V*:3velocities:1"
// Line 46 ""
// Line 47 "Notes (0) :"
// Line 48 ""
// Line 49 "================================================================================"
// Line 50 ""
// Line 51 ""
//
// >1 Objects
// Line 0 "C.D.S.  -  SIMBAD4 rel 1.8  -  2024.09.30CEST14:13:23"
// Line 1 ""
// Line 2 "coord 21:36:51 +57:31:13 (ICRS, J2024.7, 2000.0), radius: 11.42166 arcsec"
// Line 3 "-------------------------------------------------------------------------"
// Line 4 ""
// Line 5 "Number of objects : 2"
// Line 6 ""
// Line 7 "#|dist(asec)|            identifier             |typ|      coord1 (ICRS,J2000/J2024.7)      |Mag U |  Mag B  |  Mag V  |  Mag R  |  Mag I  |   ang. size   |#not"
// Line 8 "-|----------|-----------------------------------|---|---------------------------------------|------|---------|---------|---------|---------|---------------|----"
// Line 9 "1|      2.62|DOBASHI 3187                       |DNe|21 36 51.3 +57 31 12                   |     ~|     ~   |     ~   |     ~   |     ~   |    ~     ~    |   1"
// Line 10 "2|      3.19|EM* LkHA 349                       |Or*|21 36 50.7149106104 +57 31 10.580260473|     ~|15.13    |13.45    |12.88    |10.91    |    ~     ~    |   1"
// Line 11 "================================================================================"
// Line 12 ""
// Line 13 ""

#if !defined(KSTARS_LITE)
void FITSData::simbadResponseReady(QNetworkReply * simbadReply)
{
    // False if the query already timed out
    const bool queryActive = m_CatQueryInProgress;
    m_CatQueryTimer.stop();
    m_CatQueryInProgress = false;
    if (simbadReply->error() != QNetworkReply::NoError)
    {
        qCDebug(KSTARS_FITS) << "Error:" << simbadReply->errorString() << " occured in SIMBAD query reply";
        simbadReply->deleteLater();

        // SIMBAD is sometimes down, try its mirror
        if (queryActive && ++m_SimbadMirrorIndex < m_SimbadMirrors.count())
        {
            m_CatQueryInProgress = true;
            m_CatQueryTimer.start(60 * 1000);
            sendSimbadQuery();
            return;
        }

        m_CatQueryInProgress = false;
        Q_EMIT catalogQueryFailed(i18n("Error querying Simbad"));
        return;
    }

    CDSMirrors::reportSuccess(CDSMirrors::Service::Simbad, m_SimbadMirrors.value(m_SimbadMirrorIndex));

    auto data = simbadReply->readAll();
    QString dataStr = QString(data);

    // Break the line into comma-separated components
    int numObjs = 0;
    bool ok;
    QString name, type, coord, sizeStr;
    double dist = 0, magnitude = 0;
    int num = 0;
    QStringList replyLines = dataStr.split(QLatin1Char('\n'));
    int dataRow = -1;
    for (int i = 0; i < replyLines.size(); i++)
    {
        // qCDebug(KSTARS_FITS) << "Line" << i << replyLines[i];
        if (i == 0 && replyLines[i].contains("No astronomical object found : "))
            // No objects in the reply so we can just ignore the rest of the data
            break;
        if (i == 2)
        {
            // Check that the query coord & radius match the reply - otherwise ignore...
            QString replyStr;
            QStringList replyData = replyLines[i].split(QLatin1Char(' '));
            if (replyData.size() == 9 && replyData[0] == "coord" && replyData[6] == "radius:")
                replyStr = QString("%1 %2 %3").arg(replyData[1]).arg(replyData[2]).arg(replyData[7]);
            if (replyStr != m_CatObjQuery)
            {
                qCDebug(KSTARS_FITS) << "Simbad query:" << m_CatObjQuery << "Reply:" << replyStr << ". Ignoring...";
                break;
            }
        }
        else if (i == 5)
        {
            if (replyLines[i].contains("Number of objects : "))
                numObjs = QString(replyLines[i].mid(20)).toInt(&ok);
            else if (replyLines[i].startsWith("Object "))
            {
                // Dealing with a single object
                num = numObjs = 1;
                const int firstBreak = replyLines[i].indexOf("---");
                const int secondBreak = replyLines[i].indexOf("---", firstBreak + 3);
                name = replyLines[i].mid(7, firstBreak - 7).trimmed();
                type = replyLines[i].mid(firstBreak + 3, secondBreak - firstBreak - 3).trimmed();
            }
            else
            {
                qCDebug(KSTARS_FITS) << "Bad Simbad Reply, Ignoring...";
                break;
            }
        }
        else if (numObjs == 1 && i >= 7)
        {
            if (replyLines[i].startsWith("Coordinates(ICRS"))
            {
                QStringList replyData = replyLines[i].split(QLatin1Char(' '));
                if (replyData.size() >= 8)
                    coord = replyData[1] + " " + replyData[2] + " " + replyData[3] + " " +
                            replyData[5] + " " + replyData[6] + " " + replyData[7];
            }
            else if (replyLines[i].startsWith("Flux V :"))
            {
                QStringList replyData = replyLines[i].split(QLatin1Char(' '));
                if (replyData.size() >= 4)
                    magnitude = QString(replyData[3]).toDouble(&ok);
            }
            else if (replyLines[i].startsWith("Angular size:"))
                sizeStr = replyLines[i].mid(13, replyLines[i].indexOf("~") - 13).trimmed();
            else if (replyLines[i].startsWith("=========================================="))
            {
                // End of data so add the object
                if (addCatObject(num, name, type, coord, dist, magnitude, sizeStr))
                    dataRow++;
            }
        }
        else if (numObjs > 1 && i >= 9)
        {
            // These are the data lines - 1 per object
            QStringList replyData = replyLines[i].split(QLatin1Char('|'));
            num = 0;
            name = type = coord = sizeStr = "";
            magnitude = dist = 0.0;
            for (int j = 0; j < replyData.size(); j++)
            {
                if (j == 0)
                    num = QString(replyData[j]).toInt(&ok);
                else if (j == 1)
                    dist = QString(replyData[j]).toDouble(&ok) / 60.0; // Convert from arcsecs to arcmins
                else if (j == 2)
                    name = (QString(replyData[j]).trimmed());
                else if (j == 3)
                    type = QString(replyData[j]).trimmed();
                else if (j == 4)
                    coord = QString(replyData[j]).trimmed();
                else if (j == 7) // Mag V
                    magnitude = QString(replyData[j]).toDouble(&ok);
                else if (j == 10) // Angular size
                    sizeStr = QString(replyData[j]).trimmed();
            }

            if (num == 0 || name.isEmpty() || type.isEmpty() || coord.isEmpty())
                continue;

            if (addCatObject(num, name, type, coord, dist, magnitude, sizeStr))
                dataRow++;
        }
    }
    if (numObjs != ++dataRow)
        qCDebug(KSTARS_FITS) << "Simbad Header rows:" << numObjs << ". Data rows:" << dataRow;
    // Signal fitsview to update based on new data. Fitsview will signal fitstab
    m_CatObjectsSearched = false;
    // Signal FITSView that there is new data to process
    Q_EMIT dataChanged();
    // Signal FITSTab that there is new data to process
    Q_EMIT loadedCatalogData();
    simbadReply->deleteLater();
}
#endif

bool FITSData::addCatObject(const int num, const QString name, const QString type, const QString coord, const double dist,
                            const double magnitude, const QString sizeStr)
{
    bool ok;
    dms r(0.0), d(0.0);

    QStringList split = coord.split(QLatin1Char(' '));
    if (split.size() != 6)
    {
        qCDebug(KSTARS_FITS) << "Coordinates for " << name << "invalid: " << coord;
        return false;
    }

    QString raStr = QString("%1 %2 %3").arg(split[0]).arg(split[1]).arg(split[2]);
    QString decStr = QString("%1 %2 %3").arg(split[3]).arg(split[4]).arg(split[5]);
    ok = r.setFromString(raStr, false); // angle in hours
    if (ok)
        ok = d.setFromString(decStr, true); // angle in degrees
    if (!ok)
    {
        qCDebug(KSTARS_FITS) << "Coordinates for " << name << "invalid: " << coord;
        return false;
    }

    double size = 0.0;
    if (!sizeStr.contains("~"))
    {
        QStringList sizeSplit = sizeStr.split(QLatin1Char(' '));
        if (sizeSplit.size() >= 1)
            // Take the first (major axis) size. Note sometimes there's a double space between axes so
            // number of elements can be 3.
            size = QString(sizeSplit[0]).toDouble(&ok);
        else
            qCDebug(KSTARS_FITS) << "Angular size for " << name << "invalid: " << sizeStr;
    }
    CatObject catObject;
    catObject.num = num;
    catObject.catType = CAT_SIMBAD;
    catObject.name = name;
    catObject.typeCode = type;
    catObject.typeLabel = getCatObjectLabel(type);
    catObject.r = r;
    catObject.d = d;
    catObject.dist = dist;
    catObject.magnitude = magnitude;
    catObject.size = size;
    catObject.highlight = false;
    catObject.show = getCatObjectFilter(type);

    // One coordinate per WCS axis: a color image has a third axis
    double world[NWCSFIX] = {0}, phi, theta, imgcrd[NWCSFIX], pixcrd[NWCSFIX];
    int stat[NWCSFIX];

    world[0] = r.Degrees();
    world[1] = d.Degrees();

    int status = wcss2p(m_WCSHandle, 1, 2, &world[0], &phi, &theta, &imgcrd[0], &pixcrd[0], &stat[0]);
    if (status != 0)
    {
        qCDebug(KSTARS_FITS) << QString("wcss2p error processing object %1 %2: %3.").arg(name).arg(status).arg(wcs_errmsg[status]);
        return false;
    }

    //X and Y are set to the found position if in image
    double x = pixcrd[0];
    double y = pixcrd[1];
    if (x > 0 && y > 0 && x < width() && y < height())
    {
        catObject.x = x;
        catObject.y = y;
        m_CatObjects.append(catObject);
    }
    return true;
}

void FITSData::setCatObjectsFilters(const QStringList filters)
{
    m_CatObjectsFilters = filters;
}

#if !defined(KSTARS_LITE)
void FITSData::setCatSearchROI(const QPoint searchCenter, const int radius)
{
    m_CatROIPt = searchCenter;
    m_CatROIRadius = radius;
    Q_UNUSED(searchCenter);
    Q_UNUSED(radius);
}
#endif

#if !defined(KSTARS_LITE)
QString FITSData::getCatObjectLabel(const QString code) const
{
    QString label;
    if (code != "")
    {
        for (int i = 0; i < MAX_CAT_OBJ_TYPES; i++)
        {
            if (code == catObjTypes[i].code)
            {
                label = catObjTypes[i].label;
                break;
            }
            else if (code == catObjTypes[i].candidateCode)
            {
                label = catObjTypes[i].label + "_Cand";
                break;
            }
        }
    }
    return label;
}
#endif

#if !defined(KSTARS_LITE)
bool FITSData::getCatObjectFilter(const QString type) const
{
    if (m_CatObjectsFilters.isEmpty() || m_CatObjectsFilters.contains(type))
        return true;
    return false;
}
#endif

void FITSData::filterCatObjects()
{
#if !defined(KSTARS_LITE)
    bool changed = false;
    for (int i = 0; i < m_CatObjects.size(); i++)
    {
        bool showState = getCatObjectFilter(m_CatObjects[i].typeCode);
        if (m_CatObjects[i].show != showState)
        {
            changed = true;
            m_CatObjects[i].show = showState;
        }
    }
    if (changed)
        Q_EMIT dataChanged();
#endif
}

bool FITSData::highlightCatObject(const int hilite, const int lolite)
{
#if !defined(KSTARS_LITE)
    if (hilite < 0 || hilite >= m_CatObjects.size())
        return false;

    // Lowlight previous highlighted catalog object if passed
    if (lolite >= 0 && lolite < m_CatObjects.size())
        m_CatObjects[lolite].highlight = false;
    else
    {
        // Loop through data to find current highlighted item
        for (int i = 0; i < m_CatObjects.size(); i++)
        {
            if (m_CatObjects[i].highlight)
            {
                m_CatObjects[i].highlight = false;
                break;
            }
        }
    }

    // Highlight the catalog object
    m_CatObjects[hilite].highlight = true;
#endif
    return true;
}

int FITSData::getFlipVCounter() const
{
    return flipVCounter;
}

void FITSData::setFlipVCounter(int value)
{
    flipVCounter = value;
}

int FITSData::getFlipHCounter() const
{
    return flipHCounter;
}

void FITSData::setFlipHCounter(int value)
{
    flipHCounter = value;
}

int FITSData::getRotCounter() const
{
    return rotCounter;
}

void FITSData::setRotCounter(int value)
{
    rotCounter = value;
}

/* Rotate an image by 90, 180, or 270 degrees, with an optional
 * reflection across the vertical or horizontal axis.
 * verbose generates extra info on stdout.
 * return nullptr if successful or rotated image.
 */
template < typename T >
bool FITSData::rotFITS(int rotate, int mirror)
{
    int ny, nx;
    int x1, y1, x2, y2;
    uint8_t * rotimage = nullptr;
    int offset        = 0;

    if (rotate == 1)
        rotate = 90;
    else if (rotate == 2)
        rotate = 180;
    else if (rotate == 3)
        rotate = 270;
    else if (rotate < 0)
        rotate = rotate + 360;

    nx = m_Statistics.width;
    ny = m_Statistics.height;

    int BBP = m_Statistics.bytesPerPixel;

    /* Allocate buffer for rotated image */
    rotimage = new uint8_t[m_Statistics.samples_per_channel * m_Statistics.channels * BBP];

    if (rotimage == nullptr)
    {
        qWarning() << "Unable to allocate memory for rotated image buffer!";
        return false;
    }

    auto * rotBuffer = reinterpret_cast < T * > (rotimage);
    auto * buffer    = reinterpret_cast < T * > (m_ImageBuffer);

    /* Mirror image without rotation */
    if (rotate < 45 && rotate > -45)
    {
        if (mirror == 1)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (x1 = 0; x1 < nx; x1++)
                {
                    x2 = nx - x1 - 1;
                    for (y1 = 0; y1 < ny; y1++)
                        rotBuffer[(y1 * nx) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
        else if (mirror == 2)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    y2 = ny - y1 - 1;
                    for (x1 = 0; x1 < nx; x1++)
                        rotBuffer[(y2 * nx) + x1 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
        else
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    for (x1 = 0; x1 < nx; x1++)
                        rotBuffer[(y1 * nx) + x1 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
    }

    /* Rotate by 90 degrees */
    else if (rotate >= 45 && rotate < 135)
    {
        if (mirror == 1)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    x2 = ny - y1 - 1;
                    for (x1 = 0; x1 < nx; x1++)
                    {
                        y2                                 = nx - x1 - 1;
                        rotBuffer[(y2 * ny) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                    }
                }
            }
        }
        else if (mirror == 2)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    for (x1 = 0; x1 < nx; x1++)
                        rotBuffer[(x1 * ny) + y1 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
        else
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    x2 = ny - y1 - 1;
                    for (x1 = 0; x1 < nx; x1++)
                    {
                        y2                                 = x1;
                        rotBuffer[(y2 * ny) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                    }
                }
            }
        }

        m_Statistics.width  = ny;
        m_Statistics.height = nx;
    }

    /* Rotate by 180 degrees */
    else if (rotate >= 135 && rotate < 225)
    {
        if (mirror == 1)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    y2 = ny - y1 - 1;
                    for (x1 = 0; x1 < nx; x1++)
                        rotBuffer[(y2 * nx) + x1 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
        else if (mirror == 2)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (x1 = 0; x1 < nx; x1++)
                {
                    x2 = nx - x1 - 1;
                    for (y1 = 0; y1 < ny; y1++)
                        rotBuffer[(y1 * nx) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
        else
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    y2 = ny - y1 - 1;
                    for (x1 = 0; x1 < nx; x1++)
                    {
                        x2                                 = nx - x1 - 1;
                        rotBuffer[(y2 * nx) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                    }
                }
            }
        }
    }

    /* Rotate by 270 degrees */
    else if (rotate >= 225 && rotate < 315)
    {
        if (mirror == 1)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    for (x1 = 0; x1 < nx; x1++)
                        rotBuffer[(x1 * ny) + y1 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
        else if (mirror == 2)
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    x2 = ny - y1 - 1;
                    for (x1 = 0; x1 < nx; x1++)
                    {
                        y2                                 = nx - x1 - 1;
                        rotBuffer[(y2 * ny) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                    }
                }
            }
        }
        else
        {
            for (int i = 0; i < m_Statistics.channels; i++)
            {
                offset = m_Statistics.samples_per_channel * i;
                for (y1 = 0; y1 < ny; y1++)
                {
                    x2 = y1;
                    for (x1 = 0; x1 < nx; x1++)
                    {
                        y2                                 = nx - x1 - 1;
                        rotBuffer[(y2 * ny) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                    }
                }
            }
        }

        m_Statistics.width  = ny;
        m_Statistics.height = nx;
    }

    /* If rotating by more than 315 degrees, assume top-bottom reflection */
    else if (rotate >= 315 && mirror)
    {
        for (int i = 0; i < m_Statistics.channels; i++)
        {
            offset = m_Statistics.samples_per_channel * i;
            for (y1 = 0; y1 < ny; y1++)
            {
                for (x1 = 0; x1 < nx; x1++)
                {
                    x2                                 = y1;
                    y2                                 = x1;
                    rotBuffer[(y2 * ny) + x2 + offset] = buffer[(y1 * nx) + x1 + offset];
                }
            }
        }
    }

    delete[] m_ImageBuffer;
    m_ImageBuffer = rotimage;

    return true;
}

void FITSData::rotWCSFITS(int angle, int mirror)
{
    int status = 0;
    char comment[100];
    double ctemp1, ctemp2, ctemp3, ctemp4, naxis1, naxis2;
    int WCS_DECIMALS = 6;

    naxis1 = m_Statistics.width;
    naxis2 = m_Statistics.height;

    if (fits_read_key_dbl(fptr, "CD1_1", &ctemp1, comment, &status))
    {
        // No WCS keywords
        return;
    }

    /* Reset CROTAn and CD matrix if axes have been exchanged */
    if (angle == 90)
    {
        if (!fits_read_key_dbl(fptr, "CROTA1", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "CROTA1", ctemp1 + 90.0, WCS_DECIMALS, comment, &status);

        if (!fits_read_key_dbl(fptr, "CROTA2", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "CROTA2", ctemp1 + 90.0, WCS_DECIMALS, comment, &status);
    }

    status = 0;

    /* Negate rotation angle if mirrored */
    if (mirror != 0)
    {
        if (!fits_read_key_dbl(fptr, "CROTA1", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "CROTA1", -ctemp1, WCS_DECIMALS, comment, &status);

        if (!fits_read_key_dbl(fptr, "CROTA2", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "CROTA2", -ctemp1, WCS_DECIMALS, comment, &status);

        status = 0;

        if (!fits_read_key_dbl(fptr, "LTM1_1", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "LTM1_1", -ctemp1, WCS_DECIMALS, comment, &status);

        status = 0;

        if (!fits_read_key_dbl(fptr, "CD1_1", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "CD1_1", -ctemp1, WCS_DECIMALS, comment, &status);

        if (!fits_read_key_dbl(fptr, "CD1_2", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "CD1_2", -ctemp1, WCS_DECIMALS, comment, &status);

        if (!fits_read_key_dbl(fptr, "CD2_1", &ctemp1, comment, &status))
            fits_update_key_dbl(fptr, "CD2_1", -ctemp1, WCS_DECIMALS, comment, &status);
    }

    status = 0;

    /* Unbin CRPIX and CD matrix */
    if (!fits_read_key_dbl(fptr, "LTM1_1", &ctemp1, comment, &status))
    {
        if (ctemp1 != 1.0)
        {
            if (!fits_read_key_dbl(fptr, "LTM2_2", &ctemp2, comment, &status))
                if (ctemp1 == ctemp2)
                {
                    double ltv1 = 0.0;
                    double ltv2 = 0.0;
                    status      = 0;
                    if (!fits_read_key_dbl(fptr, "LTV1", &ltv1, comment, &status))
                        fits_delete_key(fptr, "LTV1", &status);
                    if (!fits_read_key_dbl(fptr, "LTV2", &ltv2, comment, &status))
                        fits_delete_key(fptr, "LTV2", &status);

                    status = 0;

                    if (!fits_read_key_dbl(fptr, "CRPIX1", &ctemp3, comment, &status))
                        fits_update_key_dbl(fptr, "CRPIX1", (ctemp3 - ltv1) / ctemp1, WCS_DECIMALS, comment, &status);

                    if (!fits_read_key_dbl(fptr, "CRPIX2", &ctemp3, comment, &status))
                        fits_update_key_dbl(fptr, "CRPIX2", (ctemp3 - ltv2) / ctemp1, WCS_DECIMALS, comment, &status);

                    status = 0;

                    if (!fits_read_key_dbl(fptr, "CD1_1", &ctemp3, comment, &status))
                        fits_update_key_dbl(fptr, "CD1_1", ctemp3 / ctemp1, WCS_DECIMALS, comment, &status);

                    if (!fits_read_key_dbl(fptr, "CD1_2", &ctemp3, comment, &status))
                        fits_update_key_dbl(fptr, "CD1_2", ctemp3 / ctemp1, WCS_DECIMALS, comment, &status);

                    if (!fits_read_key_dbl(fptr, "CD2_1", &ctemp3, comment, &status))
                        fits_update_key_dbl(fptr, "CD2_1", ctemp3 / ctemp1, WCS_DECIMALS, comment, &status);

                    if (!fits_read_key_dbl(fptr, "CD2_2", &ctemp3, comment, &status))
                        fits_update_key_dbl(fptr, "CD2_2", ctemp3 / ctemp1, WCS_DECIMALS, comment, &status);

                    status = 0;

                    fits_delete_key(fptr, "LTM1_1", &status);
                    fits_delete_key(fptr, "LTM1_2", &status);
                }
        }
    }

    status = 0;

    /* Reset CRPIXn */
    if (!fits_read_key_dbl(fptr, "CRPIX1", &ctemp1, comment, &status) &&
            !fits_read_key_dbl(fptr, "CRPIX2", &ctemp2, comment, &status))
    {
        if (mirror != 0)
        {
            if (angle == 0)
                fits_update_key_dbl(fptr, "CRPIX1", naxis1 - ctemp1, WCS_DECIMALS, comment, &status);
            else if (angle == 90)
            {
                fits_update_key_dbl(fptr, "CRPIX1", naxis2 - ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CRPIX2", naxis1 - ctemp1, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 180)
            {
                fits_update_key_dbl(fptr, "CRPIX1", ctemp1, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CRPIX2", naxis2 - ctemp2, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 270)
            {
                fits_update_key_dbl(fptr, "CRPIX1", ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CRPIX2", ctemp1, WCS_DECIMALS, comment, &status);
            }
        }
        else
        {
            if (angle == 90)
            {
                fits_update_key_dbl(fptr, "CRPIX1", naxis2 - ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CRPIX2", ctemp1, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 180)
            {
                fits_update_key_dbl(fptr, "CRPIX1", naxis1 - ctemp1, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CRPIX2", naxis2 - ctemp2, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 270)
            {
                fits_update_key_dbl(fptr, "CRPIX1", ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CRPIX2", naxis1 - ctemp1, WCS_DECIMALS, comment, &status);
            }
        }
    }

    status = 0;

    /* Reset CDELTn (degrees per pixel) */
    if (!fits_read_key_dbl(fptr, "CDELT1", &ctemp1, comment, &status) &&
            !fits_read_key_dbl(fptr, "CDELT2", &ctemp2, comment, &status))
    {
        if (mirror != 0)
        {
            if (angle == 0)
                fits_update_key_dbl(fptr, "CDELT1", -ctemp1, WCS_DECIMALS, comment, &status);
            else if (angle == 90)
            {
                fits_update_key_dbl(fptr, "CDELT1", -ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CDELT2", -ctemp1, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 180)
            {
                fits_update_key_dbl(fptr, "CDELT1", ctemp1, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CDELT2", -ctemp2, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 270)
            {
                fits_update_key_dbl(fptr, "CDELT1", ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CDELT2", ctemp1, WCS_DECIMALS, comment, &status);
            }
        }
        else
        {
            if (angle == 90)
            {
                fits_update_key_dbl(fptr, "CDELT1", -ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CDELT2", ctemp1, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 180)
            {
                fits_update_key_dbl(fptr, "CDELT1", -ctemp1, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CDELT2", -ctemp2, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 270)
            {
                fits_update_key_dbl(fptr, "CDELT1", ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CDELT2", -ctemp1, WCS_DECIMALS, comment, &status);
            }
        }
    }

    /* Reset CD matrix, if present */
    ctemp1 = 0.0;
    ctemp2 = 0.0;
    ctemp3 = 0.0;
    ctemp4 = 0.0;
    status = 0;
    if (!fits_read_key_dbl(fptr, "CD1_1", &ctemp1, comment, &status))
    {
        fits_read_key_dbl(fptr, "CD1_2", &ctemp2, comment, &status);
        fits_read_key_dbl(fptr, "CD2_1", &ctemp3, comment, &status);
        fits_read_key_dbl(fptr, "CD2_2", &ctemp4, comment, &status);
        status = 0;
        if (mirror != 0)
        {
            if (angle == 0)
            {
                fits_update_key_dbl(fptr, "CD1_2", -ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_1", -ctemp3, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 90)
            {
                fits_update_key_dbl(fptr, "CD1_1", -ctemp4, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD1_2", -ctemp3, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_1", -ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_2", -ctemp1, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 180)
            {
                fits_update_key_dbl(fptr, "CD1_1", ctemp1, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD1_2", ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_1", -ctemp3, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_2", -ctemp4, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 270)
            {
                fits_update_key_dbl(fptr, "CD1_1", ctemp4, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD1_2", ctemp3, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_1", ctemp3, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_2", ctemp1, WCS_DECIMALS, comment, &status);
            }
        }
        else
        {
            if (angle == 90)
            {
                fits_update_key_dbl(fptr, "CD1_1", -ctemp4, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD1_2", -ctemp3, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_1", ctemp1, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_2", ctemp1, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 180)
            {
                fits_update_key_dbl(fptr, "CD1_1", -ctemp1, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD1_2", -ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_1", -ctemp3, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_2", -ctemp4, WCS_DECIMALS, comment, &status);
            }
            else if (angle == 270)
            {
                fits_update_key_dbl(fptr, "CD1_1", ctemp4, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD1_2", ctemp3, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_1", -ctemp2, WCS_DECIMALS, comment, &status);
                fits_update_key_dbl(fptr, "CD2_2", -ctemp1, WCS_DECIMALS, comment, &status);
            }
        }
    }

    /* Delete any polynomial solution */
    /* (These could maybe be switched, but I don't want to work them out yet */
    status = 0;
    if (!fits_read_key_dbl(fptr, "CO1_1", &ctemp1, comment, &status))
    {
        int i;
        char keyword[16];

        for (i = 1; i < 13; i++)
        {
            sprintf(keyword, "CO1_%d", i);
            fits_delete_key(fptr, keyword, &status);
        }
        for (i = 1; i < 13; i++)
        {
            sprintf(keyword, "CO2_%d", i);
            fits_delete_key(fptr, keyword, &status);
        }
    }

}

uint8_t * FITSData::getWritableImageBuffer()
{
    return m_ImageBuffer;
}

uint8_t const * FITSData::getImageBuffer() const
{
    return m_ImageBuffer;
}

void FITSData::setImageBuffer(uint8_t * buffer)
{
    delete[] m_ImageBuffer;
    m_ImageBuffer = buffer;
}

bool FITSData::checkDebayerFITS()
{
    int status = 0;
    char bayerPattern[64], roworder[64];

    // Let's search for BAYERPAT keyword, if it's not found we return as there is no bayer pattern in this image
    if (fits_read_keyword(fptr, "BAYERPAT", bayerPattern, nullptr, &status))
        return false;

    if (m_Statistics.dataType != TUSHORT && m_Statistics.dataType != TBYTE)
    {
        m_LastError = i18n("Only 8 and 16 bits bayered images supported.");
        return false;
    }
    QString pattern(bayerPattern);
    pattern = pattern.remove('\'').trimmed();

    if (!BayerUtils::bayerPatternValid(pattern))
    {
        m_LastError = i18n("Unknown bayer pattern %1", pattern);
        return false;
    }

    QString order;
    // Search for ROWORDER keyword, this is optional
    status = 0;
    if (!fits_read_keyword(fptr, "ROWORDER", roworder, nullptr, &status))
        order = QString(roworder);

    order = order.remove('\'').trimmed();

    if (order == "BOTTOM-UP" && !(m_Statistics.height % 2))
    {
        if (pattern == "RGGB")
            pattern = "GBRG";
        else if (pattern == "GBRG")
            pattern = "RGGB";
        else if (pattern == "GRBG")
            pattern = "BGGR";
        else if (pattern == "BGGR")
            pattern = "GRBG";
        else
        {
            m_LastError = i18n("Unsupported bayer pattern %1", pattern);
            return false;
        }
    }

    int offsetX = 0, offsetY = 0;
    status = 0;
    fits_read_key(fptr, TINT, "XBAYROFF", &offsetX, nullptr, &status);
    status = 0;
    fits_read_key(fptr, TINT, "YBAYROFF", &offsetY, nullptr, &status);

    if (offsetX == 1)
    {
        // This may leave odd values in the 0th column if the color filter is not there
        // in the sensor, but otherwise should process the offset correctly.
        // Only offsets of 0 or 1 are implemented in debayer_8bit() and debayer_16bit().
        if (pattern == "RGGB")
            pattern = "GRBG";
        else if (pattern == "GBRG")
            pattern = "BGGR";
        else if (pattern == "GRBG")
            pattern = "RGGB";
        else if (pattern == "BGGR")
            pattern = "GBRG";
        else
        {
            m_LastError = i18n("Unsupported bayer pattern %1", pattern);
            return false;
        }

        offsetX = 0;
    }
    if (offsetX != 0 || offsetY > 1 || offsetY < 0)
    {
        m_LastError = i18n("Unsupported bayer offsets %1 %2.", offsetX, offsetY);
        return false;
    }

    BayerParameters params;
    getBayerParams(&params);
    QVariant algo;
    if (params.engine == DebayerEngine::DC1394)
    {
        if (!params.params.canConvert < DC1394Params > ())
        {
            m_LastError = i18n("Invalid dc1394 debayer parameters.");
            return false;
        }

        const DC1394Params dc1394Params = params.params.value < DC1394Params > ();
        algo = QVariant::fromValue(dc1394Params.params.method);
    }
    else if (params.engine == DebayerEngine::OpenCV)
    {
        if (!params.params.canConvert < OpenCVParams > ())
        {
            m_LastError = i18n("Invalid OpenCV debayer parameters.");
            return false;
        }

        const OpenCVParams cvParams = params.params.value < OpenCVParams > ();
        algo = QVariant::fromValue(cvParams.algo);
    }
    else
    {
        m_LastError = i18n("Invalid debayer engine");
        return false;
    }

    debayerParams = setupBayerParams(params.engine, pattern, algo, offsetX, offsetY);

    HasDebayer = true;

    return true;
}

// Setup debayer params for XISF images
bool FITSData::checkDebayerXISF(const QString pattern)
{
    if (m_Statistics.dataType != TUSHORT && m_Statistics.dataType != TBYTE)
    {
        m_LastError = i18n("Only 8 and 16 bits bayered images supported.");
        return false;
    }

    if (!BayerUtils::bayerPatternValid(pattern))
    {
        m_LastError = i18n("Unknown bayer pattern %1", pattern);
        return false;
    }

    BayerParameters params;
    getBayerParams(&params);
    QVariant algo;
    if (params.engine == DebayerEngine::DC1394)
    {
        if (!params.params.canConvert < DC1394Params > ())
        {
            m_LastError = i18n("Invalid dc1394 debayer parameters.");
            return false;
        }

        const DC1394Params dc1394Params = params.params.value < DC1394Params > ();
        algo = QVariant::fromValue(dc1394Params.params.method);
    }
    else if (params.engine == DebayerEngine::OpenCV)
    {
        if (!params.params.canConvert < OpenCVParams > ())
        {
            m_LastError = i18n("Invalid OpenCV debayer parameters.");
            return false;
        }

        const OpenCVParams cvParams = params.params.value < OpenCVParams > ();
        algo = QVariant::fromValue(cvParams.algo);
    }
    else
    {
        m_LastError = i18n("Invalid debayer engine");
        return false;
    }

    int offsetX = 0, offsetY = 0;
    debayerParams = setupBayerParams(params.engine, pattern, algo, offsetX, offsetY);
    HasDebayer = true;
    return true;
}

// Check whether a stack sub needs debayering
#if !defined (KSTARS_LITE)
bool FITSData::stackCheckDebayerFITS(BayerParameters &params)
{
    int status = 0;
    char bayerPattern[64], roworder[64];

    // Let's search for BAYERPAT keyword, if it's not found we return as there is no bayer pattern in this image
    if (fits_read_keyword(m_Stackfptr, "BAYERPAT", bayerPattern, nullptr, &status))
        return false;

    if (m_StackStatistics.stats.dataType != TUSHORT && m_StackStatistics.stats.dataType != TBYTE)
    {
        qCDebug(KSTARS_FITS) << QString("Only 8 and 16 bit bayered images supported. Continuing as greyscale...");
        return false;
    }
    QString pattern(bayerPattern);
    pattern = pattern.remove('\'').trimmed();

    if (!BayerUtils::bayerPatternValid(pattern))
    {
        qCDebug(KSTARS_FITS) << QString("Unknown bayer pattern %1").arg(pattern);
        return false;
    }

    QString order;
    status = 0;
    if (!fits_read_keyword(m_Stackfptr, "ROWORDER", roworder, nullptr, &status))
        order = QString(roworder);

    order = order.remove('\'').trimmed();

    if (order == "BOTTOM-UP" && !(m_StackStatistics.stats.height % 2))
    {
        if (pattern == "RGGB")
            pattern = "GBRG";
        else if (pattern == "GBRG")
            pattern = "RGGB";
        else if (pattern == "GRBG")
            pattern = "BGGR";
        else if (pattern == "BGGR")
            pattern = "GRBG";
        else
        {
            qCDebug(KSTARS_FITS) << QString("Unsupported bayer pattern %1").arg(pattern);
            return false;
        }
    }

    int offsetX = 0, offsetY = 0;
    status = 0;
    fits_read_key(m_Stackfptr, TINT, "XBAYROFF", &offsetX, nullptr, &status);
    status = 0;
    fits_read_key(m_Stackfptr, TINT, "YBAYROFF", &offsetY, nullptr, &status);

    if (offsetX == 1)
    {
        // This may leave odd values in the 0th column if the color filter is not there
        // in the sensor, but otherwise should process the offset correctly.
        // Only offsets of 0 or 1 are implemented in debayer_8bit() and debayer_16bit().
        if (pattern == "RGGB")
            pattern = "GRBG";
        else if (pattern == "GBRG")
            pattern = "BGGR";
        else if (pattern == "GRBG")
            pattern = "RGGB";
        else if (pattern == "BGGR")
            pattern = "GBRG";
        else
        {
            qCDebug(KSTARS_FITS) << QString("Unsupported bayer pattern %1").arg(pattern);
            return false;
        }

        offsetX = 0;
    }
    if (offsetX != 0 || offsetY > 1 || offsetY < 0)
    {
        qCDebug(KSTARS_FITS) << QString("Unsupported bayer offsets %1 %2.").arg(offsetX).arg(offsetY);
        return false;
    }

    QVariant algo;
    if (params.engine == DebayerEngine::DC1394)
    {
        if (!params.params.canConvert < DC1394Params > ())
        {
            qCDebug(KSTARS_FITS) << QString("Invalid dc1394 debayer parameters");
            return false;
        }

        const DC1394Params dc1394Params = params.params.value < DC1394Params > ();
        algo = QVariant::fromValue(dc1394Params.params.method);
    }
    else if (params.engine == DebayerEngine::OpenCV)
    {
        if (!params.params.canConvert < OpenCVParams > ())
        {
            qCDebug(KSTARS_FITS) << QString("Invalid OpenCV debayer parameters");
            return false;
        }

        const OpenCVParams cvParams = params.params.value < OpenCVParams > ();
        algo = QVariant::fromValue(cvParams.algo);
    }
    else
    {
        qCDebug(KSTARS_FITS) << QString("Invalid debayer engine");
        return false;
    }

    params = setupBayerParams(params.engine, pattern, algo, offsetX, offsetY);

    return true;
}

bool FITSData::stackCheckDebayerXISF(const QString pattern, BayerParameters &params)
{
    if (m_StackStatistics.stats.dataType != TUSHORT && m_StackStatistics.stats.dataType != TBYTE)
    {
        qCDebug(KSTARS_FITS) << QString("Only 8 and 16 bit bayered images supported. Continuing as greyscale...");
        return false;
    }

    if (!BayerUtils::bayerPatternValid(pattern))
    {
        qCDebug(KSTARS_FITS) << QString("Unknown bayer pattern %1").arg(pattern);
        return false;
    }

    QVariant algo;
    if (params.engine == DebayerEngine::DC1394)
    {
        if (!params.params.canConvert < DC1394Params > ())
        {
            qCDebug(KSTARS_FITS) << QString("Invalid dc1394 debayer parameters");
            return false;
        }

        const DC1394Params dc1394Params = params.params.value < DC1394Params > ();
        algo = QVariant::fromValue(dc1394Params.params.method);
    }
    else if (params.engine == DebayerEngine::OpenCV)
    {
        if (!params.params.canConvert < OpenCVParams > ())
        {
            qCDebug(KSTARS_FITS) << QString("Invalid OpenCV debayer parameters");
            return false;
        }

        const OpenCVParams cvParams = params.params.value < OpenCVParams > ();
        algo = QVariant::fromValue(cvParams.algo);
    }
    else
    {
        qCDebug(KSTARS_FITS) << QString("Invalid debayer engine");
        return false;
    }

    // In XISF there are no offsets so ensure these are mapped to 0
    int offsetX = 0, offsetY = 0;
    params = setupBayerParams(params.engine, pattern, algo, offsetX, offsetY);
    return true;
}
#endif // !KSTARS_LITE

void FITSData::getBayerParams(BayerParameters * param)
{
    param->engine = debayerParams.engine;
    param->params = debayerParams.params;
}

void FITSData::setBayerParams(BayerParameters * param)
{
    debayerParams.engine = param->engine;
    debayerParams.params = param->params;
}

bool FITSData::debayer(bool reload)
{
    if (reload)
    {
        if (m_Extension.contains("fit") || m_Extension.contains("fz"))
        {
            int anynull = 0, status = 0;

            if (fits_read_img(fptr, m_Statistics.dataType, 1, m_Statistics.samples_per_channel, nullptr, m_ImageBuffer,
                              &anynull, &status))
                return false;
        }
#ifdef HAVE_XISF
        else if (m_Extension.contains("xisf") && !m_Filename.isEmpty())
        {
            LibXISF::XISFReader xisfReader;
            xisfReader.open(m_Filename.toStdString());
            const LibXISF::Image &image = xisfReader.getImage(0);
            // Never copy more than the current buffer holds
            m_ImageBufferSize = std::min < size_t > (image.imageDataSize(), m_ImageBufferSize);
            std::memcpy(m_ImageBuffer, image.imageData(), m_ImageBufferSize);
        }
#endif
        else
            return false;
    }

    BayerParameters params;
    getBayerParams(&params);
    if (params.engine == DebayerEngine::OpenCV)
    {
        switch (m_Statistics.dataType)
        {
            case TBYTE:
                return debayerCV < uint8_t > (params);

            case TUSHORT:
                return debayerCV < uint16_t > (params);

            default:
                return false;
        }
    }
    else
    {
        // Legacy dc1394
        switch (m_Statistics.dataType)
        {
            case TBYTE:
                return debayer_8bit();

            case TUSHORT:
                return debayer_16bit();

            default:
                return false;
        }
    }
}

bool FITSData::debayerSuperpixel()
{
    BayerPattern pattern = BayerPattern::RGGB;
    int offsetY = 0;
    if (debayerParams.engine == DebayerEngine::OpenCV && debayerParams.params.canConvert < OpenCVParams > ())
    {
        const OpenCVParams cvParams = debayerParams.params.value < OpenCVParams > ();
        pattern = cvParams.pattern;
        offsetY = cvParams.offsetY;
    }
    else if (debayerParams.engine == DebayerEngine::DC1394 && debayerParams.params.canConvert < DC1394Params > ())
    {
        const DC1394Params dc1394Params = debayerParams.params.value < DC1394Params > ();
        pattern = BayerUtils::convertDC1394Filter_t(dc1394Params.params.filter);
        offsetY = dc1394Params.params.offsetY;
    }
    else
        return false;

    int outWidth = 0, outHeight = 0;
    BayerUtils::superpixelSize(m_Statistics.width, m_Statistics.height, offsetY, outWidth, outHeight);
    if (outWidth == 0 || outHeight == 0)
        return false;

    const uint32_t plane = static_cast < uint32_t > (outWidth) * outHeight;
    const uint32_t rgbSize = plane * 3 * m_Statistics.bytesPerPixel;
    uint8_t *rgbBuffer = new (std::nothrow) uint8_t[rgbSize];
    if (rgbBuffer == nullptr)
    {
        logOOMError(rgbSize);
        return false;
    }

    auto start = std::chrono::high_resolution_clock::now();
    switch (m_Statistics.dataType)
    {
        case TBYTE:
            BayerUtils::superpixelDebayer(m_ImageBuffer, m_Statistics.width, m_Statistics.height, pattern, offsetY, rgbBuffer);
            break;
        case TUSHORT:
            BayerUtils::superpixelDebayer(reinterpret_cast < const uint16_t * > (m_ImageBuffer), m_Statistics.width,
                                          m_Statistics.height, pattern, offsetY, reinterpret_cast < uint16_t * > (rgbBuffer));
            break;
        default:
            delete[] rgbBuffer;
            return false;
    }

    qCDebug(KSTARS_FITS) << "Superpixel debayer" << BayerUtils::bayerPatternToString(pattern)
                         << m_Statistics.width << "x" << m_Statistics.height << "->" << outWidth << "x" << outHeight
                         << "took:" << std::chrono::duration < double, std::milli > (std::chrono::high_resolution_clock::now() - start).count()
                         << "ms";

    delete[] m_ImageBuffer;
    m_ImageBuffer = rgbBuffer;
    m_ImageBufferSize = rgbSize;
    m_Statistics.width = outWidth;
    m_Statistics.height = outHeight;
    m_Statistics.samples_per_channel = plane;
    m_Statistics.channels = 3;
    m_SuperpixelPreview = true;
    // The data no longer has the geometry of the frame in the file, so debayer(true) cannot read the raw
    // mosaic back into it. The FITS Viewer's Debayer action is offered for the saved file instead.
    HasDebayer = false;
    return true;
}

bool FITSData::debayer_8bit()
{
    auto start = std::chrono::high_resolution_clock::now();

    DC1394Params dc1394Params;
    if(!BayerUtils::verifyDC1394DebayerParams(debayerParams, dc1394Params))
    {
        m_LastError = i18n("debayer_8bit called with invalid debayer parameters");
        return false;
    }

    dc1394error_t error_code;

    uint32_t rgb_size = m_Statistics.samples_per_channel * 3 * m_Statistics.bytesPerPixel;
    uint8_t * destinationBuffer = nullptr;

    try
    {
        destinationBuffer = new uint8_t[rgb_size];
    }
    catch (const std::bad_alloc &e)
    {
        logOOMError(rgb_size);
        m_LastError = i18n("Unable to allocate memory for temporary bayer buffer: %1", e.what());
        return false;
    }

    auto * bayer_source_buffer      = reinterpret_cast < uint8_t * > (m_ImageBuffer);
    auto * bayer_destination_buffer = reinterpret_cast < uint8_t * > (destinationBuffer);

    if (bayer_destination_buffer == nullptr)
    {
        logOOMError(rgb_size);
        m_LastError = i18n("Unable to allocate memory for temporary bayer buffer.");
        return false;
    }

    int ds1394_height = m_Statistics.height;
    auto dc1394_source = bayer_source_buffer;

    if (dc1394Params.params.offsetY == 1)
    {
        dc1394_source += m_Statistics.width;
        ds1394_height--;
    }
    // offsetX == 1 is handled in checkDebayer() and should be 0 here.

    error_code = dc1394_bayer_decoding_8bit(dc1394_source, bayer_destination_buffer, m_Statistics.width, ds1394_height,
                                            dc1394Params.params.filter, dc1394Params.params.method);

    if (error_code != DC1394_SUCCESS)
    {
        m_LastError = i18n("Debayer failed (%1)", error_code);
        m_Statistics.channels = 1;
        delete[] destinationBuffer;
        return false;
    }

    if (m_ImageBufferSize != rgb_size)
    {
        delete[] m_ImageBuffer;
        try
        {
            m_ImageBuffer = new uint8_t[rgb_size];
        }
        catch (const std::bad_alloc &e)
        {
            delete[] destinationBuffer;
            logOOMError(rgb_size);
            m_LastError = i18n("Unable to allocate memory for temporary bayer buffer: %1", e.what());
            return false;
        }

        m_ImageBufferSize = rgb_size;
    }

    auto bayered_buffer = reinterpret_cast < uint8_t * > (m_ImageBuffer);

    // Data in R1G1B1, we need to copy them into 3 layers for FITS

    uint8_t * rBuff = bayered_buffer;
    uint8_t * gBuff = bayered_buffer + (m_Statistics.width * m_Statistics.height);
    uint8_t * bBuff = bayered_buffer + (m_Statistics.width * m_Statistics.height * 2);

    int imax = m_Statistics.samples_per_channel * 3 - 3;
    for (int i = 0; i <= imax; i += 3)
    {
        *rBuff++ = bayer_destination_buffer[i];
        *gBuff++ = bayer_destination_buffer[i + 1];
        *bBuff++ = bayer_destination_buffer[i + 2];
    }

    // TODO Maybe all should be treated the same
    // Doing single channel saves lots of memory though for non-essential
    // frames
    m_Statistics.channels = (m_Mode == FITS_NORMAL || m_Mode == FITS_CALIBRATE || m_Mode == FITS_LIVESTACKING) ? 3 : 1;
    m_Statistics.dataType = TBYTE;
    delete[] destinationBuffer;
    auto end = std::chrono::high_resolution_clock::now();
    qCDebug(KSTARS_FITS) << "Debayer (dc1394 8bit) using method:"
                         << BayerUtils::convertDC1394MethodToStr(dc1394Params.params.method)
                         << " took:" << std::chrono::duration < double, std::milli > (end - start).count() << "ms";
    return true;
}

bool FITSData::debayer_16bit()
{
    auto start = std::chrono::high_resolution_clock::now();

    DC1394Params dc1394Params;
    if(!BayerUtils::verifyDC1394DebayerParams(debayerParams, dc1394Params))
    {
        m_LastError = i18n("debayer_16bit called with invalid debayer parameters");
        return false;
    }

    dc1394error_t error_code;

    uint32_t rgb_size = m_Statistics.samples_per_channel * 3 * m_Statistics.bytesPerPixel;
    uint8_t *destinationBuffer = nullptr;
    try
    {
        destinationBuffer = new uint8_t[rgb_size];
    }
    catch (const std::bad_alloc &e)
    {
        logOOMError(rgb_size);
        m_LastError = i18n("Unable to allocate memory for temporary bayer buffer: %1", e.what());
        return false;
    }

    auto * bayer_source_buffer      = reinterpret_cast < uint16_t * > (m_ImageBuffer);
    auto * bayer_destination_buffer = reinterpret_cast < uint16_t * > (destinationBuffer);

    if (bayer_destination_buffer == nullptr)
    {
        logOOMError(rgb_size);
        m_LastError = i18n("Unable to allocate memory for temporary bayer buffer.");
        return false;
    }

    int ds1394_height = m_Statistics.height;
    auto dc1394_source = bayer_source_buffer;

    if (dc1394Params.params.offsetY == 1)
    {
        dc1394_source += m_Statistics.width;
        ds1394_height--;
    }
    // offsetX == 1 is handled in checkDebayer() and should be 0 here.

    error_code = dc1394_bayer_decoding_16bit(dc1394_source, bayer_destination_buffer, m_Statistics.width, ds1394_height,
                 dc1394Params.params.filter, dc1394Params.params.method, 16);

    if (error_code != DC1394_SUCCESS)
    {
        m_LastError = i18n("Debayer failed (%1)");
        m_Statistics.channels = 1;
        delete[] destinationBuffer;
        return false;
    }

    if (m_ImageBufferSize != rgb_size)
    {
        delete[] m_ImageBuffer;
        try
        {
            m_ImageBuffer = new uint8_t[rgb_size];
        }
        catch (const std::bad_alloc &e)
        {
            logOOMError(rgb_size);
            delete[] destinationBuffer;
            m_LastError = i18n("Unable to allocate memory for temporary bayer buffer: %1", e.what());
            return false;
        }

        m_ImageBufferSize = rgb_size;
    }

    auto bayered_buffer = reinterpret_cast < uint16_t * > (m_ImageBuffer);

    // Data in R1G1B1, we need to copy them into 3 layers for FITS

    uint16_t * rBuff = bayered_buffer;
    uint16_t * gBuff = bayered_buffer + (m_Statistics.width * m_Statistics.height);
    uint16_t * bBuff = bayered_buffer + (m_Statistics.width * m_Statistics.height * 2);

    int imax = m_Statistics.samples_per_channel * 3 - 3;
    for (int i = 0; i <= imax; i += 3)
    {
        *rBuff++ = bayer_destination_buffer[i];
        *gBuff++ = bayer_destination_buffer[i + 1];
        *bBuff++ = bayer_destination_buffer[i + 2];
    }

    m_Statistics.channels = (m_Mode == FITS_NORMAL || m_Mode == FITS_CALIBRATE || m_Mode == FITS_LIVESTACKING) ? 3 : 1;
    m_Statistics.dataType = TUSHORT;
    delete[] destinationBuffer;
    auto end = std::chrono::high_resolution_clock::now();
    qCDebug(KSTARS_FITS) << "Debayer (dc1394 16bit) using method:"
                         << BayerUtils::convertDC1394MethodToStr(dc1394Params.params.method)
                         << " took:" << std::chrono::duration < double, std::milli > (end - start).count() << "ms";
    return true;
}

// Template function to handle both 8-bit and 16-bit debayering
#if !defined (KSTARS_LITE)
template < typename T >
bool FITSData::stackDebayer(BayerParameters &bayerParams)
{
    auto start = std::chrono::high_resolution_clock::now();

    DC1394Params dc1394Params;
    if(!BayerUtils::verifyDC1394DebayerParams(bayerParams, dc1394Params))
    {
        qCDebug(KSTARS_FITS) << QString("%1 called with invalid debayer parameters").arg(__FUNCTION__);
        return false;
    }

    dc1394error_t error_code;
    uint32_t rgb_size = m_StackStatistics.stats.samples_per_channel * 3 * m_StackStatistics.stats.bytesPerPixel;
    uint8_t *destinationBuffer = nullptr;

    try
    {
        destinationBuffer = new uint8_t[rgb_size];
    }
    catch (const std::bad_alloc &e)
    {
        qCDebug(KSTARS_FITS) << QString("Unable to allocate memory for temporary bayer buffer: %1").arg(e.what());
        return false;
    }

    auto * bayer_source_buffer = reinterpret_cast < T * > (m_StackImageBuffer);
    auto * bayer_destination_buffer = reinterpret_cast < T * > (destinationBuffer);

    if (bayer_destination_buffer == nullptr)
    {
        qCDebug(KSTARS_FITS) << QString("Unable to allocate memory for temporary bayer buffer");
        return false;
    }

    int ds1394_height = m_StackStatistics.stats.height;
    auto dc1394_source = bayer_source_buffer;

    if (dc1394Params.params.offsetY == 1)
    {
        dc1394_source += m_StackStatistics.stats.width;
        ds1394_height--;
    }

    // Call appropriate debayering function based on template type
    if constexpr (std::is_same_v < T, uint16_t > )
    {
        error_code = dc1394_bayer_decoding_16bit(dc1394_source, bayer_destination_buffer,
                     m_StackStatistics.stats.width, ds1394_height,
                     dc1394Params.params.filter, dc1394Params.params.method, 16);
    }
    else // uint8_t
    {
        error_code = dc1394_bayer_decoding_8bit(dc1394_source, bayer_destination_buffer,
                                                m_StackStatistics.stats.width, ds1394_height,
                                                dc1394Params.params.filter, dc1394Params.params.method);
    }

    if (error_code != DC1394_SUCCESS)
    {
        qCDebug(KSTARS_FITS) << QString("Debayer failed %1").arg(error_code);
        delete[] destinationBuffer;
        return false;
    }

    if (m_StackImageBufferSize != rgb_size)
    {
        delete[] m_StackImageBuffer;
        try
        {
            m_StackImageBuffer = new uint8_t[rgb_size];
        }
        catch (const std::bad_alloc &e)
        {
            qCDebug(KSTARS_FITS) << QString("Unable to allocate memory for temporary bayer buffer: %1").arg(error_code);
            delete[] destinationBuffer;
            return false;
        }
        m_StackImageBufferSize = rgb_size;
    }

    auto bayered_buffer = reinterpret_cast < T * > (m_StackImageBuffer);

    // Data in R1G1B1, we need to copy them into 3 layers for FITS
    T * rBuff = bayered_buffer;
    T * gBuff = bayered_buffer + (m_StackStatistics.stats.width * m_StackStatistics.stats.height);
    T * bBuff = bayered_buffer + (m_StackStatistics.stats.width * m_StackStatistics.stats.height * 2);

    int imax = m_StackStatistics.stats.samples_per_channel * 3 - 3;
    for (int i = 0; i <= imax; i += 3)
    {
        *rBuff++ = bayer_destination_buffer[i];
        *gBuff++ = bayer_destination_buffer[i + 1];
        *bBuff++ = bayer_destination_buffer[i + 2];
    }

    // Now we've debayered update the channels from 1 to 3
    int type = CV_MAT_DEPTH(m_StackStatistics.cvType);
    int channels = 3;
    m_StackStatistics.stats.channels = 3;
    m_StackStatistics.cvType = CV_MAKETYPE(type, channels);

    delete[] destinationBuffer;
    auto end = std::chrono::high_resolution_clock::now();
    qCDebug(KSTARS_FITS) << "Stack Debayer (dc1394) using method:"
                         << BayerUtils::convertDC1394MethodToStr(dc1394Params.params.method) << " took:"
                         << std::chrono::duration < double, std::milli > (end - start).count() << "ms";
    return true;
}

// This is the openCV stack debayer routine
template < typename T >
bool FITSData::debayerCV(BayerParameters &bayerParams, bool stack)
{
    try
    {
        auto start = std::chrono::high_resolution_clock::now();

        auto w = (stack) ? m_StackStatistics.stats.width : m_Statistics.width;
        auto h = (stack) ? m_StackStatistics.stats.height : m_Statistics.height;
        auto sPerC = (stack) ? m_StackStatistics.stats.samples_per_channel : m_Statistics.samples_per_channel;
        auto bufferSize = (stack) ? m_StackImageBufferSize : m_ImageBufferSize;
        auto bytesPerPixel = (stack) ? m_StackStatistics.stats.bytesPerPixel : m_Statistics.bytesPerPixel;

        OpenCVParams cvParams;
        if(!BayerUtils::verifyCVDebayerParams(bayerParams, cvParams))
        {
            qCDebug(KSTARS_FITS) << QString("%1 called with invalid debayer parameters").arg(__FUNCTION__);
            return false;
        }

        // Check the openCV algo is supported for bit depth, falls back if necessary
        OpenCVAlgo algo;
        if (!BayerUtils::verifyCVAlgo(cvParams.algo, bytesPerPixel, algo))
            qCDebug(KSTARS_FITS) << QString("openCV debayer algo %1 not supported for this bit depth, using %2")
                                 .arg(BayerUtils::openCVAlgoToString(cvParams.algo))
                                 .arg(BayerUtils::openCVAlgoToString(algo));

        int cvCode = BayerUtils::getCVDebayerCode(algo, cvParams);

        // Setup Source & Destination
        int cv_type = std::is_same_v < T, uint16_t > ? CV_16UC1 : CV_8UC1;
        T *source_ptr = (stack) ? reinterpret_cast < T * > (m_StackImageBuffer) : reinterpret_cast < T * > (m_ImageBuffer);
        int proc_height = h;
        if (cvParams.offsetY == 1)
        {
            source_ptr += w;
            proc_height--;
        }

        // OpenCV Demosaic
        cv::Mat raw(proc_height, w, cv_type, source_ptr);
        cv::Mat interleavedBGR;
        cv::demosaicing(raw, interleavedBGR, cvCode);

        // Optimized Split into planar FITS format
        uint32_t rgb_size = sPerC * 3 * sizeof(T);
        if (bufferSize != rgb_size)
        {
            if (stack)
            {
                delete[] m_StackImageBuffer;
                m_StackImageBuffer = new uint8_t[rgb_size];
                m_StackImageBufferSize = rgb_size;
            }
            else
            {
                delete[] m_ImageBuffer;
                m_ImageBuffer = new uint8_t[rgb_size];
                m_ImageBufferSize = rgb_size;
            }
        }

        T *out_ptr = (stack) ? reinterpret_cast < T * > (m_StackImageBuffer) : reinterpret_cast < T * > (m_ImageBuffer);
        std::vector < cv::Mat > planes = { cv::Mat(h, w, cv_type, out_ptr),
                                           cv::Mat(h, w, cv_type, out_ptr + sPerC),
                                           cv::Mat(h, w, cv_type, out_ptr + (sPerC * 2))
                                         };

        // Seems like openCV forces BGR so we have to go with it and remap the channels afterwards
        cv::split(interleavedBGR, planes);

        // Now we've debayered update the channels from 1 to 3
        const int channels = 3;
        if (!stack)
            m_Statistics.channels = channels;
        else
        {
            m_StackStatistics.stats.channels = channels;
            const int type = CV_MAT_DEPTH(m_StackStatistics.cvType);
            m_StackStatistics.cvType = CV_MAKETYPE(type, channels);
        }

        auto end = std::chrono::high_resolution_clock::now();
        qCDebug(KSTARS_FITS) << "Stack Debayer (openCV) using algo:" << BayerUtils::openCVAlgoToString(algo)
                             << " took:" << std::chrono::duration < double, std::milli > (end - start).count() << "ms";
        return true;
    }
    catch (const cv::Exception &ex)
    {
        qCDebug(KSTARS_FITS) << QString("OpenCV exception %1 in %2").arg(ex.what()).arg(__FUNCTION__);
        return false;
    }
}
#endif // !KSTARS_LITE

void FITSData::logOOMError(uint32_t requiredMemory)
{
    qCCritical(KSTARS_FITS) << "Debayed memory allocation failure. Required Memory:" << KFormat().formatByteSize(requiredMemory)
                            << "Available system memory:" << KSUtils::getAvailableRAM();
}

double FITSData::getADU() const
{
    double adu = 0;
    for (int i = 0; i < m_Statistics.channels; i++)
        adu += m_Statistics.mean[i];

    return (adu / static_cast < double > (m_Statistics.channels));
}

QString FITSData::getLastError() const
{
    return m_LastError;
}

template < typename T >
void FITSData::convertToQImage(double dataMin, double dataMax, double scale, double zero, QImage &image)
{
    const auto * buffer = reinterpret_cast < const T * > (getImageBuffer());
    const T limit   = std::numeric_limits < T >::max();
    T bMin    = dataMin < 0 ? 0 : dataMin;
    T bMax    = dataMax > limit ? limit : dataMax;
    uint16_t w    = width();
    uint16_t h    = height();
    uint32_t size = w * h;
    double val;

    if (channels() == 1)
    {
        /* Fill in pixel values using indexed map, linear scale */
        for (int j = 0; j < h; j++)
        {
            unsigned char * scanLine = image.scanLine(j);

            for (int i = 0; i < w; i++)
            {
                val         = qBound(bMin, buffer[j * w + i], bMax);
                val         = val * scale + zero;
                scanLine[i] = qBound < unsigned char > (0, static_cast < uint8_t > (val), 255);
            }
        }
    }
    else
    {
        double rval = 0, gval = 0, bval = 0;
        QRgb value;
        /* Fill in pixel values using indexed map, linear scale */
        for (int j = 0; j < h; j++)
        {
            auto * scanLine = reinterpret_cast < QRgb * > ((image.scanLine(j)));

            for (int i = 0; i < w; i++)
            {
                rval = qBound(bMin, buffer[j * w + i], bMax);
                gval = qBound(bMin, buffer[j * w + i + size], bMax);
                bval = qBound(bMin, buffer[j * w + i + size * 2], bMax);

                value = qRgb(rval * scale + zero, gval * scale + zero, bval * scale + zero);

                scanLine[i] = value;
            }
        }
    }
}

QImage FITSData::FITSToImage(const QString &filename)
{
    QImage fitsImage;
    double min, max;

    FITSData data;

    QFuture < bool > future = data.loadFromFile(filename);

    // Wait synchronously
    future.waitForFinished();
    if (future.result() == false)
        return fitsImage;

    data.getMinMax(&min, &max);

    if (min == max)
    {
        fitsImage.fill(Qt::white);
        return fitsImage;
    }

    if (data.channels() == 1)
    {
        fitsImage = QImage(data.width(), data.height(), QImage::Format_Indexed8);

        fitsImage.setColorCount(256);
        for (int i = 0; i < 256; i++)
            fitsImage.setColor(i, qRgb(i, i, i));
    }
    else
    {
        fitsImage = QImage(data.width(), data.height(), QImage::Format_RGB32);
    }

    double dataMin = data.m_Statistics.mean[0] - data.m_Statistics.stddev[0];
    double dataMax = data.m_Statistics.mean[0] + data.m_Statistics.stddev[0] * 3;

    double bscale = 255. / (dataMax - dataMin);
    double bzero  = (-dataMin) * (255. / (dataMax - dataMin));

    // Long way to do this since we do not want to use templated functions here
    switch (data.m_Statistics.dataType)
    {
        case TBYTE:
            data.convertToQImage < uint8_t > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        case TSHORT:
            data.convertToQImage < int16_t > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        case TUSHORT:
            data.convertToQImage < uint16_t > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        case TLONG:
            data.convertToQImage < int32_t > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        case TULONG:
            data.convertToQImage < uint32_t > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        case TFLOAT:
            data.convertToQImage < float > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        case TLONGLONG:
            data.convertToQImage < int64_t > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        case TDOUBLE:
            data.convertToQImage < double > (dataMin, dataMax, bscale, bzero, fitsImage);
            break;

        default:
            break;
    }

    return fitsImage;
}

bool FITSData::ImageToFITS(const QString &filename, const QString &format, QString &output)
{
    if (QImageReader::supportedImageFormats().contains(format.toLatin1()) == false)
    {
        qCCritical(KSTARS_FITS) << "Failed to convert" << filename << "to FITS since format" << format << "is not supported in Qt";
        return false;
    }

    QImage input;

    if (input.load(filename, format.toLatin1()) == false)
    {
        qCCritical(KSTARS_FITS) << "Failed to open image" << filename;
        return false;
    }

    output = QDir(getTemporaryPath()).filePath(filename + ".fits");

    //This section sets up the FITS File
    fitsfile *fptr = nullptr;
    int status = 0;
    long  fpixel = 1, naxis = input.allGray() ? 2 : 3, nelements, exposure;
    long naxes[3] = { input.width(), input.height(), naxis == 3 ? 3 : 1 };
    char error_status[512] = {0};

    if (fits_create_file(&fptr, QString('!' + output).toLocal8Bit().data(), &status))
    {
        fits_get_errstatus(status, error_status);
        qCCritical(KSTARS_FITS) << "Failed to create FITS file. Error:" << error_status;
        return false;
    }

    if (fits_create_img(fptr, BYTE_IMG, naxis, naxes, &status))
    {
        qCWarning(KSTARS_FITS) << "fits_create_img failed:" << error_status;
        status = 0;
        fits_flush_file(fptr, &status);
        fits_close_file(fptr, &status);
        return false;
    }

    exposure = 1;
    fits_update_key(fptr, TLONG, "EXPOSURE", &exposure, "Total Exposure Time", &status);

    // Gray image
    if (naxis == 2)
    {
        nelements = naxes[0] * naxes[1];
        if (fits_write_img(fptr, TBYTE, fpixel, nelements, input.bits(), &status))
        {
            fits_get_errstatus(status, error_status);
            qCWarning(KSTARS_FITS) << "fits_write_img GRAY failed:" << error_status;
            status = 0;
            fits_flush_file(fptr, &status);
            fits_close_file(fptr, &status);
            return false;
        }
    }
    // RGB image, we have to convert from ARGB format to R G B for each plane
    else
    {
        nelements = naxes[0] * naxes[1] * 3;

        uint8_t *srcBuffer = input.bits();
        // ARGB
        uint32_t srcBytes = naxes[0] * naxes[1] * 4 - 4;

        uint8_t *rgbBuffer = new uint8_t[nelements];
        if (rgbBuffer == nullptr)
        {
            qCWarning(KSTARS_FITS) << "Not enough memory for RGB buffer";
            fits_flush_file(fptr, &status);
            fits_close_file(fptr, &status);
            return false;
        }

        uint8_t *subR = rgbBuffer;
        uint8_t *subG = rgbBuffer + naxes[0] * naxes[1];
        uint8_t *subB = rgbBuffer + naxes[0] * naxes[1] * 2;
        for (uint32_t i = 0; i < srcBytes; i += 4)
        {
            *subB++ = srcBuffer[i];
            *subG++ = srcBuffer[i + 1];
            *subR++ = srcBuffer[i + 2];
        }

        if (fits_write_img(fptr, TBYTE, fpixel, nelements, rgbBuffer, &status))
        {
            fits_get_errstatus(status, error_status);
            qCWarning(KSTARS_FITS) << "fits_write_img RGB failed:" << error_status;
            status = 0;
            fits_flush_file(fptr, &status);
            fits_close_file(fptr, &status);
            delete [] rgbBuffer;
            return false;
        }

        delete [] rgbBuffer;
    }

    if (fits_flush_file(fptr, &status))
    {
        fits_get_errstatus(status, error_status);
        qCWarning(KSTARS_FITS) << "fits_flush_file failed:" << error_status;
        status = 0;
        fits_close_file(fptr, &status);
        return false;
    }

    if (fits_close_file(fptr, &status))
    {
        fits_get_errstatus(status, error_status);
        qCWarning(KSTARS_FITS) << "fits_close_file failed:" << error_status;
        return false;
    }

    return true;
}

void FITSData::injectWCS(double orientation, double ra, double dec, double pixscale, bool eastToTheRight)
{
    int status = 0;

    updateWCSHeaderData(orientation, ra, dec, pixscale, eastToTheRight);

    if (fptr)
    {
        // Only write WCS keywords to the FITS file when it is open for writing.
        // Calling fits_update_key() on a READONLY fptr causes CFITSIO to update
        // its internal in-memory header-end pointer (headend / keysexist) to
        // reflect the newly added keywords, but the subsequent disk-flush fails
        // silently.  The internal state then disagrees with the on-disk file:
        // ffghsp() reports N+16 keywords while the file has only N.  The next
        // fits_hdr2str() call (in loadWCS) then iterates beyond the header and
        // reads raw image pixel data into the fixed-size keybuf[162], whose
        // strcat() overflows under __strcat_chk.
        int fileMode = READONLY;
        int modeStatus = 0;
        fits_file_mode(fptr, &fileMode, &modeStatus);
        if (modeStatus == 0 && fileMode == READWRITE)
        {
            char radec[16];
            strcpy(radec, dms(ra).toHMSString(true, false, ' ').toStdString().c_str());
            fits_update_key(fptr, TSTRING, "OBJCTRA", radec, "Object RA", &status);
            strcpy(radec, dms(dec).toDMSString(true, true, false, ' ').toStdString().c_str());
            fits_update_key(fptr, TSTRING, "OBJCTDEC", radec, "Object DEC", &status);
            int epoch = 2000;

            fits_update_key(fptr, TINT, "EQUINOX", &epoch, "Equinox", &status);

            fits_update_key(fptr, TDOUBLE, "CRVAL1", &ra, "CRVAL1", &status);
            fits_update_key(fptr, TDOUBLE, "CRVAL2", &dec, "CRVAL2", &status);

            char radecsys[8] = "FK5";
            char ctype1[16]  = "RA---TAN";
            char ctype2[16]  = "DEC--TAN";

            fits_update_key(fptr, TSTRING, "RADECSYS", radecsys, "RADECSYS", &status);
            fits_update_key(fptr, TSTRING, "CTYPE1", ctype1, "CTYPE1", &status);
            fits_update_key(fptr, TSTRING, "CTYPE2", ctype2, "CTYPE2", &status);

            double crpix1 = width() / 2.0;
            double crpix2 = height() / 2.0;

            fits_update_key(fptr, TDOUBLE, "CRPIX1", &crpix1, "CRPIX1", &status);
            fits_update_key(fptr, TDOUBLE, "CRPIX2", &crpix2, "CRPIX2", &status);

            // Arcsecs per Pixel
            double secpix1 = eastToTheRight ? pixscale : -pixscale;
            double secpix2 = pixscale;

            fits_update_key(fptr, TDOUBLE, "SECPIX1", &secpix1, "SECPIX1", &status);
            fits_update_key(fptr, TDOUBLE, "SECPIX2", &secpix2, "SECPIX2", &status);

            double degpix1 = secpix1 / 3600.0;
            double degpix2 = secpix2 / 3600.0;

            fits_update_key(fptr, TDOUBLE, "CDELT1", &degpix1, "CDELT1", &status);
            fits_update_key(fptr, TDOUBLE, "CDELT2", &degpix2, "CDELT2", &status);

            // Rotation is CW, we need to convert it to CCW per CROTA1 definition
            double rotation = 360 - orientation;
            if (rotation > 360)
                rotation -= 360;

            fits_update_key(fptr, TDOUBLE, "CROTA1", &rotation, "CROTA1", &status);
            fits_update_key(fptr, TDOUBLE, "CROTA2", &rotation, "CROTA2", &status);
        }
    }

    Q_EMIT headerChanged();
    m_WCSState = Idle;
}

void FITSData::injectStackWCS(double orientation, double ra, double dec, double pixscale, bool eastToTheRight)
{
    updateWCSHeaderData(orientation, ra, dec, pixscale, eastToTheRight, true);
}

void FITSData::setStackSubSolution(const double ra, const double dec, const double pixscale, const int index,
                                   const int healpix)
{
    m_StackSubRa = ra;
    m_StackSubDec = dec;
    m_StackSubPixscale = pixscale;
    m_StackSubIndex = index;
    m_StackSubHealpix = healpix;
}

// Update header records based on plate solver solution
void FITSData::updateWCSHeaderData(const double orientation, const double ra, const double dec, const double pixscale,
                                   const bool eastToTheRight, const bool stack)
{
    updateRecordValue("OBJCTRA", dms(ra).toHMSString(true, false, ' '), "Object RA", stack);
    updateRecordValue("OBJCTDEC", dms(dec).toDMSString(true, true, false, ' '), "Object DEC", stack);
    updateRecordValue("EQUINOX", 2000, "Equinox", stack);
    updateRecordValue("CRVAL1", ra, "CRVAL1", stack);
    updateRecordValue("CRVAL2", dec, "CRVAL2", stack);

    updateRecordValue("RADECSYS", "FK5", "RADECSYS", stack);
    updateRecordValue("CTYPE1", "RA---TAN", "CTYPE1", stack);
    updateRecordValue("CTYPE2", "DEC--TAN", "CTYPE2", stack);

    auto width = stack ? getStackStatistics().width : m_Statistics.width;
    auto height = stack ? getStackStatistics().height : m_Statistics.height;
    updateRecordValue("CRPIX1", width / 2.0, "CRPIX1", stack);
    updateRecordValue("CRPIX2", height / 2.0, "CRPIX2", stack);

    double secpix1 = eastToTheRight ? pixscale : -pixscale;
    double secpix2 = pixscale;

    double degpix1 = secpix1 / 3600.0;
    double degpix2 = secpix2 / 3600.0;
    updateRecordValue("CDELT1", degpix1, "CDELT1", stack);
    updateRecordValue("CDELT2", degpix2, "CDELT2", stack);

    // Rotation is CW, we need to convert it to CCW per CROTA1 definition
    double rotation = 360 - orientation;
    if (rotation > 360)
        rotation -= 360;
    updateRecordValue("CROTA1", rotation, "CROTA1", stack);
    updateRecordValue("CROTA2", rotation, "CROTA2", stack);
}

bool FITSData::contains(const QPointF &point) const
{
    return (point.x() >= 0 && point.y() >= 0 && point.x() <= m_Statistics.width && point.y() <= m_Statistics.height);
}

void FITSData::saveStatistics(FITSImage::Statistic &other)
{
    other = m_Statistics;
}

void FITSData::restoreStatistics(FITSImage::Statistic &other)
{
    m_Statistics = other;

    Q_EMIT dataChanged();
}

void FITSData::constructHistogram()
{
    switch (m_Statistics.dataType)
    {
        case TBYTE:
            constructHistogramInternal < uint8_t > ();
            break;

        case TSHORT:
            constructHistogramInternal < int16_t > ();
            break;

        case TUSHORT:
            constructHistogramInternal < uint16_t > ();
            break;

        case TLONG:
            constructHistogramInternal < int32_t > ();
            break;

        case TULONG:
            constructHistogramInternal < uint32_t > ();
            break;

        case TFLOAT:
            constructHistogramInternal < float > ();
            break;

        case TLONGLONG:
            constructHistogramInternal < int64_t > ();
            break;

        case TDOUBLE:
            constructHistogramInternal < double > ();
            break;

        default:
            break;
    }
}

template < typename T > int32_t FITSData::histogramBinInternal(T value, int channel) const
{
    return qMax(static_cast < T > (0), qMin(static_cast < T > (m_HistogramBinCount),
                                            static_cast < T > (rint((value - m_Statistics.min[channel]) / m_HistogramBinWidth[channel]))));
}

template < typename T > int32_t FITSData::histogramBinInternal(int x, int y, int channel) const
{
    if (!m_ImageBuffer || !isHistogramConstructed())
        return 0;
    uint32_t samples = m_Statistics.width * m_Statistics.height;
    uint32_t offset = channel * samples;
    auto * const buffer = reinterpret_cast < T const * > (m_ImageBuffer);
    int index = y * m_Statistics.width + x;
    const T &sample = buffer[index + offset];
    return histogramBinInternal(sample, channel);
}

int32_t FITSData::histogramBin(int x, int y, int channel) const
{
    switch (m_Statistics.dataType)
    {
        case TBYTE:
            return histogramBinInternal < uint8_t > (x, y, channel);
            break;

        case TSHORT:
            return histogramBinInternal < int16_t > (x, y, channel);
            break;

        case TUSHORT:
            return histogramBinInternal < uint16_t > (x, y, channel);
            break;

        case TLONG:
            return histogramBinInternal < int32_t > (x, y, channel);
            break;

        case TULONG:
            return histogramBinInternal < uint32_t > (x, y, channel);
            break;

        case TFLOAT:
            return histogramBinInternal < float > (x, y, channel);
            break;

        case TLONGLONG:
            return histogramBinInternal < int64_t > (x, y, channel);
            break;

        case TDOUBLE:
            return histogramBinInternal < double > (x, y, channel);
            break;

        default:
            return 0;
            break;
    }
}

template < typename T > void FITSData::constructHistogramInternal()
{
    auto * const buffer = reinterpret_cast < T const * > (m_ImageBuffer);
    uint32_t samples = m_Statistics.width * m_Statistics.height;
    const uint32_t sampleBy = samples > 500000 ? samples / 500000 : 1;

    m_HistogramBinCount = qMax(0., qMin(m_Statistics.max[0] - m_Statistics.min[0], 256.0));
    if (m_HistogramBinCount <= 0)
        m_HistogramBinCount = 256;

    for (int n = 0; n < m_Statistics.channels; n++)
    {
        m_HistogramIntensity[n].fill(0, m_HistogramBinCount + 1);
        m_HistogramFrequency[n].fill(0, m_HistogramBinCount + 1);
        m_CumulativeFrequency[n].fill(0, m_HistogramBinCount + 1);
        // Distinguish between 0-1.0 ranges and ranges with integer values.
        const double minBinSize = (m_Statistics.max[n] > 1.1) ? 1.0 : .0001;
        m_HistogramBinWidth[n] = qMax(minBinSize, (m_Statistics.max[n] - m_Statistics.min[n]) / m_HistogramBinCount);
    }

    QVector < QFuture < void>> futures;

    for (int n = 0; n < m_Statistics.channels; n++)
    {
        futures.append(QtConcurrent::run([ = ]()
        {
            for (int i = 0; i < m_HistogramBinCount; i++)
                m_HistogramIntensity[n][i] = m_Statistics.min[n] + (m_HistogramBinWidth[n] * i);
        }));
    }

    for (int n = 0; n < m_Statistics.channels; n++)
    {
        futures.append(QtConcurrent::run([ = ]()
        {
            uint32_t offset = n * samples;

            for (uint32_t i = 0; i < samples; i += sampleBy)
            {
                int32_t id = histogramBinInternal < T > (buffer[i + offset], n);
                m_HistogramFrequency[n][id] += sampleBy;
            }
        }));
    }

    for (QFuture < void > future : futures)
        future.waitForFinished();

    futures.clear();

    for (int n = 0; n < m_Statistics.channels; n++)
    {
        futures.append(QtConcurrent::run([ = ]()
        {
            uint32_t accumulator = 0;
            for (int i = 0; i < m_HistogramBinCount; i++)
            {
                accumulator += m_HistogramFrequency[n][i];
                m_CumulativeFrequency[n].replace(i, accumulator);
            }
        }));
    }

    for (QFuture < void > future : futures)
        future.waitForFinished();

    futures.clear();

    // Custom index to indicate the overall contrast of the image
    if (m_CumulativeFrequency[RED_CHANNEL][m_HistogramBinCount / 4] > 0)
        m_JMIndex = m_CumulativeFrequency[RED_CHANNEL][m_HistogramBinCount / 8] / static_cast < double >
                    (m_CumulativeFrequency[RED_CHANNEL][m_HistogramBinCount /
                        4]);
    else
        m_JMIndex = 1;

    qCDebug(KSTARS_FITS) << "FITHistogram: JMIndex " << m_JMIndex;

    m_HistogramConstructed = true;
    Q_EMIT histogramReady();
}

void FITSData::recordLastError(int errorCode)
{
    char fitsErrorMessage[512] = {0};
    fits_get_errstatus(errorCode, fitsErrorMessage);
    m_LastError = fitsErrorMessage;
}

double FITSData::getAverageMean(bool roi) const
{
    const FITSImage::Statistic* ptr = (roi ? &m_ROIStatistics : &m_Statistics);
    if (ptr->channels == 1)
        return ptr->mean[0];
    else
        return (ptr->mean[0] + ptr->mean[1] + ptr->mean[2]) / 3.0;
}

double FITSData::getAverageMedian(bool roi) const
{
    const FITSImage::Statistic* ptr = (roi ? &m_ROIStatistics : &m_Statistics);
    if (ptr->channels == 1)
        return ptr->median[0];
    else
        return (ptr->median[0] + ptr->median[1] + ptr->median[2]) / 3.0;
}

double FITSData::getAverageStdDev(bool roi) const
{
    const FITSImage::Statistic* ptr = (roi ? &m_ROIStatistics : &m_Statistics);
    if (ptr->channels == 1)
        return ptr->stddev[0];
    else
        return (ptr->stddev[0] + ptr->stddev[1] + ptr->stddev[2]) / 3.0;
}
