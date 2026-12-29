#include "scene_service.h"
#include "i18n.h"

#include "d2d_api.h"
#include "native_profile.h"
#include "pdf_bridge.h"
#include "power_mode.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <cstring>
#include <windows.h>

namespace {

constexpr quint32 kPipeReqMagic = 0x5053464Cu; // "LFSP"
constexpr quint32 kPipeResMagic = 0x5253464Cu; // "LFSR"
constexpr qsizetype kPipeHeaderLen = 24;
constexpr quint32 kPipeKindSubmit = 1;
constexpr quint32 kPipeKindCancel = 2;
constexpr quint32 kPipeKindShutdown = 3;

template <typename T>
void appendLe(QByteArray& out, T value) {
    out.append(reinterpret_cast<const char*>(&value), static_cast<qsizetype>(sizeof(T)));
}

template <typename T>
bool readLe(const QByteArray& data, qsizetype& offset, T& value) {
    if (offset + static_cast<qsizetype>(sizeof(T)) > data.size()) {
        return false;
    }
    std::memcpy(&value, data.constData() + offset, sizeof(T));
    offset += static_cast<qsizetype>(sizeof(T));
    return true;
}

} // namespace

SceneService::SceneService(QObject* parent)
    : QObject(parent)
    , serviceDir_(QDir::tempPath() + "/leaflet-qt-scene-XXXXXX") {
    const QString nativeDir = resolveNativeBinDir();
    const QString candidate = QDir(nativeDir).filePath("leaflet-gpu-scene-worker.exe");
    if (!QFileInfo::exists(candidate)) {
        unavailableReason_ = QStringLiteral("leaflet-gpu-scene-worker.exe not found under %1").arg(nativeDir);
        return;
    }
    if (!serviceDir_.isValid()) {
        unavailableReason_ = QStringLiteral("Failed to create scene IPC directory");
        return;
    }
    workerExe_ = candidate;

    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::MergedChannels);
    connect(process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this](int, QProcess::ExitStatus) {
        if (!pending_.isEmpty()) {
            const auto copy = pending_;
            pending_.clear();
            pollTimer_->stop();
            for (const PendingJob& job : copy) {
                emit sceneFailed(job.generation, job.pageIndex, job.scale,
                                 QStringLiteral("GPU scene worker exited unexpectedly"));
            }
        }
    });

    powerSaver_ = spdf_power::is_battery_saver_active();
    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(powerSaver_ ? 30 : 12);
    connect(pollTimer_, &QTimer::timeout, this, &SceneService::pollRequests);
}

SceneService::~SceneService() {
    stopWorkers();
}

void SceneService::stopWorkers() {
    cancelAll();
    if (process_ && process_->state() != QProcess::NotRunning) {
        process_->kill();
        process_->waitForFinished(1500);
    }
    if (pipeProcess_ && pipeProcess_->state() != QProcess::NotRunning) {
        QByteArray frame;
        frame.reserve(kPipeHeaderLen);
        appendLe<quint32>(frame, kPipeReqMagic);
        appendLe<quint32>(frame, kPipeKindShutdown);
        appendLe<quint64>(frame, 0);
        appendLe<quint32>(frame, 0);
        appendLe<quint32>(frame, 0);
        pipeProcess_->write(frame);
        pipeProcess_->closeWriteChannel();
        if (!pipeProcess_->waitForFinished(1000)) {
            pipeProcess_->kill();
            pipeProcess_->waitForFinished(1000);
        }
    }
    if (inkService_) {
        inkService_->stopWorkers();
    }
}

bool SceneService::ensureWorkerRunning() {
    if (workerExe_.isEmpty() || !serviceDir_.isValid()) {
        return false;
    }
    if (process_->state() == QProcess::Running) {
        return true;
    }
    const QStringList args{
        QStringLiteral("--service"),
        QDir::toNativeSeparators(serviceDir_.path()),
        QString::number(QCoreApplication::applicationPid()),
    };
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto* key : {"LEAFLET_CMYK_PAGE","LEAFLET_DX12_CMYK","LEAFLET_FORCE_CMYK"})
        env.insert(key, ink_ ? "1" : "0");
    process_->setProcessEnvironment(env);
    process_->start(workerExe_, args);
    const bool started = process_->waitForStarted(3000);
    if (started) {
        applyWorkerPowerModeTo(process_);
    }
    return started;
}

bool SceneService::ensurePipeWorkerRunning() {
    if (workerExe_.isEmpty()) {
        return false;
    }
    if (!pipeProcess_) {
        pipeProcess_ = new QProcess(this);
        pipeProcess_->setProcessChannelMode(QProcess::SeparateChannels);
        connect(pipeProcess_, &QProcess::readyReadStandardOutput,
                this, &SceneService::onPipeReadyRead);
        connect(pipeProcess_, &QProcess::readyReadStandardError,
                this, [this]() {
            if (pipeProcess_) {
                (void)pipeProcess_->readAllStandardError();
            }
        });
        connect(pipeProcess_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                this, [this](int, QProcess::ExitStatus) {
            pipeReadBuf_.clear();
            if (!pipePending_.isEmpty()) {
                const auto copy = pipePending_;
                pipePending_.clear();
                for (const PendingJob& job : copy) {
                    emit sceneFailed(job.generation, job.pageIndex, job.scale,
                                     QStringLiteral("Encrypted GPU scene worker exited unexpectedly"));
                }
            }
        });
    }
    if (pipeProcess_->state() == QProcess::Running) {
        return true;
    }
    pipeReadBuf_.clear();
    const QStringList args{
        QStringLiteral("--pipe-service"),
        QString::number(QCoreApplication::applicationPid()),
    };
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto* key : {"LEAFLET_CMYK_PAGE","LEAFLET_DX12_CMYK","LEAFLET_FORCE_CMYK"})
        env.insert(key, ink_ ? "1" : "0");
    pipeProcess_->setProcessEnvironment(env);
    pipeProcess_->start(workerExe_, args);
    const bool started = pipeProcess_->waitForStarted(3000);
    if (started) {
        applyWorkerPowerModeTo(pipeProcess_);
    }
    return started;
}

void SceneService::applyWorkerPowerModeTo(QProcess* proc) {
    if (!proc || proc->state() != QProcess::Running) {
        return;
    }
    const qint64 pid = proc->processId();
    if (pid <= 0) {
        return;
    }
    HANDLE hProc = OpenProcess(PROCESS_SET_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (hProc) {
        spdf_power::apply_process_eco_qos(hProc, powerSaver_);
        CloseHandle(hProc);
    }
}

void SceneService::applyWorkerPowerMode() {
    applyWorkerPowerModeTo(process_);
    applyWorkerPowerModeTo(pipeProcess_);
}

void SceneService::setPowerSaver(bool enabled) {
    powerSaver_ = enabled;
    if (pollTimer_) {
        pollTimer_->setInterval(enabled ? 30 : 12);
    }
    applyWorkerPowerMode();
    if (inkService_) {
        inkService_->setPowerSaver(enabled);
    }
}

void SceneService::setDiskCache(const QString& dbPath, qint64 limitBytes) {
    cacheDbPath_ = dbPath;
    cacheLimitBytes_ = std::max<qint64>(0, limitBytes);
    if (inkService_) {
        inkService_->setDiskCache(dbPath, limitBytes);
    }
}

void SceneService::requestScene(
    int generation, const QString& pdfPath, int pageIndex, double scale,
    bool foreground, const QRectF& viewport, bool cmyk) {
    if (cmyk && !ink_) {
        if (!inkService_) {
            inkService_ = new SceneService(this);
            inkService_->ink_ = true;
            inkService_->setDiskCache(cacheDbPath_, cacheLimitBytes_);
            inkService_->setPowerSaver(powerSaver_);
            connect(inkService_, &SceneService::sceneReady, this, &SceneService::sceneReady);
            connect(inkService_, &SceneService::sceneFailed, this, &SceneService::sceneFailed);
        }
        return inkService_->requestScene(generation,pdfPath,pageIndex,scale,foreground,viewport,true);
    }
    const double clampedScale = std::clamp(scale, 1.0, 64.0);
    const auto& bridge = PdfBridge::instance();
    if (!bridge.isLoaded()) {
        emit sceneFailed(generation, pageIndex, clampedScale, bridge.loadError());
        return;
    }
    if (bridge.isEncrypted(pdfPath)) {
        submitPipeRequest(
            generation, pdfPath, pageIndex, clampedScale, foreground, viewport,
            bridge.passwordFor(pdfPath));
        return;
    }
    if (!ensureWorkerRunning()) {
        emit sceneFailed(generation, pageIndex, clampedScale,
                         unavailableReason_.isEmpty()
                             ? QStringLiteral("Failed to start GPU scene worker")
                             : unavailableReason_);
        return;
    }

    const QString id = QStringLiteral("%1_%2")
                           .arg(foreground ? 0 : 1)
                           .arg(nextSeq_++, 8, 10, QLatin1Char('0'));
    const QString outPath = QDir(serviceDir_.path()).filePath(id + QStringLiteral(".lfsw"));

    QStringList argv{
        QDir::toNativeSeparators(pdfPath),
        QDir::toNativeSeparators(outPath),
        QStringLiteral("--bridge"), QDir::toNativeSeparators(bridge.bridgeDllPath()),
        QStringLiteral("--mupdf"), QDir::toNativeSeparators(bridge.mupdfDllPath()),
        QStringLiteral("--expected-mupdf"), bridge.mupdfVersion(),
        QStringLiteral("--page"), QString::number(pageIndex),
        QStringLiteral("--scale"), QString::number(clampedScale, 'g', 8),
        QStringLiteral("--timeout"), QStringLiteral("30"),
    };
    if (foreground) {
        argv << QStringLiteral("--transfer-workers") << QStringLiteral("2");
    } else {
        argv << QStringLiteral("--transfer-workers") << QStringLiteral("1")
             << QStringLiteral("--prepare-workers") << QStringLiteral("1")
             << QStringLiteral("--background");
    }
    if (cacheLimitBytes_ > 0 && !cacheDbPath_.isEmpty()) {
        const QFileInfo fi(pdfPath);
        const QString keyInput = QStringLiteral("v2|%1|%2|%3|%4|%5")
                                     .arg(QDir::cleanPath(fi.absoluteFilePath()).toLower())
                                     .arg(fi.size())
                                     .arg(fi.lastModified().toMSecsSinceEpoch())
                                     .arg(pageIndex)
                                     .arg(ink_ ? QStringLiteral("cmyk") : QStringLiteral("rgb"));
        const QString key = QString::fromLatin1(
            QCryptographicHash::hash(keyInput.toUtf8(), QCryptographicHash::Sha256).toHex());
        argv << QStringLiteral("--cache-db") << QDir::toNativeSeparators(cacheDbPath_)
             << QStringLiteral("--cache-limit") << QString::number(cacheLimitBytes_)
             << QStringLiteral("--disk-cache-key") << key;
    }
    const QString traceFlag = QDir(serviceDir_.path()).filePath(QStringLiteral("trace.on"));
    const bool traceOn = NativeProfile::running.load(std::memory_order_relaxed);
    if (traceOn) {
        if (!QFileInfo::exists(traceFlag)) {
            QFile flag(traceFlag);
            if (flag.open(QIODevice::WriteOnly)) flag.close();
        }
    } else if (QFileInfo::exists(traceFlag)) {
        QFile::remove(traceFlag);
    }
    const bool useViewport = viewport.isValid() && !viewport.isEmpty();
    if (useViewport) {
        argv << QStringLiteral("--viewport")
             << QString::number(viewport.left(), 'g', 8)
             << QString::number(viewport.top(), 'g', 8)
             << QString::number(viewport.right(), 'g', 8)
             << QString::number(viewport.bottom(), 'g', 8);
    }
    QByteArray reqPayload;
    for (int i = 0; i < argv.size(); ++i) {
        if (i > 0) reqPayload.append('\0');
        reqPayload.append(argv[i].toUtf8());
    }

    const QString tmpReq = QDir(serviceDir_.path()).filePath(id + QStringLiteral(".req.tmp"));
    const QString finalReq = QDir(serviceDir_.path()).filePath(id + QStringLiteral(".req"));
    QFile file(tmpReq);
    if (!file.open(QIODevice::WriteOnly)) {
        emit sceneFailed(generation, pageIndex, clampedScale, QStringLiteral("Failed to write scene worker request"));
        return;
    }
    file.write(reqPayload);
    file.close();
    if (!QFile::rename(tmpReq, finalReq)) {
        QFile::remove(tmpReq);
        emit sceneFailed(generation, pageIndex, clampedScale, QStringLiteral("Failed to submit scene worker request"));
        return;
    }

    PendingJob job;
    job.id = id;
    job.generation = generation;
    job.pageIndex = pageIndex;
    job.scale = clampedScale;
    job.viewport = useViewport ? viewport : QRectF();
    job.resultPath = outPath;
    job.submitUs = NativeProfile::now();
    pending_.insert(id, job);
    if (!pollTimer_->isActive()) {
        pollTimer_->start();
    }
}

void SceneService::sendPipeCancel(quint64 seq) {
    if (!pipeProcess_ || pipeProcess_->state() != QProcess::Running) {
        return;
    }
    QByteArray frame;
    frame.reserve(kPipeHeaderLen);
    appendLe<quint32>(frame, kPipeReqMagic);
    appendLe<quint32>(frame, kPipeKindCancel);
    appendLe<quint64>(frame, seq);
    appendLe<quint32>(frame, 0);
    appendLe<quint32>(frame, 0);
    pipeProcess_->write(frame);
}

void SceneService::submitPipeRequest(
    int generation, const QString& pdfPath, int pageIndex, double clampedScale,
    bool foreground, const QRectF& viewport, const QString& password) {
    const auto& bridge = PdfBridge::instance();
    if (!ensurePipeWorkerRunning()) {
        emit sceneFailed(generation, pageIndex, clampedScale,
                         unavailableReason_.isEmpty()
                             ? QStringLiteral("Failed to start encrypted GPU scene worker")
                             : unavailableReason_);
        return;
    }
    const quint64 seq = nextSeq_++;
    QStringList argv{
        QDir::toNativeSeparators(pdfPath),
        QStringLiteral("-"),
        QStringLiteral("--bridge"), QDir::toNativeSeparators(bridge.bridgeDllPath()),
        QStringLiteral("--mupdf"), QDir::toNativeSeparators(bridge.mupdfDllPath()),
        QStringLiteral("--expected-mupdf"), bridge.mupdfVersion(),
        QStringLiteral("--page"), QString::number(pageIndex),
        QStringLiteral("--scale"), QString::number(clampedScale, 'g', 8),
        QStringLiteral("--timeout"), QStringLiteral("30"),
    };
    if (foreground) {
        argv << QStringLiteral("--transfer-workers") << QStringLiteral("2");
    } else {
        argv << QStringLiteral("--transfer-workers") << QStringLiteral("1")
             << QStringLiteral("--prepare-workers") << QStringLiteral("1")
             << QStringLiteral("--background");
    }
    const bool hasUserPw = !password.isEmpty();
    if (hasUserPw && cacheLimitBytes_ > 0 && !cacheDbPath_.isEmpty()) {
        const QFileInfo fi(pdfPath);
        const QString keyInput = QStringLiteral("v2-enc|%1|%2|%3|%4|%5")
                                     .arg(QDir::cleanPath(fi.absoluteFilePath()).toLower())
                                     .arg(fi.size())
                                     .arg(fi.lastModified().toMSecsSinceEpoch())
                                     .arg(pageIndex)
                                     .arg(ink_ ? QStringLiteral("cmyk") : QStringLiteral("rgb"));
        const QString key = QString::fromLatin1(
            QCryptographicHash::hash(keyInput.toUtf8(), QCryptographicHash::Sha256).toHex());
        argv << QStringLiteral("--cache-db") << QDir::toNativeSeparators(cacheDbPath_)
             << QStringLiteral("--cache-limit") << QString::number(cacheLimitBytes_)
             << QStringLiteral("--disk-cache-key") << key;
    }
    const bool useViewport = viewport.isValid() && !viewport.isEmpty();
    if (useViewport) {
        argv << QStringLiteral("--viewport")
             << QString::number(viewport.left(), 'g', 8)
             << QString::number(viewport.top(), 'g', 8)
             << QString::number(viewport.right(), 'g', 8)
             << QString::number(viewport.bottom(), 'g', 8);
    }
    QByteArray argvBytes;
    for (int i = 0; i < argv.size(); ++i) {
        if (i > 0) argvBytes.append('\0');
        argvBytes.append(argv[i].toUtf8());
    }
    QByteArray pwUtf8 = password.toUtf8();
    if (pwUtf8.size() > 4096) {
        std::memset(pwUtf8.data(), 0, static_cast<size_t>(pwUtf8.size()));
        emit sceneFailed(generation, pageIndex, clampedScale, QStringLiteral("PDF password exceeds pipe limit"));
        return;
    }
    QByteArray frame;
    frame.reserve(kPipeHeaderLen + argvBytes.size() + pwUtf8.size());
    appendLe<quint32>(frame, kPipeReqMagic);
    appendLe<quint32>(frame, kPipeKindSubmit);
    appendLe<quint64>(frame, seq);
    appendLe<quint32>(frame, static_cast<quint32>(argvBytes.size()));
    appendLe<quint32>(frame, static_cast<quint32>(pwUtf8.size()));
    frame.append(argvBytes);
    frame.append(pwUtf8);

    const qint64 written = pipeProcess_->write(frame);
    if (!pwUtf8.isEmpty()) {
        std::memset(pwUtf8.data(), 0, static_cast<size_t>(pwUtf8.size()));
    }
    if (frame.size() > kPipeHeaderLen + argvBytes.size()) {
        std::memset(frame.data() + kPipeHeaderLen + argvBytes.size(), 0,
                    static_cast<size_t>(frame.size() - kPipeHeaderLen - argvBytes.size()));
    }
    if (written != frame.size()) {
        emit sceneFailed(generation, pageIndex, clampedScale,
                         QStringLiteral("Failed to submit encrypted scene worker request"));
        return;
    }

    PendingJob job;
    job.seq = seq;
    job.generation = generation;
    job.pageIndex = pageIndex;
    job.scale = clampedScale;
    job.viewport = useViewport ? viewport : QRectF();
    job.submitUs = NativeProfile::now();
    pipePending_.insert(seq, job);
}

void SceneService::onPipeReadyRead() {
    if (!pipeProcess_) {
        return;
    }
    pipeReadBuf_.append(pipeProcess_->readAllStandardOutput());
    while (pipeReadBuf_.size() >= kPipeHeaderLen) {
        qsizetype off = 0;
        quint32 magic = 0;
        quint32 status = 0;
        quint64 seq = 0;
        quint64 payloadLen = 0;
        if (!readLe(pipeReadBuf_, off, magic) || !readLe(pipeReadBuf_, off, status) ||
            !readLe(pipeReadBuf_, off, seq) || !readLe(pipeReadBuf_, off, payloadLen) ||
            magic != kPipeResMagic) {
            pipeReadBuf_.clear();
            const auto copy = pipePending_;
            pipePending_.clear();
            for (const PendingJob& job : copy) {
                emit sceneFailed(job.generation, job.pageIndex, job.scale,
                                 QStringLiteral("Encrypted GPU scene worker framing error"));
            }
            if (pipeProcess_ && pipeProcess_->state() != QProcess::NotRunning) {
                pipeProcess_->kill();
            }
            return;
        }
        if (payloadLen > static_cast<quint64>(512 * 1024 * 1024)) {
            pipeReadBuf_.clear();
            const auto copy = pipePending_;
            pipePending_.clear();
            for (const PendingJob& job : copy) {
                emit sceneFailed(job.generation, job.pageIndex, job.scale,
                                 QStringLiteral("Encrypted GPU scene worker payload exceeded limit"));
            }
            if (pipeProcess_ && pipeProcess_->state() != QProcess::NotRunning) {
                pipeProcess_->kill();
            }
            return;
        }
        const qsizetype totalLen = kPipeHeaderLen + static_cast<qsizetype>(payloadLen);
        if (pipeReadBuf_.size() < totalLen) {
            return;
        }
        const QByteArray payload = pipeReadBuf_.mid(kPipeHeaderLen, static_cast<qsizetype>(payloadLen));
        pipeReadBuf_.remove(0, totalLen);

        const auto it = pipePending_.find(seq);
        if (it == pipePending_.end()) {
            continue;
        }
        const PendingJob job = it.value();
        pipePending_.erase(it);
        if (status == 2) {
            continue;
        }
        const qint64 finishedUs = NativeProfile::now();
        if (NativeProfile::running.load(std::memory_order_relaxed)) {
            NativeProfile::recordWorker(
                QStringLiteral("GPU Scene Worker"),
                trKo("암호 장면 컴파일 · p.%1").arg(job.pageIndex + 1),
                job.submitUs,
                std::max<qint64>(1, finishedUs - job.submitUs),
                0);
        }
        QByteArray lfsc;
        quint32 commands = 0;
        bool hasImageDownsample = false;
        QString err;
        if (status == 0) {
            if (parseResultBlob(payload, lfsc, commands, hasImageDownsample, err)) {
                emit sceneReady(job.generation, job.pageIndex, job.scale, job.viewport,
                                hasImageDownsample, lfsc, commands);
            } else {
                emit sceneFailed(job.generation, job.pageIndex, job.scale, err);
            }
        } else {
            if (payload.size() >= 64 && std::memcmp(payload.constData(), "LFSW\x01\0\0\0", 8) == 0) {
                parseResultBlob(payload, lfsc, commands, hasImageDownsample, err);
            } else {
                err = QString::fromUtf8(payload);
            }
            emit sceneFailed(job.generation, job.pageIndex, job.scale, err);
        }
    }
}

void SceneService::cancelGeneration(int generation) {
    if (inkService_) inkService_->cancelGeneration(generation);
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it.value().generation == generation) {
            QFile cancelFile(QDir(serviceDir_.path()).filePath(it.value().id + QStringLiteral(".cancel")));
            if (cancelFile.open(QIODevice::WriteOnly)) {
                cancelFile.close();
            }
            QFile::remove(QDir(serviceDir_.path()).filePath(it.value().id + QStringLiteral(".req")));
            QFile::remove(QDir(serviceDir_.path()).filePath(it.value().id + QStringLiteral(".tmp")));
            QFile::remove(it.value().resultPath);
            QFile::remove(QDir(serviceDir_.path()).filePath(it.value().id + QStringLiteral(".lanes")));
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = pipePending_.begin(); it != pipePending_.end();) {
        if (it.value().generation == generation) {
            sendPipeCancel(it.key());
            it = pipePending_.erase(it);
        } else {
            ++it;
        }
    }
    if (pending_.isEmpty() && pollTimer_) {
        pollTimer_->stop();
    }
}

void SceneService::cancelAll() {
    if (inkService_) inkService_->cancelAll();
    if (pollTimer_) {
        pollTimer_->stop();
    }
    for (const PendingJob& job : pending_) {
        QFile cancelFile(QDir(serviceDir_.path()).filePath(job.id + QStringLiteral(".cancel")));
        if (cancelFile.open(QIODevice::WriteOnly)) {
            cancelFile.close();
        }
        QFile::remove(QDir(serviceDir_.path()).filePath(job.id + QStringLiteral(".req")));
        QFile::remove(QDir(serviceDir_.path()).filePath(job.id + QStringLiteral(".tmp")));
        QFile::remove(job.resultPath);
        QFile::remove(QDir(serviceDir_.path()).filePath(job.id + QStringLiteral(".lanes")));
    }
    pending_.clear();
    for (auto it = pipePending_.cbegin(); it != pipePending_.cend(); ++it) {
        sendPipeCancel(it.key());
    }
    pipePending_.clear();
}

void SceneService::pollRequests() {
    if (pending_.isEmpty()) {
        pollTimer_->stop();
        return;
    }
    const QStringList ids = pending_.keys();
    for (const QString& id : ids) {
        const QString donePath = QDir(serviceDir_.path()).filePath(id + QStringLiteral(".done"));
        if (!QFileInfo::exists(donePath)) {
            continue;
        }
        const PendingJob job = pending_.take(id);
        QFile::remove(donePath);

        const qint64 finishedUs = NativeProfile::now();
        const QString lanesPath = QDir(serviceDir_.path()).filePath(id + QStringLiteral(".lanes"));
        bool recordedLanes = false;
        if (NativeProfile::running.load(std::memory_order_relaxed) && QFileInfo::exists(lanesPath)) {
            QFile lf(lanesPath);
            if (lf.open(QIODevice::ReadOnly)) {
                struct LaneSpan { int lane; bool prep; qint64 sNs; qint64 eNs; };
                QVector<LaneSpan> spans;
                qint64 minStartNs = 0;
                const QString text = QString::fromUtf8(lf.readAll());
                lf.close();
                for (const QString& line : text.split('\n', Qt::SkipEmptyParts)) {
                    const QStringList parts = line.trimmed().split('\t');
                    if (parts.size() != 4) continue;
                    bool ok0 = false, ok2 = false, ok3 = false;
                    const int lane = parts[0].toInt(&ok0);
                    const qint64 sNs = parts[2].toLongLong(&ok2);
                    const qint64 eNs = parts[3].toLongLong(&ok3);
                    if (!ok0 || !ok2 || !ok3 || eNs <= sNs) continue;
                    if (spans.isEmpty() || sNs < minStartNs) minStartNs = sNs;
                    spans.append(LaneSpan{lane, parts[1] == QStringLiteral("M"), sNs, eNs});
                }
                if (!spans.isEmpty()) {
                    recordedLanes = true;
                    for (const LaneSpan& sp : spans) {
                        const qint64 startUs = job.submitUs + (sp.sNs - minStartNs) / 1000;
                        const qint64 elapsedUs = std::max<qint64>(1, (sp.eNs - sp.sNs) / 1000);
                        const QString label = QStringLiteral("%1 · p.%2")
                                                  .arg(sp.prep ? trKo("장면 준비") : trKo("경로 경계"))
                                                  .arg(job.pageIndex + 1);
                        const QString workerModule = (sp.lane >= 0)
                                                         ? QStringLiteral("GPU Scene Worker #%1").arg(sp.lane)
                                                         : QStringLiteral("GPU Scene Worker");
                        NativeProfile::recordWorker(
                            workerModule, label, startUs, elapsedUs, 0);
                    }
                }
            }
        }
        QFile::remove(lanesPath);
        if (!recordedLanes && NativeProfile::running.load(std::memory_order_relaxed)) {
            NativeProfile::recordWorker(
                QStringLiteral("GPU Scene Worker"),
                trKo("장면 컴파일 · p.%1").arg(job.pageIndex + 1),
                job.submitUs,
                std::max<qint64>(1, finishedUs - job.submitUs),
                0);
        }

        QByteArray lfsc;
        quint32 commands = 0;
        bool hasImageDownsample = false;
        QString err;
        const bool ok = parseResultFile(job.resultPath, lfsc, commands, hasImageDownsample, err);
        QFile::remove(job.resultPath);
        if (ok) {
            emit sceneReady(
                job.generation, job.pageIndex, job.scale, job.viewport,
                hasImageDownsample, lfsc, commands);
        } else {
            emit sceneFailed(job.generation, job.pageIndex, job.scale, err);
        }
    }
    if (pending_.isEmpty()) {
        pollTimer_->stop();
    }
}

bool SceneService::parseResultFile(
    const QString& path, QByteArray& outLfsc, quint32& outCommands,
    bool& outHasImageDownsample, QString& outError) const {
    outHasImageDownsample = false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        outError = QStringLiteral("Missing scene worker result");
        return false;
    }
    const QByteArray blob = file.readAll();
    file.close();
    return parseResultBlob(blob, outLfsc, outCommands, outHasImageDownsample, outError);
}

bool SceneService::parseResultBlob(
    const QByteArray& blob, QByteArray& outLfsc, quint32& outCommands,
    bool& outHasImageDownsample, QString& outError) const {
    outHasImageDownsample = false;

    // LFSW\x01\0\0\0 header: 64 bytes
    // 8 (magic) + 4 (error) + 8 (scale) + 4 (has_viewport) + 32 (viewport[4]) + 8 (payload_len)
    constexpr qsizetype kLfswHeaderBytes = 64;
    if (blob.size() < kLfswHeaderBytes || std::memcmp(blob.constData(), "LFSW\x01\0\0\0", 8) != 0) {
        outError = QStringLiteral("Invalid LFSW header");
        return false;
    }
    qsizetype at = 8;
    quint32 errorFlag = 0;
    double scale = 0.0;
    quint32 hasViewport = 0;
    double viewport[4] = {};
    quint64 payloadLen = 0;
    if (!readLe(blob, at, errorFlag) || !readLe(blob, at, scale) || !readLe(blob, at, hasViewport) ||
        !readLe(blob, at, viewport[0]) || !readLe(blob, at, viewport[1]) ||
        !readLe(blob, at, viewport[2]) || !readLe(blob, at, viewport[3]) ||
        !readLe(blob, at, payloadLen) || at != kLfswHeaderBytes) {
        outError = QStringLiteral("Truncated LFSW header");
        return false;
    }
    if (payloadLen > static_cast<quint64>(blob.size() - kLfswHeaderBytes)) {
        outError = QStringLiteral("Truncated LFSW payload");
        return false;
    }
    const QByteArray payload = blob.mid(kLfswHeaderBytes, static_cast<qsizetype>(payloadLen));
    if (errorFlag != 0) {
        outError = QString::fromUtf8(payload);
        return false;
    }

    // LFDC\x01\0\0\0 container
    if (payload.size() < 64 || std::memcmp(payload.constData(), "LFDC\x01\0\0\0", 8) != 0) {
        outError = QStringLiteral("Invalid LFDC header");
        return false;
    }
    qsizetype p = 8;
    double lfdcScale = 0.0;
    quint32 commands = 0;
    quint16 featureCount = 0;
    quint64 packetLen = 0;
    quint16 chunkCount = 0;
    if (!readLe(payload, p, lfdcScale) || !readLe(payload, p, commands) ||
        !readLe(payload, p, featureCount) || !readLe(payload, p, packetLen) ||
        !readLe(payload, p, chunkCount)) {
        outError = QStringLiteral("Truncated LFDC metadata");
        return false;
    }
    for (quint16 i = 0; i < featureCount; ++i) {
        quint16 flen = 0;
        if (!readLe(payload, p, flen) || p + flen > payload.size()) {
            outError = QStringLiteral("Invalid LFDC feature table");
            return false;
        }
        if (flen == 16 && std::memcmp(payload.constData() + p, "image-downsample", 16) == 0) {
            outHasImageDownsample = true;
        }
        p += flen;
    }
    if (p + 32 > payload.size()) {
        outError = QStringLiteral("Truncated LFDC digest");
        return false;
    }
    p += 32; // SHA-256 digest

    outLfsc.clear();
    outLfsc.reserve(static_cast<qsizetype>(packetLen));
    for (quint16 c = 0; c < chunkCount; ++c) {
        quint8 codec = 0;
        quint32 rawLen = 0;
        quint32 storedLen = 0;
        if (!readLe(payload, p, codec) || !readLe(payload, p, rawLen) || !readLe(payload, p, storedLen)) {
            outError = QStringLiteral("Truncated LFDC chunk header");
            return false;
        }
        if (codec == 0) {
            if (storedLen != rawLen || p + static_cast<qsizetype>(storedLen) > payload.size()) {
                outError = QStringLiteral("Corrupt raw LFDC chunk");
                return false;
            }
            outLfsc.append(payload.constData() + p, static_cast<qsizetype>(storedLen));
            p += static_cast<qsizetype>(storedLen);
        } else if (codec == 1) {
            if (p + static_cast<qsizetype>(storedLen) > payload.size() || storedLen < 12) {
                outError = QStringLiteral("Truncated LZ4 LFDC chunk");
                return false;
            }
            const char* chunkPtr = payload.constData() + p;
            p += static_cast<qsizetype>(storedLen);
            if (std::memcmp(chunkPtr, "LFZ1", 4) != 0) {
                outError = QStringLiteral("Invalid LFZ1 chunk magic");
                return false;
            }
            quint64 declaredRaw = 0;
            std::memcpy(&declaredRaw, chunkPtr + 4, sizeof(declaredRaw));
            if (declaredRaw != rawLen) {
                outError = QStringLiteral("Mismatched LFZ1 chunk size");
                return false;
            }
            const qsizetype baseOut = outLfsc.size();
            outLfsc.resize(baseOut + static_cast<qsizetype>(rawLen));
            auto* dst = reinterpret_cast<std::uint8_t*>(outLfsc.data() + baseOut);
            std::size_t off = 12;
            std::size_t dstOff = 0;
            constexpr std::size_t kMaxBlock = 4u * 1024u * 1024u;
            while (off < static_cast<std::size_t>(storedLen)) {
                if (off + 8 > static_cast<std::size_t>(storedLen)) {
                    outError = QStringLiteral("Truncated LFZ1 block header");
                    return false;
                }
                quint32 blockRaw = 0;
                quint32 blockPacked = 0;
                std::memcpy(&blockRaw, chunkPtr + off, sizeof(blockRaw));
                std::memcpy(&blockPacked, chunkPtr + off + 4, sizeof(blockPacked));
                off += 8;
                if (blockRaw == 0 || blockRaw > kMaxBlock ||
                    blockRaw > static_cast<std::size_t>(rawLen) - dstOff ||
                    blockPacked > static_cast<std::size_t>(storedLen) - off) {
                    outError = QStringLiteral("Invalid LFZ1 block budget");
                    return false;
                }
                if (!lz4DecompressBlock(
                        reinterpret_cast<const std::uint8_t*>(chunkPtr + off),
                        static_cast<std::size_t>(blockPacked),
                        dst + dstOff,
                        static_cast<std::size_t>(blockRaw))) {
                    outError = QStringLiteral("Failed to decompress LFZ1 block");
                    return false;
                }
                off += static_cast<std::size_t>(blockPacked);
                dstOff += static_cast<std::size_t>(blockRaw);
            }
            if (dstOff != static_cast<std::size_t>(rawLen)) {
                outError = QStringLiteral("Incomplete LFZ1 chunk");
                return false;
            }
        } else {
            outError = QStringLiteral("Unsupported LFDC chunk codec");
            return false;
        }
    }

    if (outLfsc.size() != static_cast<qsizetype>(packetLen) ||
        outLfsc.size() < 8 || std::memcmp(outLfsc.constData(), "LFSC\x04\0\0\0", 8) != 0) {
        outError = QStringLiteral("Decoded payload is not LFSC v4");
        return false;
    }
    outCommands = commands;
    return true;
}
