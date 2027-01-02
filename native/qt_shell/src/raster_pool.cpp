#include "raster_pool.h"

#include "native_profile.h"
#include "power_mode.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include <windows.h>

namespace {

constexpr quint32 kLrwMagic = 0x4C525731u; // "LRW1"
constexpr quint32 kMaxPathBytes = 64u * 1024u;
constexpr quint32 kMaxPixelBytes = 128u * 1024u * 1024u;

#pragma pack(push, 1)
struct RequestHeader {
    quint32 magic;
    quint32 kind; // 0 = bgra, 1 = clip_bgra, 2 = overprint_bgra
    qint32 pageIndex;
    qint32 maxDim;
    float scale;
    quint32 proofCmyk;
    float clipL;
    float clipT;
    float clipR;
    float clipB;
    quint32 pathBytes;
    quint32 passwordBytes;
    quint32 layoutBytes;
};

struct ResponseHeader {
    quint32 magic;
    quint32 ok;
    qint32 width;
    qint32 height;
    float actualL;
    float actualT;
    float actualR;
    float actualB;
    qint64 wallUs;
    qint64 cpuUs;
    quint32 pixelBytes;
    quint32 reserved;
};
#pragma pack(pop)

bool readExact(HANDLE h, void* dst, size_t bytes) {
    auto* ptr = static_cast<unsigned char*>(dst);
    size_t done = 0;
    while (done < bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes - done, 16u * 1024u * 1024u));
        DWORD got = 0;
        if (!ReadFile(h, ptr + done, chunk, &got, nullptr) || got == 0) {
            return false;
        }
        done += got;
    }
    return true;
}

bool writeExact(HANDLE h, const void* src, size_t bytes) {
    const auto* ptr = static_cast<const unsigned char*>(src);
    size_t done = 0;
    while (done < bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes - done, 16u * 1024u * 1024u));
        DWORD put = 0;
        if (!WriteFile(h, ptr + done, chunk, &put, nullptr) || put == 0) {
            return false;
        }
        done += put;
    }
    return true;
}

int resolveWorkerCount() {
    bool ok = false;
    const int envVal = qEnvironmentVariableIntValue("LEAFLET_CPU_WORKERS", &ok);
    if (ok && envVal >= 1) {
        return std::clamp(envVal, 1, 8);
    }
    const int cores = std::max(1, QThread::idealThreadCount());
    return std::clamp(cores / 2, 2, 4);
}

QImage copyContiguousBgra(const QByteArray& raw, int w, int h) {
    if (w <= 0 || h <= 0) return {};
    const size_t rowBytes = static_cast<size_t>(w) * 4u;
    if (static_cast<size_t>(raw.size()) < rowBytes * static_cast<size_t>(h)) return {};
    QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
    if (img.isNull()) return {};
    const auto* src = reinterpret_cast<const unsigned char*>(raw.constData());
    for (int y = 0; y < h; ++y) {
        std::memcpy(img.scanLine(y), src + static_cast<size_t>(y) * rowBytes, rowBytes);
    }
    return img;
}

} // namespace

int runRasterWorker(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString packagedBin = appDir + QStringLiteral("/_internal/native");
    if (QFileInfo::exists(packagedBin + QStringLiteral("/spdf_d2d_renderer.dll"))) {
        if (!qEnvironmentVariableIsSet("LEAFLET_NATIVE_BIN")) {
            qputenv("LEAFLET_NATIVE_BIN", packagedBin.toUtf8());
        }
        if (!qEnvironmentVariableIsSet("LEAFLET_MUPDF_DIR")) {
            if (QFileInfo::exists(appDir + QStringLiteral("/mupdfcpp64.dll"))) {
                qputenv("LEAFLET_MUPDF_DIR", appDir.toUtf8());
            } else if (QFileInfo::exists(appDir + QStringLiteral("/_internal/pymupdf/mupdfcpp64.dll"))) {
                qputenv("LEAFLET_MUPDF_DIR", (appDir + QStringLiteral("/_internal/pymupdf")).toUtf8());
            }
        }
    }

    auto& bridge = PdfBridge::instance();
    const HANDLE inPipe = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE outPipe = GetStdHandle(STD_OUTPUT_HANDLE);
    if (inPipe == INVALID_HANDLE_VALUE || outPipe == INVALID_HANDLE_VALUE || !inPipe || !outPipe) {
        return 2;
    }

    while (true) {
        RequestHeader req{};
        if (!readExact(inPipe, &req, sizeof(req))) {
            return 0;
        }
        if (req.magic != kLrwMagic || req.pathBytes == 0 || req.pathBytes > kMaxPathBytes) {
            return 1;
        }
        QByteArray pathUtf8(static_cast<qsizetype>(req.pathBytes), Qt::Uninitialized);
        if (!readExact(inPipe, pathUtf8.data(), req.pathBytes)) {
            return 0;
        }
        const QString pdfPath = QString::fromUtf8(pathUtf8);
        if (req.passwordBytes > 0) {
            if (req.passwordBytes > 4096u) {
                return 1;
            }
            QByteArray pwUtf8(static_cast<qsizetype>(req.passwordBytes), Qt::Uninitialized);
            if (!readExact(inPipe, pwUtf8.data(), req.passwordBytes)) {
                return 0;
            }
            bridge.authenticate(pdfPath, QString::fromUtf8(pwUtf8));
        }
        if (req.layoutBytes > 0) {
            if (req.layoutBytes > 65536u) {
                return 1;
            }
            QByteArray layoutJson(static_cast<qsizetype>(req.layoutBytes), Qt::Uninitialized);
            if (!readExact(inPipe, layoutJson.data(), req.layoutBytes)) {
                return 0;
            }
            const QJsonObject lo = QJsonDocument::fromJson(layoutJson).object();
            if (!lo.isEmpty()) {
                bridge.setEpubLayout(
                    pdfPath,
                    static_cast<float>(lo.value(QStringLiteral("w")).toDouble(520.0)),
                    static_cast<float>(lo.value(QStringLiteral("h")).toDouble(740.0)),
                    static_cast<float>(lo.value(QStringLiteral("em")).toDouble(13.0)),
                    lo.value(QStringLiteral("css")).toString());
            }
        }

        const qint64 startWall = NativeProfile::now();
        const qint64 startCpu = NativeProfile::cpu();
        bridge.setThreadProof(req.proofCmyk != 0);

        QImage image;
        QRectF actualClip;
        if (req.kind == 1) {
            const QRectF clip(QPointF(req.clipL, req.clipT), QPointF(req.clipR, req.clipB));
            PdfClipRender r = bridge.renderClipBgra(pdfPath, req.pageIndex, req.scale, clip, req.maxDim);
            image = std::move(r.image);
            actualClip = r.actualPageRect;
        } else if (req.kind == 2) {
            image = bridge.renderOverprintBgra(pdfPath, req.pageIndex, req.scale, req.maxDim);
        } else if (req.kind == 3) {
            if (pdfPath.endsWith(QLatin1String(".epub"), Qt::CaseInsensitive)) {
                image = bridge.extractEmbeddedPreview(pdfPath, req.maxDim);
                if (image.isNull()) {
                    image = bridge.renderBgra(pdfPath, 0, req.scale, req.maxDim);
                }
            } else if (pdfPath.endsWith(QLatin1String(".hwp"), Qt::CaseInsensitive) ||
                       pdfPath.endsWith(QLatin1String(".hwpx"), Qt::CaseInsensitive)) {
                image = bridge.extractEmbeddedPreview(pdfPath, req.maxDim);
            } else {
                image = bridge.renderBgra(pdfPath, req.pageIndex, req.scale, req.maxDim);
            }
        } else {
            image = bridge.renderBgra(pdfPath, req.pageIndex, req.scale, req.maxDim);
        }

        bridge.setThreadProof(false);
        const qint64 wallUs = std::max<qint64>(1, NativeProfile::now() - startWall);
        const qint64 cpuUs = std::max<qint64>(0, NativeProfile::cpu() - startCpu);

        ResponseHeader resp{};
        resp.magic = kLrwMagic;
        resp.wallUs = wallUs;
        resp.cpuUs = cpuUs;

        if (!image.isNull() && image.width() > 0 && image.height() > 0) {
            const QImage bgra = (image.format() == QImage::Format_ARGB32_Premultiplied)
                                    ? image
                                    : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            const size_t rowBytes = static_cast<size_t>(bgra.width()) * 4u;
            const size_t totalBytes = rowBytes * static_cast<size_t>(bgra.height());
            if (totalBytes > 0 && totalBytes <= kMaxPixelBytes) {
                resp.ok = 1;
                resp.width = bgra.width();
                resp.height = bgra.height();
                resp.actualL = static_cast<float>(actualClip.left());
                resp.actualT = static_cast<float>(actualClip.top());
                resp.actualR = static_cast<float>(actualClip.right());
                resp.actualB = static_cast<float>(actualClip.bottom());
                resp.pixelBytes = static_cast<quint32>(totalBytes);
                if (!writeExact(outPipe, &resp, sizeof(resp))) {
                    return 0;
                }
                if (static_cast<size_t>(bgra.bytesPerLine()) == rowBytes) {
                    if (!writeExact(outPipe, bgra.constBits(), totalBytes)) {
                        return 0;
                    }
                } else {
                    for (int y = 0; y < bgra.height(); ++y) {
                        if (!writeExact(outPipe, bgra.constScanLine(y), rowBytes)) {
                            return 0;
                        }
                    }
                }
                continue;
            }
        }

        if (!writeExact(outPipe, &resp, sizeof(resp))) {
            return 0;
        }
    }
}

RasterWorkerPool& RasterWorkerPool::instance() {
    static RasterWorkerPool pool;
    return pool;
}

RasterWorkerPool::RasterWorkerPool()
    : workerCount_(resolveWorkerCount())
    , powerSaver_(spdf_power::is_battery_saver_active()) {}

int RasterWorkerPool::pickJobIndexLocked(int workerIdx) const {
    if (queue_.empty()) return -1;
    const int topPriority = queue_.front().priority;
    for (size_t i = 0; i < queue_.size() && queue_[i].priority == topPriority; ++i) {
        if (queue_[i].preferredWorker == workerIdx) {
            return static_cast<int>(i);
        }
    }
    for (size_t i = 0; i < queue_.size() && queue_[i].priority == topPriority; ++i) {
        const int pref = queue_[i].preferredWorker;
        if (pref < 0 || pref >= workerCount_ ||
            static_cast<size_t>(pref) >= workerBusy_.size() ||
            workerBusy_[static_cast<size_t>(pref)]) {
            return static_cast<int>(i);
        }
    }
    for (size_t i = 0; i < queue_.size(); ++i) {
        if (queue_[i].preferredWorker == workerIdx) {
            return static_cast<int>(i);
        }
    }
    for (size_t i = 0; i < queue_.size(); ++i) {
        const int pref = queue_[i].preferredWorker;
        if (pref < 0 || pref >= workerCount_ ||
            static_cast<size_t>(pref) >= workerBusy_.size() ||
            workerBusy_[static_cast<size_t>(pref)]) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void RasterWorkerPool::setPowerSaver(bool enabled) {
    powerSaver_.store(enabled, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mutex_);
    for (const WorkerHandle& h : handles_) {
        if (h.process) {
            spdf_power::apply_process_eco_qos(static_cast<HANDLE>(h.process), enabled);
        }
    }
    for (void* p : activeProcs_) {
        if (p) {
            spdf_power::apply_process_eco_qos(static_cast<HANDLE>(p), enabled);
        }
    }
    cv_.notify_all();
}

RasterWorkerPool::~RasterWorkerPool() {
    shutdown();
}

void RasterWorkerPool::ensureStarted() {
    if (started_ || stopping_) return;
    started_ = true;
    workerBusy_.assign(static_cast<size_t>(workerCount_), false);
    nextWorkerTurn_ = 0;
    handles_.resize(static_cast<size_t>(workerCount_));
    activeProcs_.assign(static_cast<size_t>(workerCount_), nullptr);
    threads_.reserve(static_cast<size_t>(workerCount_));
    for (int i = 0; i < workerCount_; ++i) {
        threads_.emplace_back(&RasterWorkerPool::workerLoop, this, i);
    }
}

void RasterWorkerPool::enqueueRenderBgra(
    int priority,
    QString label,
    QString pdfPath,
    int pageIndex,
    float scale,
    int maxDim,
    bool proofCmyk,
    std::function<bool()> isCancelled,
    std::function<void(QImage)> onDone) {
    Job job;
    job.priority = priority;
    job.kind = 0;
    job.label = std::move(label);
    job.pdfPath = std::move(pdfPath);
    job.pageIndex = pageIndex;
    job.scale = scale;
    job.maxDim = maxDim;
    job.proofCmyk = proofCmyk;
    job.isCancelled = std::move(isCancelled);
    job.onBgraDone = std::move(onDone);
    enqueue(std::move(job));
}

void RasterWorkerPool::enqueueRenderClipBgra(
    int priority,
    QString label,
    QString pdfPath,
    int pageIndex,
    float scale,
    const QRectF& pageClip,
    int maxDim,
    bool proofCmyk,
    std::function<bool()> isCancelled,
    std::function<void(PdfClipRender)> onDone) {
    Job job;
    job.priority = priority;
    job.kind = 1;
    job.label = std::move(label);
    job.pdfPath = std::move(pdfPath);
    job.pageIndex = pageIndex;
    job.scale = scale;
    job.pageClip = pageClip;
    job.maxDim = maxDim;
    job.proofCmyk = proofCmyk;
    job.isCancelled = std::move(isCancelled);
    job.onClipDone = std::move(onDone);
    enqueue(std::move(job));
}

void RasterWorkerPool::enqueueRenderBgraBanded(
    int priority,
    QString label,
    QString pdfPath,
    int pageIndex,
    QSizeF pageSize,
    float scale,
    int maxDim,
    bool proofCmyk,
    std::function<bool()> isCancelled,
    std::function<void(QImage)> onDone) {
    const double pw = pageSize.width();
    const double ph = pageSize.height();
    if (workerCount_ < 2 || pw <= 1.0 || ph <= 1.0 || !std::isfinite(scale) || scale <= 0.0f) {
        enqueueRenderBgra(
            priority, std::move(label), std::move(pdfPath), pageIndex,
            scale, maxDim, proofCmyk, std::move(isCancelled), std::move(onDone));
        return;
    }

    const int clampedMax = std::clamp(maxDim, 64, 4096);
    double effScale = double(scale);
    effScale = std::min(effScale, double(clampedMax) / std::max(pw, ph));
    effScale = std::min(effScale, std::sqrt(16000000.0 / (pw * ph)));
    effScale = std::max(effScale, 1.0 / std::max(pw, ph));
    const int fullW = std::max(1, static_cast<int>(std::ceil(pw * effScale)));
    const int fullH = std::max(1, static_cast<int>(std::ceil(ph * effScale)));

    if (fullH < 400 || static_cast<qint64>(fullW) * fullH < 200000) {
        enqueueRenderBgra(
            priority, std::move(label), std::move(pdfPath), pageIndex,
            scale, maxDim, proofCmyk, std::move(isCancelled), std::move(onDone));
        return;
    }

    const int bands = workerCount_;
    struct BandState {
        std::mutex mu;
        QImage canvas;
        int remaining = 0;
        bool failed = false;
        std::function<bool()> isCancelled;
        std::function<void(QImage)> onDone;
    };
    auto state = std::make_shared<BandState>();
    state->canvas = QImage(fullW, fullH, QImage::Format_ARGB32_Premultiplied);
    if (state->canvas.isNull()) {
        enqueueRenderBgra(
            priority, std::move(label), std::move(pdfPath), pageIndex,
            scale, maxDim, proofCmyk, std::move(isCancelled), std::move(onDone));
        return;
    }
    state->canvas.fill(Qt::white);
    state->remaining = bands;
    state->isCancelled = std::move(isCancelled);
    state->onDone = std::move(onDone);

    for (int b = 0; b < bands; ++b) {
        const int y0 = (fullH * b) / bands;
        const int y1 = (fullH * (b + 1)) / bands;
        const double cy0 = (b == 0) ? 0.0 : (double(y0) + 0.25) / effScale;
        const double cy1 = (b == bands - 1) ? ph : (double(y1) - 0.25) / effScale;
        const QRectF bandClip(QPointF(0.0, cy0), QPointF(pw, cy1));
        auto combinedCancelled = [state]() {
            return state->isCancelled && state->isCancelled();
        };
        enqueueRenderClipBgra(
            priority,
            label,
            pdfPath,
            pageIndex,
            static_cast<float>(effScale),
            bandClip,
            clampedMax,
            proofCmyk,
            std::move(combinedCancelled),
            [state, y0, effScale, fullW, fullH](PdfClipRender part) {
                QImage finished;
                std::function<void(QImage)> callback;
                bool emitResult = false;
                bool failed = false;
                {
                    std::lock_guard<std::mutex> lock(state->mu);
                    if (part.image.isNull()) {
                        state->failed = true;
                    } else {
                        const QImage src = (part.image.format() == QImage::Format_ARGB32_Premultiplied)
                                               ? part.image
                                               : part.image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
                        const int dstY = (part.actualPageRect.isValid() && !part.actualPageRect.isEmpty())
                                             ? std::clamp(qRound(part.actualPageRect.top() * effScale), 0, fullH)
                                             : y0;
                        const int copyW = std::min(fullW, src.width());
                        const int copyH = std::min(fullH - dstY, src.height());
                        const size_t copyBytes = static_cast<size_t>(std::max(0, copyW)) * 4u;
                        for (int row = 0; row < copyH; ++row) {
                            std::memcpy(
                                state->canvas.scanLine(dstY + row),
                                src.constScanLine(row),
                                copyBytes);
                        }
                    }
                    if (--state->remaining == 0) {
                        failed = state->failed;
                        finished = std::move(state->canvas);
                        callback = std::move(state->onDone);
                        emitResult = true;
                    }
                }
                if (emitResult && callback && !(state->isCancelled && state->isCancelled())) {
                    callback(failed ? QImage() : std::move(finished));
                }
            });
    }
}

void RasterWorkerPool::enqueueRenderClipBgraBanded(
    int priority,
    QString label,
    QString pdfPath,
    int pageIndex,
    QSizeF pageSize,
    float scale,
    const QRectF& pageClip,
    int maxDim,
    bool proofCmyk,
    std::function<bool()> isCancelled,
    std::function<void(PdfClipRender)> onDone) {
    const double pw = pageSize.width();
    const double ph = pageSize.height();
    if (workerCount_ < 2 || pw <= 1.0 || ph <= 1.0 || !pageClip.isValid() || pageClip.isEmpty() ||
        !std::isfinite(scale) || scale <= 0.0f) {
        enqueueRenderClipBgra(
            priority, std::move(label), std::move(pdfPath), pageIndex,
            scale, pageClip, maxDim, proofCmyk, std::move(isCancelled), std::move(onDone));
        return;
    }

    const double cx0 = std::clamp(double(std::min(pageClip.left(), pageClip.right())), 0.0, pw);
    const double cy0 = std::clamp(double(std::min(pageClip.top(), pageClip.bottom())), 0.0, ph);
    const double cx1 = std::clamp(double(std::max(pageClip.left(), pageClip.right())), 0.0, pw);
    const double cy1 = std::clamp(double(std::max(pageClip.top(), pageClip.bottom())), 0.0, ph);
    const double cw = cx1 - cx0;
    const double ch = cy1 - cy0;
    if (cw <= 1e-3 || ch <= 1e-3) {
        enqueueRenderClipBgra(
            priority, std::move(label), std::move(pdfPath), pageIndex,
            scale, pageClip, maxDim, proofCmyk, std::move(isCancelled), std::move(onDone));
        return;
    }

    const int clampedMax = std::clamp(maxDim, 64, 4096);
    double effScale = double(scale);
    effScale = std::min(effScale, double(clampedMax) / std::max(cw, ch));
    effScale = std::min(effScale, std::sqrt(16000000.0 / (cw * ch)));
    effScale = std::max(effScale, 1.0 / std::max(cw, ch));

    const int ix0 = std::max(0, static_cast<int>(std::floor(cx0 * effScale)));
    const int iy0 = std::max(0, static_cast<int>(std::floor(cy0 * effScale)));
    const int maxPxW = std::max(1, static_cast<int>(std::ceil(pw * effScale)));
    const int maxPxH = std::max(1, static_cast<int>(std::ceil(ph * effScale)));
    int ix1 = std::min(maxPxW, std::max(ix0 + 1, static_cast<int>(std::ceil(cx1 * effScale))));
    int iy1 = std::min(maxPxH, std::max(iy0 + 1, static_cast<int>(std::ceil(cy1 * effScale))));
    if (ix1 - ix0 > clampedMax) ix1 = ix0 + clampedMax;
    if (iy1 - iy0 > clampedMax) iy1 = iy0 + clampedMax;
    const int fullW = ix1 - ix0;
    const int fullH = iy1 - iy0;

    if (fullH < 400 || static_cast<qint64>(fullW) * fullH < 200000) {
        enqueueRenderClipBgra(
            priority, std::move(label), std::move(pdfPath), pageIndex,
            scale, pageClip, maxDim, proofCmyk, std::move(isCancelled), std::move(onDone));
        return;
    }

    const QRectF actualRect(
        QPointF(double(ix0) / effScale, double(iy0) / effScale),
        QPointF(std::min(pw, double(ix1) / effScale), std::min(ph, double(iy1) / effScale)));

    const int bands = workerCount_;
    struct ClipBandState {
        std::mutex mu;
        QImage canvas;
        QRectF actualRect;
        int remaining = 0;
        bool failed = false;
        std::function<bool()> isCancelled;
        std::function<void(PdfClipRender)> onDone;
    };
    auto state = std::make_shared<ClipBandState>();
    state->canvas = QImage(fullW, fullH, QImage::Format_ARGB32_Premultiplied);
    if (state->canvas.isNull()) {
        enqueueRenderClipBgra(
            priority, std::move(label), std::move(pdfPath), pageIndex,
            scale, pageClip, maxDim, proofCmyk, std::move(isCancelled), std::move(onDone));
        return;
    }
    state->canvas.fill(Qt::white);
    state->actualRect = actualRect;
    state->remaining = bands;
    state->isCancelled = std::move(isCancelled);
    state->onDone = std::move(onDone);

    for (int b = 0; b < bands; ++b) {
        const int by0 = iy0 + (fullH * b) / bands;
        const int by1 = iy0 + (fullH * (b + 1)) / bands;
        const double bcy0 = (b == 0) ? cy0 : (double(by0) + 0.25) / effScale;
        const double bcy1 = (b == bands - 1) ? cy1 : (double(by1) - 0.25) / effScale;
        const QRectF bandClip(QPointF(cx0, bcy0), QPointF(cx1, bcy1));
        auto combinedCancelled = [state]() {
            return state->isCancelled && state->isCancelled();
        };
        enqueueRenderClipBgra(
            priority,
            label,
            pdfPath,
            pageIndex,
            static_cast<float>(effScale),
            bandClip,
            clampedMax,
            proofCmyk,
            std::move(combinedCancelled),
            [state, by0, iy0, effScale, fullW, fullH](PdfClipRender part) {
                PdfClipRender out;
                std::function<void(PdfClipRender)> callback;
                bool emitResult = false;
                bool failed = false;
                {
                    std::lock_guard<std::mutex> lock(state->mu);
                    if (part.image.isNull()) {
                        state->failed = true;
                    } else {
                        const QImage src = (part.image.format() == QImage::Format_ARGB32_Premultiplied)
                                               ? part.image
                                               : part.image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
                        const int dstY = (part.actualPageRect.isValid() && !part.actualPageRect.isEmpty())
                                             ? std::clamp(qRound(part.actualPageRect.top() * effScale) - iy0, 0, fullH)
                                             : (by0 - iy0);
                        const int copyW = std::min(fullW, src.width());
                        const int copyH = std::min(fullH - dstY, src.height());
                        const size_t copyBytes = static_cast<size_t>(std::max(0, copyW)) * 4u;
                        for (int row = 0; row < copyH; ++row) {
                            std::memcpy(
                                state->canvas.scanLine(dstY + row),
                                src.constScanLine(row),
                                copyBytes);
                        }
                    }
                    if (--state->remaining == 0) {
                        failed = state->failed;
                        if (!failed) {
                            out.image = std::move(state->canvas);
                            out.actualPageRect = state->actualRect;
                        }
                        callback = std::move(state->onDone);
                        emitResult = true;
                    }
                }
                if (emitResult && callback && !(state->isCancelled && state->isCancelled())) {
                    callback(std::move(out));
                }
            });
    }
}

void RasterWorkerPool::enqueueRenderHomePreview(
    int priority,
    QString label,
    QString pdfPath,
    float scale,
    int maxDim,
    std::function<bool()> isCancelled,
    std::function<void(QImage)> onDone) {
    Job job;
    job.priority = priority;
    job.kind = 3;
    job.label = std::move(label);
    job.pdfPath = std::move(pdfPath);
    job.pageIndex = 0;
    job.scale = scale;
    job.maxDim = maxDim;
    job.proofCmyk = false;
    job.isCancelled = std::move(isCancelled);
    job.onBgraDone = std::move(onDone);
    enqueue(std::move(job));
}

void RasterWorkerPool::enqueue(Job job) {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (stopping_) return;
        ensureStarted();
        job.seq = nextSeq_++;
        const int activeLimit = workerCount_;
        int preferred = -1;
        if (activeLimit > 0 && static_cast<int>(workerBusy_.size()) >= activeLimit) {
            std::vector<bool> reserved(static_cast<size_t>(activeLimit), false);
            for (const Job& queued : queue_) {
                if (queued.preferredWorker >= 0 && queued.preferredWorker < activeLimit) {
                    reserved[static_cast<size_t>(queued.preferredWorker)] = true;
                }
            }
            for (int off = 0; off < activeLimit; ++off) {
                const int cand = (nextWorkerTurn_ + off) % activeLimit;
                if (!workerBusy_[static_cast<size_t>(cand)] && !reserved[static_cast<size_t>(cand)]) {
                    preferred = cand;
                    nextWorkerTurn_ = (cand + 1) % activeLimit;
                    break;
                }
            }
        }
        job.preferredWorker = preferred;
        auto pos = queue_.end();
        for (auto it = queue_.begin(); it != queue_.end(); ++it) {
            if (job.priority < it->priority) {
                pos = it;
                break;
            }
        }
        queue_.insert(pos, std::move(job));
    }
    cv_.notify_all();
}

void RasterWorkerPool::shutdown() {
    std::vector<WorkerHandle> toClose;
    std::vector<std::thread> toJoin;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (stopping_ && threads_.empty()) return;
        stopping_ = true;
        queue_.clear();
        for (void* p : activeProcs_) {
            if (p) {
                TerminateProcess(static_cast<HANDLE>(p), 0);
            }
        }
        toJoin.swap(threads_);
    }
    cv_.notify_all();
    for (auto& t : toJoin) {
        if (t.joinable()) t.join();
    }
    {
        std::lock_guard<std::mutex> guard(mutex_);
        toClose.swap(handles_);
        activeProcs_.clear();
    }
    for (auto& h : toClose) {
        stopProcess(h, false, -1);
    }
}

bool RasterWorkerPool::startProcess(WorkerHandle& h, int workerIdx) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE childInRead = nullptr;
    HANDLE parentInWrite = nullptr;
    HANDLE parentOutRead = nullptr;
    HANDLE childOutWrite = nullptr;
    if (!CreatePipe(&childInRead, &parentInWrite, &sa, 0)) {
        return false;
    }
    if (!CreatePipe(&parentOutRead, &childOutWrite, &sa, 0)) {
        CloseHandle(childInRead);
        CloseHandle(parentInWrite);
        return false;
    }
    SetHandleInformation(parentInWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parentOutRead, HANDLE_FLAG_INHERIT, 0);

    std::wstring exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    std::wstring cmdLine = L"\"" + exe + L"\" --raster-worker";

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = childInRead;
    si.StartupInfo.hStdOutput = childOutWrite;
    si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;

    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<unsigned char> attrBuf(attrSize);
    auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    bool hasAttrList = false;
    if (attrSize > 0 && InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
        HANDLE inheritList[2] = {childInRead, childOutWrite};
        if (UpdateProcThreadAttribute(
                attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                inheritList, sizeof(inheritList), nullptr, nullptr)) {
            si.lpAttributeList = attrList;
            hasAttrList = true;
        }
    }

    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_NO_WINDOW | (hasAttrList ? EXTENDED_STARTUPINFO_PRESENT : 0);
    const BOOL ok = CreateProcessW(
        exe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        flags,
        nullptr,
        nullptr,
        &si.StartupInfo,
        &pi);

    if (attrList && attrSize > 0) {
        DeleteProcThreadAttributeList(attrList);
    }
    CloseHandle(childInRead);
    CloseHandle(childOutWrite);

    if (!ok) {
        CloseHandle(parentInWrite);
        CloseHandle(parentOutRead);
        return false;
    }

    CloseHandle(pi.hThread);
    bool isStopping = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            isStopping = true;
        } else if (workerIdx >= 0 && static_cast<size_t>(workerIdx) < activeProcs_.size()) {
            activeProcs_[static_cast<size_t>(workerIdx)] = pi.hProcess;
        }
    }
    if (isStopping) {
        CloseHandle(parentInWrite);
        CloseHandle(parentOutRead);
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hProcess);
        return false;
    }
    h.process = pi.hProcess;
    if (powerSaver_.load(std::memory_order_relaxed)) {
        spdf_power::apply_process_eco_qos(static_cast<HANDLE>(h.process), true);
    }
    h.stdinWrite = parentInWrite;
    h.stdoutRead = parentOutRead;
    return true;
}

void RasterWorkerPool::stopProcess(WorkerHandle& h, bool waitGraceful, int workerIdx) {
    if (workerIdx >= 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (static_cast<size_t>(workerIdx) < activeProcs_.size() &&
            activeProcs_[static_cast<size_t>(workerIdx)] == h.process) {
            activeProcs_[static_cast<size_t>(workerIdx)] = nullptr;
        }
    }
    if (h.stdinWrite) {
        CloseHandle(static_cast<HANDLE>(h.stdinWrite));
        h.stdinWrite = nullptr;
    }
    if (h.stdoutRead) {
        CloseHandle(static_cast<HANDLE>(h.stdoutRead));
        h.stdoutRead = nullptr;
    }
    if (h.process) {
        HANDLE proc = static_cast<HANDLE>(h.process);
        if (!waitGraceful || WaitForSingleObject(proc, 1000) != WAIT_OBJECT_0) {
            TerminateProcess(proc, 0);
            WaitForSingleObject(proc, 500);
        }
        CloseHandle(proc);
        h.process = nullptr;
    }
}

bool RasterWorkerPool::executeJobOnProcess(
    WorkerHandle& h, const Job& job, int workerIdx,
    QImage& outImage, QRectF& outActualClip,
    qint64& outWallUs, qint64& outCpuUs, bool& outOk) {
    outOk = false;
    outWallUs = 0;
    outCpuUs = 0;

    if (!h.process || !h.stdinWrite || !h.stdoutRead) {
        if (!startProcess(h, workerIdx)) return false;
    }

    const QByteArray pathUtf8 = QDir::toNativeSeparators(job.pdfPath).toUtf8();
    if (pathUtf8.isEmpty() || static_cast<size_t>(pathUtf8.size()) > kMaxPathBytes) {
        return true; // Invalid request; do not respawn.
    }

    RequestHeader req{};
    req.magic = kLrwMagic;
    req.kind = job.kind;
    req.pageIndex = job.pageIndex;
    req.maxDim = job.maxDim;
    req.scale = job.scale;
    req.proofCmyk = job.proofCmyk ? 1u : 0u;
    req.clipL = static_cast<float>(job.pageClip.left());
    req.clipT = static_cast<float>(job.pageClip.top());
    req.clipR = static_cast<float>(job.pageClip.right());
    req.clipB = static_cast<float>(job.pageClip.bottom());
    const QByteArray pwUtf8 = PdfBridge::instance().passwordFor(job.pdfPath).toUtf8();
    const QByteArray layoutUtf8 = PdfBridge::instance().epubLayoutJsonFor(job.pdfPath);
    req.pathBytes = static_cast<quint32>(pathUtf8.size());
    req.passwordBytes = static_cast<quint32>(std::min<qsizetype>(pwUtf8.size(), 4096));
    req.layoutBytes = static_cast<quint32>(layoutUtf8.size() <= 65536 ? layoutUtf8.size() : 0);

    HANDLE wPipe = static_cast<HANDLE>(h.stdinWrite);
    HANDLE rPipe = static_cast<HANDLE>(h.stdoutRead);
    if (!writeExact(wPipe, &req, sizeof(req)) ||
        !writeExact(wPipe, pathUtf8.constData(), req.pathBytes) ||
        (req.passwordBytes > 0 && !writeExact(wPipe, pwUtf8.constData(), req.passwordBytes)) ||
        (req.layoutBytes > 0 && !writeExact(wPipe, layoutUtf8.constData(), req.layoutBytes))) {
        return false;
    }

    ResponseHeader resp{};
    if (!readExact(rPipe, &resp, sizeof(resp)) || resp.magic != kLrwMagic) {
        return false;
    }
    outWallUs = resp.wallUs;
    outCpuUs = resp.cpuUs;
    if (!resp.ok || resp.pixelBytes == 0 || resp.pixelBytes > kMaxPixelBytes ||
        resp.width <= 0 || resp.height <= 0) {
        return true;
    }

    QByteArray raw(static_cast<qsizetype>(resp.pixelBytes), Qt::Uninitialized);
    if (!readExact(rPipe, raw.data(), resp.pixelBytes)) {
        return false;
    }
    outImage = copyContiguousBgra(raw, resp.width, resp.height);
    if (job.kind == 1) {
        outActualClip = QRectF(QPointF(resp.actualL, resp.actualT),
                               QPointF(resp.actualR, resp.actualB));
    }
    outOk = !outImage.isNull();
    return true;
}

void RasterWorkerPool::workerLoop(int workerIdx) {
    const QString moduleName = QStringLiteral("CPU Worker #%1").arg(workerIdx);
    struct BusyGuard {
        RasterWorkerPool* self;
        int idx;
        ~BusyGuard() {
            {
                std::lock_guard<std::mutex> lock(self->mutex_);
                if (idx >= 0 && static_cast<size_t>(idx) < self->workerBusy_.size()) {
                    self->workerBusy_[static_cast<size_t>(idx)] = false;
                }
            }
            self->cv_.notify_all();
        }
    };
    while (true) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this, workerIdx]() {
                if (stopping_) return true;
                if (queue_.empty()) return false;
                return pickJobIndexLocked(workerIdx) >= 0;
            });
            if (stopping_) break;
            const int pick = pickJobIndexLocked(workerIdx);
            if (pick < 0) continue;
            job = std::move(queue_[static_cast<size_t>(pick)]);
            queue_.erase(queue_.begin() + pick);
            if (workerIdx >= 0 && static_cast<size_t>(workerIdx) < workerBusy_.size()) {
                workerBusy_[static_cast<size_t>(workerIdx)] = true;
            }
        }
        BusyGuard busyGuard{this, workerIdx};
        if (job.isCancelled && job.isCancelled()) {
            continue;
        }

        const qint64 hostStartUs = NativeProfile::now();
        QImage image;
        QRectF actualClip;
        qint64 workerWallUs = 0;
        qint64 workerCpuUs = 0;
        bool renderOk = false;
        bool ipcOk = false;

        WorkerHandle localHandle;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) break;
            if (static_cast<size_t>(workerIdx) < handles_.size()) {
                localHandle = handles_[static_cast<size_t>(workerIdx)];
                handles_[static_cast<size_t>(workerIdx)] = {};
            }
        }

        for (int attempt = 0; attempt < 2 && !ipcOk; ++attempt) {
            bool isStopping = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                isStopping = stopping_;
            }
            if (isStopping) break;
            ipcOk = executeJobOnProcess(
                localHandle, job, workerIdx, image, actualClip, workerWallUs, workerCpuUs, renderOk);
            if (!ipcOk) {
                stopProcess(localHandle, false, workerIdx);
            }
        }

        bool shouldStopLocal = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                shouldStopLocal = true;
            } else if (static_cast<size_t>(workerIdx) < handles_.size()) {
                handles_[static_cast<size_t>(workerIdx)] = localHandle;
            } else {
                shouldStopLocal = true;
            }
        }
        if (shouldStopLocal) {
            stopProcess(localHandle, false, workerIdx);
            break;
        }

        if (!ipcOk) {
            const qint64 fbStart = NativeProfile::now();
            const qint64 fbCpu = NativeProfile::cpu();
            PdfBridge::instance().setThreadProof(job.proofCmyk);
            if (job.kind == 1) {
                PdfClipRender r = PdfBridge::instance().renderClipBgra(
                    job.pdfPath, job.pageIndex, job.scale, job.pageClip, job.maxDim);
                image = std::move(r.image);
                actualClip = r.actualPageRect;
            } else if (job.kind == 3) {
                if (job.pdfPath.endsWith(QLatin1String(".epub"), Qt::CaseInsensitive)) {
                    image = PdfBridge::instance().extractEmbeddedPreview(job.pdfPath, job.maxDim);
                    if (image.isNull()) {
                        image = PdfBridge::instance().renderBgra(
                            job.pdfPath, 0, job.scale, job.maxDim);
                    }
                } else if (job.pdfPath.endsWith(QLatin1String(".hwp"), Qt::CaseInsensitive) ||
                           job.pdfPath.endsWith(QLatin1String(".hwpx"), Qt::CaseInsensitive)) {
                    image = PdfBridge::instance().extractEmbeddedPreview(job.pdfPath, job.maxDim);
                } else {
                    image = PdfBridge::instance().renderBgra(
                        job.pdfPath, job.pageIndex, job.scale, job.maxDim);
                }
            } else {
                image = PdfBridge::instance().renderBgra(
                    job.pdfPath, job.pageIndex, job.scale, job.maxDim);
            }
            PdfBridge::instance().setThreadProof(false);
            workerWallUs = NativeProfile::now() - fbStart;
            workerCpuUs = NativeProfile::cpu() - fbCpu;
            renderOk = !image.isNull();
        }

        const qint64 hostElapsedUs = std::max<qint64>(1, NativeProfile::now() - hostStartUs);
        NativeProfile::recordWorker(
            moduleName,
            job.label,
            hostStartUs,
            workerWallUs > 0 ? workerWallUs : hostElapsedUs,
            workerCpuUs);

        if (job.isCancelled && job.isCancelled()) {
            continue;
        }
        if (job.kind == 1) {
            if (job.onClipDone) {
                PdfClipRender out;
                if (renderOk) {
                    out.image = std::move(image);
                    out.actualPageRect = actualClip;
                }
                job.onClipDone(std::move(out));
            }
        } else if (job.onBgraDone) {
            job.onBgraDone(renderOk ? std::move(image) : QImage());
        }
    }
}
