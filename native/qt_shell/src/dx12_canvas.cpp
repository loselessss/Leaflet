#include "native_profile.h"
#include "i18n.h"
#include "dx12_canvas.h"
#include "fluent_icons.h"
#include "power_mode.h"
#include "raster_pool.h"
#include "settings_store.h"

#include "scene_service.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QHideEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QResizeEvent>
#include <QScreen>
#include <QThreadPool>
#include <QToolTip>
#include <QWheelEvent>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
#include <windows.h>

namespace {

constexpr double kPageGap = 16.0;
constexpr double kCanvasMargin = 20.0;
constexpr double kMinZoom = 0.25;
constexpr double kMaxZoom = 32.0;

std::atomic<int> gNextCanvasGeneration{1};

int nextCanvasGeneration() {
    return gNextCanvasGeneration.fetch_add(1, std::memory_order_relaxed);
}

QString utf16ZString(const wchar_t* buf, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && buf[len] != L'\0') {
        ++len;
    }
    return QString::fromWCharArray(buf, static_cast<int>(len));
}

} // namespace

Dx12Canvas::Dx12Canvas(SceneService* service, QWidget* parent)
    : QWidget(parent)
    , service_(service)
    , generation_(nextCanvasGeneration())
    , genToken_(std::make_shared<std::atomic<int>>(generation_)) {
    setAttribute(Qt::WA_NativeWindow, true);
    setAttribute(Qt::WA_PaintOnScreen, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setCursor(Qt::IBeamCursor);

    powerSaver_ = spdf_power::is_battery_saver_active();
    settleTimer_.setSingleShot(true);
    settleTimer_.setInterval(settleIntervalMs());
    connect(&settleTimer_, &QTimer::timeout, this, &Dx12Canvas::onSettleTimeout);

    if (service_) {
        connect(service_, &SceneService::sceneReady, this, &Dx12Canvas::onSceneReady);
        connect(service_, &SceneService::sceneFailed, this, &Dx12Canvas::onSceneFailed);
    }
}

Dx12Canvas::~Dx12Canvas() {
    if (service_) {
        service_->cancelGeneration(generation_);
    }
    generation_ = nextCanvasGeneration();
    if (genToken_) {
        genToken_->store(generation_, std::memory_order_relaxed);
    }
    releaseDocumentResources();
    releaseSurface();
}

void Dx12Canvas::setDocument(const QString& path, const PdfInfo& info) {
    NativeProfile::Scope sample("Dx12Canvas::setDocument");
    if (service_) {
        service_->cancelGeneration(generation_);
    }
    generation_ = nextCanvasGeneration();
    if (genToken_) {
        genToken_->store(generation_, std::memory_order_relaxed);
    }
    releaseDocumentResources();
    pdfPath_ = path;
    isEpub_ = path.endsWith(QStringLiteral(".epub"), Qt::CaseInsensitive);
    pageSizes_ = info.pageSizes;
    documentCmyk_ = info.isCmyk;
    const auto mode = SettingsStore().displayColor();
    isCmyk_ = mode=="cmyk" || (mode=="auto" && documentCmyk_);
    viewRotation_ = 0;
    currentPage_ = 0;
    scrollX_ = 0.0;
    scrollY_ = 0.0;
    firstFrameEmitted_ = false;
    sharpRequested_ = false;
    searchHits_.clear();
    activeSearchIndex_ = -1;
    pageLinksCache_.clear();
    pendingLinkPages_.clear();
    ++linkLoadGen_;
    hoveredLinkPage_ = -1;
    hoveredLinkRect_ = QRectF();
    hoveredObjectId_.clear();
    hoveredObjHandle_ = 0;
    redactDragging_ = false;
    redactDragPage_ = -1;
    invalidatePageAnnotsCache();
    activeAnnotPage_ = -1;
    activeAnnotRect_ = QRectF();
    selectedAnnotValid_ = false;
    selectedAnnot_ = PdfAnnot{};
    emit annotSelectionChanged(false, PdfAnnot{});
    notePlacementMode_ = false;
    formWidgetsByPage_.clear();
    formEditable_ = false;
    hoveredWidgetPage_ = -1;
    hoveredWidgetXref_ = -1;
    pressedWidgetValid_ = false;
    clearStampPreview();
    clearSelection();
    if (isVisible() && width() > 200) {
        pendingInitialFitWidth_ = false;
        fitWidth();
    } else {
        pendingInitialFitWidth_ = true;
        zoom_ = 1.0;
        clampScroll();
        emit zoomChanged(zoom_);
        emitScrollMetrics();
    }
    update();
}

void Dx12Canvas::clearDocument() {
    if (service_) {
        service_->cancelGeneration(generation_);
    }
    generation_ = nextCanvasGeneration();
    if (genToken_) {
        genToken_->store(generation_, std::memory_order_relaxed);
    }
    releaseDocumentResources();
    pendingInitialFitWidth_ = false;
    pdfPath_.clear();
    isEpub_ = false;
    epubNativeThemeActive_ = false;
    pageSizes_.clear();
    isCmyk_ = false;
    currentPage_ = 0;
    scrollX_ = 0.0;
    scrollY_ = 0.0;
    firstFrameEmitted_ = false;
    searchHits_.clear();
    activeSearchIndex_ = -1;
    pageLinksCache_.clear();
    pendingLinkPages_.clear();
    ++linkLoadGen_;
    hoveredLinkPage_ = -1;
    hoveredLinkRect_ = QRectF();
    hoveredObjectId_.clear();
    hoveredObjHandle_ = 0;
    redactDragging_ = false;
    redactDragPage_ = -1;
    invalidatePageAnnotsCache();
    activeAnnotPage_ = -1;
    activeAnnotRect_ = QRectF();
    selectedAnnotValid_ = false;
    selectedAnnot_ = PdfAnnot{};
    emit annotSelectionChanged(false, PdfAnnot{});
    notePlacementMode_ = false;
    formWidgetsByPage_.clear();
    formEditable_ = false;
    hoveredWidgetPage_ = -1;
    hoveredWidgetXref_ = -1;
    pressedWidgetValid_ = false;
    clearStampPreview();
    clearSelection();
    emitScrollMetrics();
    update();
}

void Dx12Canvas::releaseSurfaceResources() {
    const auto& api = loadD2dApi();
    if (api.isLoaded()) {
        if (surface_ && api.cancel_sharp) {
            api.cancel_sharp(surface_);
        }
        if (surface_ && overviewPage_ >= 0 && api.retain_scene_overview) {
            api.retain_scene_overview(surface_, nullptr);
        }
        for (const SceneEntry& e : sceneCache_) {
            if (e.scene && api.destroy_scene) {
                api.destroy_scene(e.scene);
            }
        }
        for (const SceneEntry& e : baseSceneCache_) {
            if (e.scene && api.destroy_scene) {
                api.destroy_scene(e.scene);
            }
        }
        for (const BitmapEntry& b : bitmapCache_) {
            if (b.bitmap && api.destroy_bitmap) {
                api.destroy_bitmap(b.bitmap);
            }
        }
        for (const CpuSharpEntry& s : cpuSharpCache_) {
            if (s.bitmap && api.destroy_bitmap) {
                api.destroy_bitmap(s.bitmap);
            }
        }
        for (const NightMaskEntry& n : nightMaskCache_) {
            if (n.bitmap && api.destroy_bitmap) {
                api.destroy_bitmap(n.bitmap);
            }
        }
        if (stampPreviewBmp_ && api.destroy_bitmap) {
            api.destroy_bitmap(stampPreviewBmp_);
        }
        if (annotPreviewBmp_ && api.destroy_bitmap) {
            api.destroy_bitmap(annotPreviewBmp_);
        }
    }
    stampPreviewBmp_ = nullptr;
    annotPreviewBmp_ = nullptr;
    sceneCache_.clear();
    baseSceneCache_.clear();
    overviewPage_ = -1;
    bitmapCache_.clear();
    cpuSharpCache_.clear();
    nightMaskCache_.clear();
    pendingGpu_.clear();
    pendingCpu_.clear();
    pendingCpuSharp_.clear();
    pendingNight_.clear();
    dirtyPages_.clear();
}

void Dx12Canvas::evictPageResources(int pageIndex) {
    const auto& api = loadD2dApi();
    if (sceneCache_.contains(pageIndex)) {
        SceneEntry removed = sceneCache_.take(pageIndex);
        if (removed.scene && api.isLoaded() && api.destroy_scene) {
            api.destroy_scene(removed.scene);
        }
    }
    if (baseSceneCache_.contains(pageIndex)) {
        SceneEntry removed = baseSceneCache_.take(pageIndex);
        if (removed.scene && api.isLoaded() && api.destroy_scene) {
            api.destroy_scene(removed.scene);
        }
    }
    if (overviewPage_ == pageIndex) {
        if (surface_ && api.isLoaded() && api.retain_scene_overview) {
            api.retain_scene_overview(surface_, nullptr);
        }
        overviewPage_ = -1;
    }
    if (bitmapCache_.contains(pageIndex)) {
        BitmapEntry removed = bitmapCache_.take(pageIndex);
        if (removed.bitmap && api.isLoaded() && api.destroy_bitmap) {
            api.destroy_bitmap(removed.bitmap);
        }
    }
    if (cpuSharpCache_.contains(pageIndex)) {
        CpuSharpEntry removed = cpuSharpCache_.take(pageIndex);
        if (removed.bitmap && api.isLoaded() && api.destroy_bitmap) {
            api.destroy_bitmap(removed.bitmap);
        }
    }
    if (nightMaskCache_.contains(pageIndex)) {
        NightMaskEntry removed = nightMaskCache_.take(pageIndex);
        if (removed.bitmap && api.isLoaded() && api.destroy_bitmap) {
            api.destroy_bitmap(removed.bitmap);
        }
    }
}

void Dx12Canvas::updateDocumentInPlace(const QString& path, const PdfInfo& info, int changedPage) {
    NativeProfile::Scope sample("Dx12Canvas::updateDocumentInPlace");
    const bool epubPath = path.endsWith(QStringLiteral(".epub"), Qt::CaseInsensitive);
    if (!hasDocument() || info.pageSizes.size() != pageSizes_.size() || epubPath != isEpub_) {
        setDocument(path, info);
        return;
    }
    if (service_) {
        service_->cancelGeneration(generation_);
    }
    generation_ = nextCanvasGeneration();
    if (genToken_) {
        genToken_->store(generation_, std::memory_order_relaxed);
    }
    pendingGpu_.clear();
    pendingCpu_.clear();
    pendingCpuSharp_.clear();
    pendingNight_.clear();

    pdfPath_ = path;
    pageSizes_ = info.pageSizes;
    documentCmyk_ = info.isCmyk;
    const auto mode = SettingsStore().displayColor();
    isCmyk_ = mode == "cmyk" || (mode == "auto" && documentCmyk_);
    currentPage_ = std::clamp(currentPage_, 0, std::max(0, static_cast<int>(pageSizes_.size()) - 1));
    clampScroll();

    const bool singlePage = (changedPage >= 0 && changedPage < pageSizes_.size());
    if (singlePage) {
        pageAnnotsCache_.remove(changedPage);
        pendingAnnotPages_.remove(changedPage);
        ++annotLoadGen_;
        if (hoveredAnnotPage_ == changedPage) {
            hoveredAnnotPage_ = -1;
            hoveredAnnotXref_ = -1;
            hoveredAnnotNm_.clear();
            pressedAnnotValid_ = false;
            QToolTip::hideText();
        }
        if (selectedAnnotValid_ && selectedAnnot_.pageIndex == changedPage) {
            bool kept = false;
            if (!selectedAnnot_.nm.isEmpty()) {
                const QVector<PdfAnnot> fresh = PdfBridge::instance().pageAnnots(pdfPath_, changedPage);
                pageAnnotsCache_.insert(changedPage, fresh);
                for (const PdfAnnot& a : fresh) {
                    if (a.nm == selectedAnnot_.nm) {
                        selectedAnnot_ = a;
                        kept = true;
                        emit annotSelectionChanged(true, selectedAnnot_);
                        break;
                    }
                }
            }
            if (!kept) {
                selectedAnnotValid_ = false;
                selectedAnnot_ = PdfAnnot{};
                emit annotSelectionChanged(false, PdfAnnot{});
            }
        }
        pageLinksCache_.remove(changedPage);
        pendingLinkPages_.remove(changedPage);
        ++linkLoadGen_;
        gpuUnsupportedPages_.remove(changedPage);
        gpuFallbackReasons_.remove(changedPage);
    } else {
        invalidatePageAnnotsCache();
        pageLinksCache_.clear();
        pendingLinkPages_.clear();
        ++linkLoadGen_;
        gpuUnsupportedPages_.clear();
        gpuFallbackReasons_.clear();
    }

    QSet<int> visSet;
    for (int vp : visiblePages()) {
        visSet.insert(vp);
    }
    const double baseCpuScale = std::clamp(zoom_ * std::max(1.0, devicePixelRatioF()), 0.5, 2.0);
    auto scheduleRefresh = [&](int pageIdx, bool foreground) {
        dirtyPages_.insert(pageIdx);
        if (!cpuMode_ && !isEpub_ && !gpuUnsupportedPages_.contains(pageIdx)) {
            requestGpuPage(pageIdx, 1.0, foreground, QRectF());
        } else {
            requestCpuPage(pageIdx, baseCpuScale);
        }
    };

    if (singlePage) {
        if (visSet.contains(changedPage)) {
            scheduleRefresh(changedPage, true);
        } else {
            evictPageResources(changedPage);
            dirtyPages_.remove(changedPage);
        }
    } else {
        QSet<int> cached;
        for (auto it = sceneCache_.cbegin(); it != sceneCache_.cend(); ++it) cached.insert(it.key());
        for (auto it = baseSceneCache_.cbegin(); it != baseSceneCache_.cend(); ++it) cached.insert(it.key());
        for (auto it = bitmapCache_.cbegin(); it != bitmapCache_.cend(); ++it) cached.insert(it.key());
        for (auto it = cpuSharpCache_.cbegin(); it != cpuSharpCache_.cend(); ++it) cached.insert(it.key());
        for (auto it = nightMaskCache_.cbegin(); it != nightMaskCache_.cend(); ++it) cached.insert(it.key());
        for (int p : cached) {
            if (!visSet.contains(p)) {
                evictPageResources(p);
                dirtyPages_.remove(p);
            }
        }
        for (int vp : visSet) {
            scheduleRefresh(vp, vp == currentPage_);
        }
    }
    emitScrollMetrics();
}

void Dx12Canvas::releaseDocumentResources() {
    releaseSurfaceResources();
    gpuUnsupportedPages_.clear();
    gpuFallbackReasons_.clear();
}

void Dx12Canvas::ensureSurface() {
    if (!isVisible()) {
        return;
    }
    const auto& api = loadD2dApi();
    if (!api.isLoaded()) {
        return;
    }
    const qreal dpr = std::max(1.0, devicePixelRatioF());
    const quint32 physW = std::max<quint32>(1, static_cast<quint32>(std::lround(width() * dpr)));
    const quint32 physH = std::max<quint32>(1, static_cast<quint32>(std::lround(height() * dpr)));
    const float dpi = static_cast<float>(96.0 * dpr);

    if (!surface_) {
        info_ = {};
        info_.struct_size = sizeof(SpdfD2DInfo);
        const std::int32_t hr = api.create_surface(
            static_cast<std::uintptr_t>(winId()), physW, physH, dpi, &info_, &surface_);
        if (hr < 0 || !surface_) {
            backendLabel_ = trKo("오류");
            emit statusMessage(trKo("GPU 표면 초기화 실패 (HRESULT 0x%1)")
                                   .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0')));
            return;
        }
        surfaceW_ = physW;
        surfaceH_ = physH;
        surfaceDpi_ = dpi;
        nightLutUploaded_ = false;
        if (api.set_luminosity_lut) {
            int lutEdge = 0;
            const QByteArray& lut = PdfBridge::instance().luminosityLut(&lutEdge);
            if (!lut.isEmpty() && lutEdge >= 2) {
                api.set_luminosity_lut(
                    surface_,
                    reinterpret_cast<const unsigned char*>(lut.constData()),
                    static_cast<std::uint32_t>(lut.size()),
                    static_cast<std::uint32_t>(lutEdge));
            }
        }
        adapterName_ = utf16ZString(info_.adapter_name, SPDF_D2D_ADAPTER_NAME_LENGTH);
        const std::uint32_t res = api.gpu_backend_resources ? api.gpu_backend_resources(surface_) : 0u;
        isDx12_ = (res & 1u) != 0u;
        if (cpuMode_) {
            backendLabel_ = QStringLiteral("CPU");
        } else if (isDx12_) {
            backendLabel_ = QStringLiteral("DX12");
        } else {
            backendLabel_ = QStringLiteral("D2D");
        }
        emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);

        if (api.sharp_event) {
            sharpEventHandle_ = api.sharp_event(surface_);
            if (sharpEventHandle_) {
                sharpNotifier_ = new QWinEventNotifier(static_cast<HANDLE>(sharpEventHandle_), this);
                connect(sharpNotifier_, &QWinEventNotifier::activated,
                        this, &Dx12Canvas::onSharpSignaled);
            }
        }
        return;
    }

    if (surfaceW_ != physW || surfaceH_ != physH || std::abs(surfaceDpi_ - dpi) > 0.5f) {
        if (api.resize_surface(surface_, physW, physH, dpi) >= 0) {
            surfaceW_ = physW;
            surfaceH_ = physH;
            surfaceDpi_ = dpi;
            sharpRequested_ = false;
        }
    }
}

void Dx12Canvas::releaseSurface() {
    if (sharpNotifier_) {
        sharpNotifier_->setEnabled(false);
        delete sharpNotifier_;
        sharpNotifier_ = nullptr;
    }
    if (sharpEventHandle_) {
        CloseHandle(static_cast<HANDLE>(sharpEventHandle_));
        sharpEventHandle_ = nullptr;
    }
    const auto& api = loadD2dApi();
    if (surface_ && api.isLoaded() && api.destroy_surface) {
        api.destroy_surface(surface_);
    }
    surface_ = nullptr;
    surfaceW_ = 0;
    surfaceH_ = 0;
    nightLutUploaded_ = false;
}

void Dx12Canvas::evictScenesIfNeeded(int maxKeep) {
    const auto& api = loadD2dApi();
    while (sceneCache_.size() > maxKeep) {
        int oldestPage = -1;
        qint64 oldestTick = std::numeric_limits<qint64>::max();
        for (auto it = sceneCache_.cbegin(); it != sceneCache_.cend(); ++it) {
            if (it.value().lastUsed < oldestTick) {
                oldestTick = it.value().lastUsed;
                oldestPage = it.key();
            }
        }
        if (oldestPage < 0) break;
        SceneEntry removed = sceneCache_.take(oldestPage);
        if (removed.scene && api.isLoaded() && api.destroy_scene) {
            api.destroy_scene(removed.scene);
        }
        if (baseSceneCache_.contains(oldestPage)) {
            SceneEntry baseRemoved = baseSceneCache_.take(oldestPage);
            if (baseRemoved.scene && api.isLoaded() && api.destroy_scene) {
                api.destroy_scene(baseRemoved.scene);
            }
        }
        if (overviewPage_ == oldestPage) {
            if (surface_ && api.isLoaded() && api.retain_scene_overview) {
                api.retain_scene_overview(surface_, nullptr);
            }
            overviewPage_ = -1;
        }
    }
}

void Dx12Canvas::evictBitmapsIfNeeded(int maxKeep) {
    const auto& api = loadD2dApi();
    while (bitmapCache_.size() > maxKeep) {
        int oldestPage = -1;
        qint64 oldestTick = std::numeric_limits<qint64>::max();
        for (auto it = bitmapCache_.cbegin(); it != bitmapCache_.cend(); ++it) {
            if (it.value().lastUsed < oldestTick) {
                oldestTick = it.value().lastUsed;
                oldestPage = it.key();
            }
        }
        if (oldestPage < 0) break;
        BitmapEntry removed = bitmapCache_.take(oldestPage);
        if (removed.bitmap && api.isLoaded() && api.destroy_bitmap) {
            api.destroy_bitmap(removed.bitmap);
        }
    }
}

void Dx12Canvas::evictCpuSharpIfNeeded(int maxKeep) {
    const auto& api = loadD2dApi();
    while (cpuSharpCache_.size() > maxKeep) {
        int oldestPage = -1;
        qint64 oldestTick = std::numeric_limits<qint64>::max();
        for (auto it = cpuSharpCache_.cbegin(); it != cpuSharpCache_.cend(); ++it) {
            if (it.value().lastUsed < oldestTick) {
                oldestTick = it.value().lastUsed;
                oldestPage = it.key();
            }
        }
        if (oldestPage < 0) break;
        CpuSharpEntry removed = cpuSharpCache_.take(oldestPage);
        if (removed.bitmap && api.isLoaded() && api.destroy_bitmap) {
            api.destroy_bitmap(removed.bitmap);
        }
    }
}

void Dx12Canvas::evictNightMasksIfNeeded(int maxKeep) {
    const auto& api = loadD2dApi();
    while (nightMaskCache_.size() > maxKeep) {
        int oldestPage = -1;
        qint64 oldestTick = std::numeric_limits<qint64>::max();
        for (auto it = nightMaskCache_.cbegin(); it != nightMaskCache_.cend(); ++it) {
            if (it.value().lastUsed < oldestTick) {
                oldestTick = it.value().lastUsed;
                oldestPage = it.key();
            }
        }
        if (oldestPage < 0) break;
        NightMaskEntry removed = nightMaskCache_.take(oldestPage);
        if (removed.bitmap && api.isLoaded() && api.destroy_bitmap) {
            api.destroy_bitmap(removed.bitmap);
        }
    }
}

QSizeF Dx12Canvas::displayPageSize(int pageIndex) const {
    if (pageIndex < 0 || pageIndex >= pageSizes_.size()) return QSizeF(1.0, 1.0);
    const QSizeF raw = pageSizes_[pageIndex];
    return (viewRotation_ % 180 != 0) ? QSizeF(raw.height(), raw.width()) : raw;
}

SpdfD2DTransform Dx12Canvas::pageTransform(const PageRect& r) const {
    const float z = static_cast<float>(zoom_);
    switch (viewRotation_) {
    case 90:
        return SpdfD2DTransform{0.0f, z, -z, 0.0f,
                                static_cast<float>(r.left + r.width), static_cast<float>(r.top)};
    case 180:
        return SpdfD2DTransform{-z, 0.0f, 0.0f, -z,
                                static_cast<float>(r.left + r.width), static_cast<float>(r.top + r.height)};
    case 270:
        return SpdfD2DTransform{0.0f, -z, z, 0.0f,
                                static_cast<float>(r.left), static_cast<float>(r.top + r.height)};
    default:
        return SpdfD2DTransform{z, 0.0f, 0.0f, z,
                                static_cast<float>(r.left), static_cast<float>(r.top)};
    }
}

QPointF Dx12Canvas::pageToViewport(const PageRect& r, const QPointF& pagePt) const {
    switch (viewRotation_) {
    case 90:
        return QPointF(r.left + r.width - pagePt.y() * zoom_, r.top + pagePt.x() * zoom_);
    case 180:
        return QPointF(r.left + r.width - pagePt.x() * zoom_, r.top + r.height - pagePt.y() * zoom_);
    case 270:
        return QPointF(r.left + pagePt.y() * zoom_, r.top + r.height - pagePt.x() * zoom_);
    default:
        return QPointF(r.left + pagePt.x() * zoom_, r.top + pagePt.y() * zoom_);
    }
}

QPointF Dx12Canvas::viewportToPage(const PageRect& r, const QPointF& vpPt) const {
    const double z = std::max(0.01, zoom_);
    switch (viewRotation_) {
    case 90:
        return QPointF((vpPt.y() - r.top) / z, (r.left + r.width - vpPt.x()) / z);
    case 180:
        return QPointF((r.left + r.width - vpPt.x()) / z, (r.top + r.height - vpPt.y()) / z);
    case 270:
        return QPointF((r.top + r.height - vpPt.y()) / z, (vpPt.x() - r.left) / z);
    default:
        return QPointF((vpPt.x() - r.left) / z, (vpPt.y() - r.top) / z);
    }
}

QRectF Dx12Canvas::pageRectToViewport(const PageRect& r, const QRectF& pageRect) const {
    const QPointF p1 = pageToViewport(r, pageRect.topLeft());
    const QPointF p2 = pageToViewport(r, pageRect.bottomRight());
    return QRectF(p1, p2).normalized();
}

double Dx12Canvas::totalContentHeight() const {
    if (pageSizes_.isEmpty()) return 0.0;
    const int n = pageSizes_.size();
    if (!continuousScroll_) {
        const int idx = std::clamp(currentPage_, 0, n - 1);
        const int rowStart = twoPageMode_ ? (idx - (idx % 2)) : idx;
        double rowH = displayPageSize(rowStart).height() * zoom_;
        if (twoPageMode_ && rowStart + 1 < n) {
            rowH = std::max(rowH, displayPageSize(rowStart + 1).height() * zoom_);
        }
        return rowH + 2.0 * kCanvasMargin;
    }
    double h = kCanvasMargin;
    if (twoPageMode_) {
        for (int i = 0; i < n; i += 2) {
            double rowH = displayPageSize(i).height() * zoom_;
            if (i + 1 < n) {
                rowH = std::max(rowH, displayPageSize(i + 1).height() * zoom_);
            }
            h += rowH;
            if (i + 2 < n) h += kPageGap;
        }
    } else {
        for (int i = 0; i < n; ++i) {
            h += displayPageSize(i).height() * zoom_;
            if (i + 1 < n) h += kPageGap;
        }
    }
    h += kCanvasMargin;
    return h;
}

double Dx12Canvas::maxContentWidth() const {
    double maxW = 0.0;
    const int n = pageSizes_.size();
    if (n <= 0) return 2.0 * kCanvasMargin;
    if (!continuousScroll_) {
        const int idx = std::clamp(currentPage_, 0, n - 1);
        const int rowStart = twoPageMode_ ? (idx - (idx % 2)) : idx;
        double rowW = displayPageSize(rowStart).width() * zoom_;
        if (twoPageMode_ && rowStart + 1 < n) {
            rowW += kPageGap + displayPageSize(rowStart + 1).width() * zoom_;
        }
        return rowW + 2.0 * kCanvasMargin;
    }
    if (twoPageMode_) {
        for (int i = 0; i < n; i += 2) {
            double rowW = displayPageSize(i).width() * zoom_;
            if (i + 1 < n) {
                rowW += kPageGap + displayPageSize(i + 1).width() * zoom_;
            }
            maxW = std::max(maxW, rowW);
        }
    } else {
        for (int i = 0; i < n; ++i) {
            maxW = std::max(maxW, displayPageSize(i).width() * zoom_);
        }
    }
    return maxW + 2.0 * kCanvasMargin;
}

void Dx12Canvas::clampScroll() {
    const double maxY = std::max(0.0, totalContentHeight() - static_cast<double>(height()));
    const double maxX = std::max(0.0, maxContentWidth() - static_cast<double>(width()));
    scrollY_ = std::clamp(scrollY_, 0.0, maxY);
    scrollX_ = std::clamp(scrollX_, 0.0, maxX);
}

void Dx12Canvas::emitScrollMetrics() {
    const int pageX = std::max(1, width());
    const int pageY = std::max(1, height());
    const int maxX = std::max(0, static_cast<int>(std::ceil(maxContentWidth())) - pageX);
    const int maxY = std::max(0, static_cast<int>(std::ceil(totalContentHeight())) - pageY);
    const int valX = std::clamp(static_cast<int>(std::lround(scrollX_)), 0, maxX);
    const int valY = std::clamp(static_cast<int>(std::lround(scrollY_)), 0, maxY);
    emit scrollMetricsChanged(maxX, valX, pageX, maxY, valY, pageY);
    if (!pageSizes_.isEmpty()) {
        emit viewportFractionChanged(currentPage_, currentPageVisibleFraction());
    }
}

QRectF Dx12Canvas::currentPageVisibleFraction() const {
    if (pageSizes_.isEmpty() || width() <= 0 || height() <= 0) {
        return {};
    }
    const int page = std::clamp(currentPage_, 0, static_cast<int>(pageSizes_.size()) - 1);
    const QVector<PageRect> rects = computeLayout();
    for (const PageRect& r : rects) {
        if (r.index != page) continue;
        const QRectF visVp = QRectF(r.left, r.top, r.width, r.height)
                                 .intersected(QRectF(0.0, 0.0, width(), height()));
        if (visVp.isEmpty()) {
            return {};
        }
        const double pw = std::max(1.0, pageSizes_[page].width());
        const double ph = std::max(1.0, pageSizes_[page].height());
        const QPointF corners[4] = {
            viewportToPage(r, visVp.topLeft()),
            viewportToPage(r, visVp.topRight()),
            viewportToPage(r, visVp.bottomLeft()),
            viewportToPage(r, visVp.bottomRight()),
        };
        double minX = corners[0].x();
        double maxX = corners[0].x();
        double minY = corners[0].y();
        double maxY = corners[0].y();
        for (int i = 1; i < 4; ++i) {
            minX = std::min(minX, corners[i].x());
            maxX = std::max(maxX, corners[i].x());
            minY = std::min(minY, corners[i].y());
            maxY = std::max(maxY, corners[i].y());
        }
        minX = std::clamp(minX / pw, 0.0, 1.0);
        maxX = std::clamp(maxX / pw, 0.0, 1.0);
        minY = std::clamp(minY / ph, 0.0, 1.0);
        maxY = std::clamp(maxY / ph, 0.0, 1.0);
        const double fw = maxX - minX;
        const double fh = maxY - minY;
        if (fw <= 0.0 || fh <= 0.0 || (fw >= 0.995 && fh >= 0.995)) {
            return {};
        }
        return QRectF(minX, minY, fw, fh);
    }
    return {};
}

void Dx12Canvas::centerOnPageFraction(int pageIndex, const QPointF& normCenter) {
    if (pageSizes_.isEmpty()) return;
    const int page = std::clamp(pageIndex, 0, static_cast<int>(pageSizes_.size()) - 1);
    const double fx = std::clamp(normCenter.x(), 0.0, 1.0);
    const double fy = std::clamp(normCenter.y(), 0.0, 1.0);

    const bool pageChangedNow = (currentPage_ != page);
    currentPage_ = page;

    const double prevScrollX = scrollX_;
    const double prevScrollY = scrollY_;
    scrollX_ = 0.0;
    scrollY_ = 0.0;
    const QVector<PageRect> rects = computeLayout();
    scrollX_ = prevScrollX;
    scrollY_ = prevScrollY;
    for (const PageRect& r : rects) {
        if (r.index != page) continue;
        const QSizeF sz = pageSizes_[page];
        const QPointF docPt = pageToViewport(r, QPointF(fx * sz.width(), fy * sz.height()));
        const double viewW = static_cast<double>(width());
        if (maxContentWidth() > viewW) {
            scrollX_ = docPt.x() - viewW * 0.5;
        } else {
            scrollX_ = 0.0;
        }
        scrollY_ = docPt.y() - static_cast<double>(height()) * 0.5;
        break;
    }

    clampScroll();
    sharpRequested_ = false;
    markMotion();
    if (pageChangedNow) {
        emit pageChanged(currentPage_);
    } else {
        emit pageChanged(currentPage_);
    }
    emitScrollMetrics();
    update();
}

QVector<Dx12Canvas::PageRect> Dx12Canvas::computeLayout() const {
    QVector<PageRect> out;
    const int n = pageSizes_.size();
    if (n <= 0) return out;
    const double viewW = static_cast<double>(width());
    const double viewH = static_cast<double>(height());
    if (!continuousScroll_) {
        const int idx = std::clamp(currentPage_, 0, n - 1);
        const int rowStart = twoPageMode_ ? (idx - (idx % 2)) : idx;
        const QSizeF s0 = displayPageSize(rowStart);
        const double w0 = s0.width() * zoom_;
        const double h0 = s0.height() * zoom_;
        if (twoPageMode_ && rowStart + 1 < n) {
            const QSizeF s1 = displayPageSize(rowStart + 1);
            const double w1 = s1.width() * zoom_;
            const double h1 = s1.height() * zoom_;
            const double rowW = w0 + kPageGap + w1;
            const double rowH = std::max(h0, h1);
            const double rowLeft = (rowW + 2.0 * kCanvasMargin <= viewW)
                                       ? (viewW - rowW) * 0.5
                                       : kCanvasMargin - scrollX_;
            const double y = (rowH + 2.0 * kCanvasMargin <= viewH)
                                 ? (viewH - rowH) * 0.5
                                 : kCanvasMargin - scrollY_;
            out.append(PageRect{rowStart, rowLeft, y + (rowH - h0) * 0.5, w0, h0});
            out.append(PageRect{rowStart + 1, rowLeft + w0 + kPageGap, y + (rowH - h1) * 0.5, w1, h1});
        } else {
            const double left = (w0 + 2.0 * kCanvasMargin <= viewW)
                                    ? (viewW - w0) * 0.5
                                    : kCanvasMargin - scrollX_;
            const double y = (h0 + 2.0 * kCanvasMargin <= viewH)
                                 ? (viewH - h0) * 0.5
                                 : kCanvasMargin - scrollY_;
            out.append(PageRect{rowStart, left, y, w0, h0});
        }
        return out;
    }
    out.reserve(n);
    double y = kCanvasMargin - scrollY_;
    if (twoPageMode_) {
        for (int i = 0; i < n; i += 2) {
            const QSizeF s0 = displayPageSize(i);
            const double w0 = s0.width() * zoom_;
            const double h0 = s0.height() * zoom_;
            if (i + 1 < n) {
                const QSizeF s1 = displayPageSize(i + 1);
                const double w1 = s1.width() * zoom_;
                const double h1 = s1.height() * zoom_;
                const double rowW = w0 + kPageGap + w1;
                const double rowH = std::max(h0, h1);
                const double rowLeft = (rowW + 2.0 * kCanvasMargin <= viewW)
                                           ? (viewW - rowW) * 0.5
                                           : kCanvasMargin - scrollX_;
                out.append(PageRect{i, rowLeft, y + (rowH - h0) * 0.5, w0, h0});
                out.append(PageRect{i + 1, rowLeft + w0 + kPageGap, y + (rowH - h1) * 0.5, w1, h1});
                y += rowH + kPageGap;
            } else {
                const double left = (w0 + 2.0 * kCanvasMargin <= viewW)
                                        ? (viewW - w0) * 0.5
                                        : kCanvasMargin - scrollX_;
                out.append(PageRect{i, left, y, w0, h0});
                y += h0 + kPageGap;
            }
        }
    } else {
        for (int i = 0; i < n; ++i) {
            const QSizeF s = displayPageSize(i);
            const double pw = s.width() * zoom_;
            const double ph = s.height() * zoom_;
            const double left = (pw + 2.0 * kCanvasMargin <= viewW)
                                    ? (viewW - pw) * 0.5
                                    : kCanvasMargin - scrollX_;
            out.append(PageRect{i, left, y, pw, ph});
            y += ph + kPageGap;
        }
    }
    return out;
}

QVector<int> Dx12Canvas::visiblePages() const {
    QVector<int> out;
    if (pageSizes_.isEmpty()) return out;
    const QVector<PageRect> rects = computeLayout();
    const double viewH = static_cast<double>(height());
    for (const PageRect& r : rects) {
        if (r.top + r.height >= 0.0 && r.top <= viewH) {
            out.append(r.index);
        }
    }
    return out;
}

int Dx12Canvas::primaryVisiblePage(const QVector<PageRect>& rects) const {
    if (rects.isEmpty()) return 0;
    const double viewW = static_cast<double>(std::max(1, width()));
    const double viewH = static_cast<double>(std::max(1, height()));
    const double midY = viewH * 0.5;
    int best = rects.first().index;
    double bestArea = 0.0;
    double bestDist = std::numeric_limits<double>::max();
    for (const PageRect& r : rects) {
        const double overlapW = std::max(0.0, std::min(r.left + r.width, viewW) - std::max(r.left, 0.0));
        const double overlapH = std::max(0.0, std::min(r.top + r.height, viewH) - std::max(r.top, 0.0));
        const double area = overlapW * overlapH;
        const double center = r.top + r.height * 0.5;
        const double dist = std::abs(center - midY);
        if (area > bestArea + 0.5) {
            bestArea = area;
            bestDist = dist;
            best = r.index;
        } else if (std::abs(area - bestArea) <= 0.5) {
            if (bestArea > 0.5) {
                if (dist + 0.5 < bestDist) {
                    bestDist = dist;
                    best = r.index;
                } else if (std::abs(dist - bestDist) <= 0.5) {
                    if (twoPageMode_ && r.index == currentPage_) {
                        best = r.index;
                    } else if (!(twoPageMode_ && best == currentPage_) && r.index < best) {
                        best = r.index;
                    }
                }
            } else if (dist < bestDist) {
                bestDist = dist;
                best = r.index;
            }
        }
    }
    return best;
}

bool Dx12Canvas::isCurrentPageCpuFallback() const {
    return !cpuMode_ && gpuUnsupportedPages_.contains(currentPage_);
}

QString Dx12Canvas::currentPageFallbackReason() const {
    return gpuFallbackReasons_.value(currentPage_);
}

bool Dx12Canvas::isCurrentPageGpuReady() const {
    return !cpuMode_ && !isEpub_ && !gpuUnsupportedPages_.contains(currentPage_) && sceneCache_.contains(currentPage_);
}

QString Dx12Canvas::activeRenderDeviceLabel() const {
    if (cpuMode_ || isEpub_) {
        return QStringLiteral("CPU");
    }
    if (pageSizes_.isEmpty()) {
        return QStringLiteral("GPU");
    }
    QVector<int> pages = visiblePages();
    if (pages.isEmpty()) {
        pages.append(std::clamp(currentPage_, 0, static_cast<int>(pageSizes_.size()) - 1));
    }
    bool anyCpu = false;
    bool anyGpu = false;
    for (int page : pages) {
        if (gpuUnsupportedPages_.contains(page)) {
            anyCpu = true;
        } else {
            anyGpu = true;
        }
    }
    if (anyCpu && anyGpu) {
        return QStringLiteral("CPU+GPU");
    }
    return anyCpu ? QStringLiteral("CPU") : QStringLiteral("GPU");
}

qint64 Dx12Canvas::videoUsage() const {
    if (!surface_) return -1;
    const auto fn = loadD2dApi().video_memory;
    std::uint64_t budget=0, usage=0;
    return fn && fn(surface_, &budget, &usage)==0 ? qint64(usage) : -1;
}

void Dx12Canvas::clearRenderCache() {
    if (service_) service_->cancelGeneration(generation_);
    generation_ = nextCanvasGeneration();
    if (genToken_) {
        genToken_->store(generation_, std::memory_order_relaxed);
    }
    releaseDocumentResources();
    sharpRequested_ = false;
    update();
}

void Dx12Canvas::setDisplayColor(const QString& mode) {
    const bool ink = mode=="cmyk" || (mode=="auto" && documentCmyk_);
    if (ink == isCmyk_) return;
    isCmyk_ = ink;
    if (service_) service_->cancelGeneration(generation_);
    generation_ = nextCanvasGeneration();
    genToken_->store(generation_, std::memory_order_relaxed);
    releaseDocumentResources();
    sharpRequested_ = false;
    update();
}

bool Dx12Canvas::isGpuHardwareAvailable() const {
    const auto& api = loadD2dApi();
    if (!api.isLoaded() || !api.create_surface) return false;
    if (surface_) {
        return info_.driver != SPDF_D2D_DRIVER_NONE;
    }
    return true;
}

void Dx12Canvas::setMemoryCacheLimitMb(int mb) {
    memoryCacheLimitMb_ = std::max(0, mb);
    const int sceneCap = memoryCacheLimitMb_ > 0 ? std::clamp(memoryCacheLimitMb_ / 32, 2, 64) : 6;
    const int bitmapCap = memoryCacheLimitMb_ > 0 ? std::clamp(memoryCacheLimitMb_ / 32, 2, 64) : 6;
    const int sharpCap = memoryCacheLimitMb_ > 0 ? std::clamp(memoryCacheLimitMb_ / 64, 2, 32) : 4;
    const int maskCap = memoryCacheLimitMb_ > 0 ? std::clamp(memoryCacheLimitMb_ / 32, 2, 64) : 8;
    evictScenesIfNeeded(sceneCap);
    evictBitmapsIfNeeded(bitmapCap);
    evictCpuSharpIfNeeded(sharpCap);
    evictNightMasksIfNeeded(maskCap);
}

void Dx12Canvas::setCpuMode(bool cpu) {
    if (cpuMode_ == cpu) return;
    cpuMode_ = cpu;
    if (surface_) {
        const auto& api = loadD2dApi();
        if (api.isLoaded() && api.cancel_sharp) {
            api.cancel_sharp(surface_);
        }
    }
    sharpRequested_ = false;
    if (cpuMode_) {
        backendLabel_ = QStringLiteral("CPU");
    } else {
        backendLabel_ = isDx12_ ? QStringLiteral("DX12") : QStringLiteral("D2D");
    }
    emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
    update();
}

void Dx12Canvas::setToolMode(ToolMode mode) {
    if (toolMode_ == mode) return;
    toolMode_ = mode;
    if (!panning_ && !spacePressed_) {
        updateDefaultCursor();
    }
    emit toolModeChanged(toolMode_);
}

void Dx12Canvas::setDarkTheme(bool dark) {
    if (darkTheme_ == dark) return;
    darkTheme_ = dark;
    update();
}

void Dx12Canvas::setDocumentNight(bool enabled) {
    if (documentNight_ == enabled) return;
    documentNight_ = enabled;
    update();
}

void Dx12Canvas::setEpubNativeThemeActive(bool active) {
    if (epubNativeThemeActive_ == active) return;
    epubNativeThemeActive_ = active;
    update();
}

void Dx12Canvas::rotateViewCw() {
    if (pageSizes_.isEmpty()) return;
    viewRotation_ = (viewRotation_ + 90) % 360;
    clampScroll();
    sharpRequested_ = false;
    emit viewRotationChanged(viewRotation_);
    emitScrollMetrics();
    emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
    update();
}

void Dx12Canvas::rotateViewCcw() {
    if (pageSizes_.isEmpty()) return;
    viewRotation_ = (viewRotation_ + 270) % 360;
    clampScroll();
    sharpRequested_ = false;
    emit viewRotationChanged(viewRotation_);
    emitScrollMetrics();
    emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
    update();
}

void Dx12Canvas::setTwoPageMode(bool enabled) {
    if (twoPageMode_ == enabled) return;
    twoPageMode_ = enabled;
    if (!pageSizes_.isEmpty()) {
        fitWidth();
    }
    emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
    update();
}

void Dx12Canvas::setContinuousScroll(bool enabled) {
    if (continuousScroll_ == enabled) return;
    continuousScroll_ = enabled;
    if (!pageSizes_.isEmpty()) {
        goToPage(currentPage_);
    } else {
        scrollX_ = 0.0;
        scrollY_ = 0.0;
        emitScrollMetrics();
        update();
    }
}

void Dx12Canvas::setPresentationMode(bool enabled) {
    if (presentationMode_ == enabled) return;
    presentationMode_ = enabled;
    update();
}

void Dx12Canvas::selectAllOnCurrentPage() {
    if (pdfPath_.isEmpty() || currentPage_ < 0 || currentPage_ >= pageSizes_.size()) return;
    const QSizeF sz = pageSizes_[currentPage_];
    const PdfSelection sel = PdfBridge::instance().selectText(
        pdfPath_, currentPage_, QPointF(0.0, 0.0), QPointF(sz.width(), sz.height()));
    selectionPage_ = currentPage_;
    selectionRects_ = sel.rects;
    selectedText_ = sel.text;
    emit selectionChanged(selectedText_);
    update();
}

void Dx12Canvas::setZoom(double z, const QPointF* anchorViewportPos) {
    NativeProfile::Scope sample("Dx12Canvas::setZoom");
    pendingInitialFitWidth_ = false;
    const double clamped = std::clamp(z, kMinZoom, kMaxZoom);
    if (std::abs(clamped - zoom_) < 1e-4) return;

    const QPointF anchor = anchorViewportPos
                               ? *anchorViewportPos
                               : QPointF(width() * 0.5, height() * 0.5);
    const double docX = (scrollX_ + anchor.x()) / zoom_;
    const double docY = (scrollY_ + anchor.y()) / zoom_;

    int anchorPage = -1;
    double anchorFracY = 0.0;
    if (continuousScroll_ && !pageSizes_.isEmpty()) {
        const QVector<PageRect> beforeRects = computeLayout();
        double bestDist = std::numeric_limits<double>::max();
        for (const PageRect& r : beforeRects) {
            double dist = 0.0;
            if (anchor.y() < r.top) dist = r.top - anchor.y();
            else if (anchor.y() > r.top + r.height) dist = anchor.y() - (r.top + r.height);
            if (dist < bestDist) {
                bestDist = dist;
                anchorPage = r.index;
                anchorFracY = (anchor.y() - r.top) / std::max(1.0, r.height);
                if (dist == 0.0) break;
            }
        }
    }

    zoom_ = clamped;
    const double viewW = static_cast<double>(width());
    if (maxContentWidth() <= viewW) {
        scrollX_ = 0.0;
    } else {
        scrollX_ = docX * zoom_ - anchor.x();
    }
    if (anchorPage >= 0 && anchorPage < pageSizes_.size()) {
        double newPageTop = kCanvasMargin;
        if (twoPageMode_) {
            const int targetRow = anchorPage / 2;
            for (int row = 0; row < targetRow; ++row) {
                const int p0 = row * 2;
                double rowH = displayPageSize(p0).height() * zoom_;
                if (p0 + 1 < pageSizes_.size()) {
                    rowH = std::max(rowH, displayPageSize(p0 + 1).height() * zoom_);
                }
                newPageTop += rowH + kPageGap;
            }
        } else {
            for (int i = 0; i < anchorPage; ++i) {
                newPageTop += displayPageSize(i).height() * zoom_ + kPageGap;
            }
        }
        const double newPageH = displayPageSize(anchorPage).height() * zoom_;
        scrollY_ = newPageTop + anchorFracY * newPageH - anchor.y();
    } else {
        scrollY_ = docY * zoom_ - anchor.y();
    }
    clampScroll();
    sharpRequested_ = false;
    markMotion();
    emit zoomChanged(zoom_);
    emitScrollMetrics();
    update();
}

void Dx12Canvas::fitWidth() {
    if (pageSizes_.isEmpty()) return;
    pendingInitialFitWidth_ = false;
    const int idx = std::clamp(currentPage_, 0, static_cast<int>(pageSizes_.size()) - 1);
    double unitWidth = std::max(1.0, displayPageSize(idx).width());
    double availW = std::max(120.0, static_cast<double>(width()) - 2.0 * kCanvasMargin - 16.0);
    if (twoPageMode_) {
        const int rowStart = idx - (idx % 2);
        unitWidth = std::max(1.0, displayPageSize(rowStart).width());
        if (rowStart + 1 < pageSizes_.size()) {
            unitWidth += std::max(1.0, displayPageSize(rowStart + 1).width());
            availW = std::max(120.0, availW - kPageGap);
        }
    }
    const double target = std::clamp(availW / unitWidth, kMinZoom, 4.0);
    zoom_ = target;
    scrollX_ = 0.0;
    clampScroll();
    sharpRequested_ = false;
    emit zoomChanged(zoom_);
    emitScrollMetrics();
    update();
}

void Dx12Canvas::fitPage() {
    if (pageSizes_.isEmpty()) return;
    pendingInitialFitWidth_ = false;
    const int idx = std::clamp(currentPage_, 0, static_cast<int>(pageSizes_.size()) - 1);
    double availW = std::max(120.0, static_cast<double>(width()) - 2.0 * kCanvasMargin);
    const double availH = std::max(120.0, static_cast<double>(height()) - 2.0 * kCanvasMargin);
    double unitWidth = std::max(1.0, displayPageSize(idx).width());
    double unitHeight = std::max(1.0, displayPageSize(idx).height());
    if (twoPageMode_) {
        const int rowStart = idx - (idx % 2);
        unitWidth = std::max(1.0, displayPageSize(rowStart).width());
        unitHeight = std::max(1.0, displayPageSize(rowStart).height());
        if (rowStart + 1 < pageSizes_.size()) {
            unitWidth += std::max(1.0, displayPageSize(rowStart + 1).width());
            unitHeight = std::max(unitHeight, displayPageSize(rowStart + 1).height());
            availW = std::max(120.0, availW - kPageGap);
        }
    }
    const double sx = availW / unitWidth;
    const double sy = availH / unitHeight;
    zoom_ = std::clamp(std::min(sx, sy), kMinZoom, 4.0);
    goToPage(idx);
    emit zoomChanged(zoom_);
}

QString Dx12Canvas::monitorCalibrationKey(const QScreen* scr) {
    if (!scr) return QStringLiteral("default");
    const QString mfr = scr->manufacturer().trimmed();
    const QString model = scr->model().trimmed();
    const QString serial = scr->serialNumber().trimmed();
    if (!model.isEmpty() || !serial.isEmpty()) {
        return QStringLiteral("%1|%2|%3").arg(mfr, model, serial);
    }
    return scr->name().trimmed();
}

Dx12Canvas::DetectedDisplayInfo Dx12Canvas::inspectScreenDisplay(const QScreen* scr) {
    DetectedDisplayInfo info;
    if (!scr) return info;
    info.dpr = std::max(1.0, scr->devicePixelRatio());
    info.physWpx = std::round(scr->size().width() * info.dpr);
    info.physHpx = std::round(scr->size().height() * info.dpr);

    if (info.physWpx > 0.0 && info.physHpx > 0.0) {
        const double major = std::max(info.physWpx, info.physHpx);
        const double minor = std::min(info.physWpx, info.physHpx);
        const double r = major / minor;
        struct RatioPreset { const char* label; double value; };
        static const RatioPreset kPresets[] = {
            {"32:9", 32.0 / 9.0},
            {"21:9", 64.0 / 27.0},
            {"21:9", 21.0 / 9.0},
            {"16:9", 16.0 / 9.0},
            {"16:10", 16.0 / 10.0},
            {"3:2", 3.0 / 2.0},
            {"4:3", 4.0 / 3.0},
        };
        for (const auto& p : kPresets) {
            if (std::fabs(r - p.value) <= 0.035) {
                info.detectedAspect = QString::fromLatin1(p.label);
                break;
            }
        }
        if (info.detectedAspect.isEmpty()) {
            auto gcdFn = [](qint64 a, qint64 b) {
                while (b != 0) {
                    const qint64 t = a % b;
                    a = b;
                    b = t;
                }
                return a > 0 ? a : 1;
            };
            const qint64 iw = static_cast<qint64>(std::llround(info.physWpx));
            const qint64 ih = static_cast<qint64>(std::llround(info.physHpx));
            const qint64 g = gcdFn(iw, ih);
            info.detectedAspect = QStringLiteral("%1:%2").arg(iw / g).arg(ih / g);
        }
    }

    const QSizeF mm = scr->physicalSize();
    const double diagIn = std::hypot(mm.width(), mm.height()) / 25.4;
    info.edidDiagonalInches = diagIn;
    double edidDpi = (scr->physicalDotsPerInchX() + scr->physicalDotsPerInchY()) * 0.5;
    if (mm.width() > 50.0 && mm.height() > 50.0 && diagIn >= 6.0 && diagIn <= 120.0 &&
        (!std::isfinite(edidDpi) || edidDpi < 60.0 || edidDpi > 600.0)) {
        const double wIn = mm.width() / 25.4;
        const double hIn = mm.height() / 25.4;
        if (wIn > 0.1 && hIn > 0.1) {
            edidDpi = ((info.physWpx / wIn) + (info.physHpx / hIn)) * 0.5;
        }
    }
    info.edidDpi = edidDpi;
    info.hasValidEdid = (mm.width() > 50.0 && mm.height() > 50.0 &&
                         diagIn >= 6.0 && diagIn <= 120.0 &&
                         std::isfinite(edidDpi) && edidDpi >= 60.0 && edidDpi <= 600.0);
    return info;
}

double Dx12Canvas::computeEffectivePhysicalDpi(
    const QScreen* scr, const DisplayCalibration* overrideCal) {
    if (!scr) return 96.0;
    const DetectedDisplayInfo info = inspectScreenDisplay(scr);
    if (overrideCal && overrideCal->manual &&
        overrideCal->diagonalInches >= 6.0 && overrideCal->diagonalInches <= 120.0 &&
        info.physWpx > 0.0 && info.physHpx > 0.0) {
        double aw = info.physWpx;
        double ah = info.physHpx;
        const QString ar = overrideCal->aspectRatio.trimmed().toLower();
        if (ar != QLatin1String("auto")) {
            const QStringList parts = ar.split(QLatin1Char(':'));
            if (parts.size() == 2) {
                bool okW = false;
                bool okH = false;
                const double pw = parts[0].toDouble(&okW);
                const double ph = parts[1].toDouble(&okH);
                if (okW && okH && pw > 0.0 && ph > 0.0) {
                    aw = pw;
                    ah = ph;
                }
            }
        }
        // Keep vertical (portrait) monitors calibrated accurately.
        if (info.physWpx < info.physHpx && aw > ah) {
            std::swap(aw, ah);
        }
        const double diagRatio = std::hypot(aw, ah);
        if (diagRatio > 0.0) {
            const double widthIn = overrideCal->diagonalInches * (aw / diagRatio);
            const double heightIn = overrideCal->diagonalInches * (ah / diagRatio);
            const double physDpi = ((info.physWpx / widthIn) + (info.physHpx / heightIn)) * 0.5;
            if (std::isfinite(physDpi) && physDpi > 0.0) {
                return std::clamp(physDpi, 40.0, 800.0);
            }
        }
    }
    if (info.hasValidEdid) {
        return info.edidDpi;
    }
    return scr->logicalDotsPerInch() * info.dpr;
}

void Dx12Canvas::setDisplayCalibrations(const QHash<QString, DisplayCalibration>& map) {
    displayCalibrations_ = map;
}

void Dx12Canvas::setGridVisible(bool visible) {
    if (gridVisible_ == visible) return;
    gridVisible_ = visible;
    update();
}

QRectF Dx12Canvas::activePageViewportRect() const {
    if (pageSizes_.isEmpty()) return {};
    for (const PageRect& r : computeLayout()) {
        if (r.index == currentPage_) {
            return QRectF(r.left, r.top, r.width, r.height);
        }
    }
    return {};
}

void Dx12Canvas::actualSize() {
    pendingInitialFitWidth_ = false;
    QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
    const double dpr = std::max(1.0, devicePixelRatioF());
    const QString key = monitorCalibrationKey(scr);
    const auto it = displayCalibrations_.constFind(key);
    const double physDpi = computeEffectivePhysicalDpi(
        scr, (it != displayCalibrations_.constEnd()) ? &it.value() : nullptr);
    const double trueZoom = std::clamp((physDpi / dpr) / 72.0, 0.5, 4.0);
    setZoom(trueZoom);
}

void Dx12Canvas::goToPage(int pageIndex) {
    NativeProfile::Scope sample("Dx12Canvas::goToPage");
    if (pageSizes_.isEmpty()) return;
    const int idx = std::clamp(pageIndex, 0, static_cast<int>(pageSizes_.size()) - 1);
    if (!continuousScroll_) {
        scrollY_ = 0.0;
        const bool pageChangedNow = (currentPage_ != idx);
        currentPage_ = idx;
        clampScroll();
        if (pageChangedNow) {
            emit pageChanged(currentPage_);
        }
        sharpRequested_ = false;
        markMotion();
        emitScrollMetrics();
        update();
        return;
    }
    double y = kCanvasMargin;
    if (twoPageMode_) {
        const int targetRow = idx / 2;
        for (int row = 0; row < targetRow; ++row) {
            const int p0 = row * 2;
            double rowH = displayPageSize(p0).height() * zoom_;
            if (p0 + 1 < pageSizes_.size()) {
                rowH = std::max(rowH, displayPageSize(p0 + 1).height() * zoom_);
            }
            y += rowH + kPageGap;
        }
    } else {
        for (int i = 0; i < idx; ++i) {
            y += displayPageSize(i).height() * zoom_ + kPageGap;
        }
    }
    scrollY_ = std::max(0.0, y - kCanvasMargin);
    clampScroll();
    if (currentPage_ != idx) {
        currentPage_ = idx;
        emit pageChanged(currentPage_);
    }
    sharpRequested_ = false;
    markMotion();
    emitScrollMetrics();
    update();
}

void Dx12Canvas::setScrollX(double x) {
    const double prev = scrollX_;
    scrollX_ = x;
    clampScroll();
    if (std::abs(scrollX_ - prev) > 0.25) {
        sharpRequested_ = false;
        markMotion();
        if (!pageSizes_.isEmpty()) {
            emit viewportFractionChanged(currentPage_, currentPageVisibleFraction());
        }
        update();
    }
}

void Dx12Canvas::setScrollY(double y) {
    const double prev = scrollY_;
    scrollY_ = y;
    clampScroll();
    if (std::abs(scrollY_ - prev) > 0.25) {
        sharpRequested_ = false;
        markMotion();
        if (!pageSizes_.isEmpty()) {
            emit viewportFractionChanged(currentPage_, currentPageVisibleFraction());
        }
        update();
    }
}

void Dx12Canvas::copySelection() {
    if (!pdfPath_.isEmpty() && !PdfBridge::instance().canCopy(pdfPath_)) {
        emit statusMessage(trKo("이 문서는 텍스트 복사가 제한되어 있습니다."));
        return;
    }
    if (selectedText_.isEmpty()) {
        emit statusMessage(trKo("복사할 텍스트가 선택되지 않았습니다."));
        return;
    }
    if (auto* cb = QApplication::clipboard()) {
        cb->setText(selectedText_);
    }
    emit statusMessage(trKo("선택한 텍스트를 복사했습니다."));
}

void Dx12Canvas::copyReadingOrderSelection() {
    if (pdfPath_.isEmpty() || pageCount() <= 0) {
        emit statusMessage(trKo("열린 문서가 없습니다."));
        return;
    }
    if (!PdfBridge::instance().canCopy(pdfPath_)) {
        emit statusMessage(trKo("이 문서는 텍스트 복사가 제한되어 있습니다."));
        return;
    }
    if (selectionPage_ >= 0 && !selectionRects_.isEmpty()) {
        QPointF pA = selectAnchorPage_;
        QPointF pB = selectEndPage_;
        if (selectionRects_.size() > 1) {
            QRectF selUnion;
            for (const QRectF& sr : selectionRects_) {
                selUnion |= sr;
            }
            pA = selUnion.topLeft();
            pB = selUnion.bottomRight();
        }
        QString ordered = PdfBridge::instance().selectReadingOrderText(
            pdfPath_, selectionPage_, pA, pB);
        if (ordered.trimmed().isEmpty()) {
            ordered = selectedText_;
        }
        if (ordered.isEmpty()) {
            emit statusMessage(trKo("복사할 텍스트가 없거나 복사가 제한되어 있습니다."));
            return;
        }
        if (auto* cb = QApplication::clipboard()) {
            cb->setText(ordered);
        }
        emit statusMessage(trKo("선택한 텍스트를 읽기 순서로 복사했습니다."));
        return;
    }
    const int page = currentPage();
    if (page < 0) return;
    const QString ordered = PdfBridge::instance().selectReadingOrderText(
        pdfPath_, page, QPointF(0.0, 0.0), QPointF(0.0, 0.0));
    if (ordered.trimmed().isEmpty()) {
        emit statusMessage(trKo("현재 페이지에 복사할 텍스트가 없거나 복사가 제한되어 있습니다."));
        return;
    }
    if (auto* cb = QApplication::clipboard()) {
        cb->setText(ordered);
    }
    emit statusMessage(trKo("현재 페이지(%1쪽)를 읽기 순서로 복사했습니다.").arg(page + 1));
}

void Dx12Canvas::updateDefaultCursor() {
    if (notePlacementMode_) {
        setCursor(Qt::CrossCursor);
        return;
    }
    if (editOverlayMode_ == EditOverlayMode::ClickText) {
        setCursor(Qt::IBeamCursor);
    } else if (editOverlayMode_ == EditOverlayMode::AddText ||
               editOverlayMode_ == EditOverlayMode::DragCrop ||
               editOverlayMode_ == EditOverlayMode::DragRedact ||
               editOverlayMode_ == EditOverlayMode::PlaceStamp ||
               editOverlayMode_ == EditOverlayMode::DrawAnnotRect ||
               editOverlayMode_ == EditOverlayMode::DrawAnnotArrow ||
               editOverlayMode_ == EditOverlayMode::DrawAnnotInk) {
        setCursor(Qt::CrossCursor);
    } else if (editOverlayMode_ == EditOverlayMode::ArrangeObjects) {
        setCursor(Qt::ArrowCursor);
    } else {
        setCursor((toolMode_ == ToolMode::HandPan || spacePressed_) ? Qt::OpenHandCursor : Qt::IBeamCursor);
    }
}

void Dx12Canvas::setNotePlacementMode(bool enabled) {
    if (notePlacementMode_ == enabled) return;
    notePlacementMode_ = enabled;
    if (enabled) {
        clearSelectedAnnotation();
        setCursor(Qt::CrossCursor);
        emit statusMessage(trKo("메모를 놓을 위치를 클릭하세요 (Esc로 취소)"));
    } else {
        updateDefaultCursor();
    }
}

void Dx12Canvas::setEditOverlayMode(EditOverlayMode mode) {
    if (editOverlayMode_ == mode && !cropDragging_ && !redactDragging_ && !stampDragging_ && !annotDrawing_) return;
    editOverlayMode_ = mode;
    if (mode != EditOverlayMode::None) {
        notePlacementMode_ = false;
        panning_ = false;
        selecting_ = false;
        clearSelectedAnnotation();
    }
    cropDragging_ = false;
    cropDragPage_ = -1;
    redactDragging_ = false;
    redactDragPage_ = -1;
    stampDragging_ = false;
    stampDragPage_ = -1;
    stampHoverPage_ = -1;
    annotDrawing_ = false;
    annotDrawPage_ = -1;
    annotInkPts_.clear();
    pressedWidgetValid_ = false;
    updateDefaultCursor();
    objDragMode_ = 0;
    hoveredObjectId_.clear();
    hoveredObjHandle_ = 0;
    snapGuides_.clear();
    emit editOverlayModeChanged(mode);
    update();
}

void Dx12Canvas::setFormWidgets(const QVector<PdfFormWidget>& widgets, bool editable) {
    formWidgetsByPage_.clear();
    for (const PdfFormWidget& w : widgets) {
        if (w.rect.isValid() && !w.rect.isEmpty()) {
            formWidgetsByPage_[w.pageIndex].append(w);
        }
    }
    formEditable_ = editable;
    hoveredWidgetPage_ = -1;
    hoveredWidgetXref_ = -1;
    pressedWidgetValid_ = false;
    update();
}

void Dx12Canvas::clearFormWidgets() {
    if (formWidgetsByPage_.isEmpty() && !formEditable_) return;
    formWidgetsByPage_.clear();
    formEditable_ = false;
    hoveredWidgetPage_ = -1;
    hoveredWidgetXref_ = -1;
    pressedWidgetValid_ = false;
    update();
}

void Dx12Canvas::setFormHighlightEnabled(bool enabled) {
    if (formHighlightEnabled_ == enabled) return;
    formHighlightEnabled_ = enabled;
    update();
}

void Dx12Canvas::setStampPreview(const QImage& rgbaImage, double opacity) {
    const auto& api = loadD2dApi();
    if (stampPreviewBmp_ && api.isLoaded() && api.destroy_bitmap) {
        api.destroy_bitmap(stampPreviewBmp_);
    }
    stampPreviewBmp_ = nullptr;
    stampPreviewImg_ = rgbaImage.isNull()
                           ? QImage()
                           : rgbaImage.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    stampPreviewOpacity_ = std::clamp(opacity, 0.05, 1.0);
    stampHoverPage_ = -1;
    stampDragging_ = false;
    stampDragPage_ = -1;
    update();
}

void Dx12Canvas::clearStampPreview() {
    const auto& api = loadD2dApi();
    if (stampPreviewBmp_ && api.isLoaded() && api.destroy_bitmap) {
        api.destroy_bitmap(stampPreviewBmp_);
    }
    stampPreviewBmp_ = nullptr;
    stampPreviewImg_ = QImage();
    stampHoverPage_ = -1;
    stampDragging_ = false;
    stampDragPage_ = -1;
    update();
}

void Dx12Canvas::setEditorObjects(int pageIndex, const QVector<CanvasEditorObject>& objects) {
    editorObjectsPage_ = pageIndex;
    editorObjects_ = objects;
    objDragMode_ = 0;
    hoveredObjectId_.clear();
    hoveredObjHandle_ = 0;
    snapGuides_.clear();
    update();
}

void Dx12Canvas::setSelectedObjectId(const QString& id) {
    if (selectedObjectId_ == id) return;
    selectedObjectId_ = id;
    update();
}

void Dx12Canvas::setObjectSnapping(bool enabled) {
    objectSnapping_ = enabled;
}

void Dx12Canvas::setObjectAspectLocked(bool locked) {
    objectAspectLocked_ = locked;
}

int Dx12Canvas::hitTestObjectHandle(const QRectF& rr, const QPointF& pagePt, double tol) const {
    const QPointF handles[8] = {
        rr.topLeft(),                                // 2 = tl
        rr.topRight(),                               // 3 = tr
        rr.bottomLeft(),                             // 4 = bl
        rr.bottomRight(),                            // 5 = br
        QPointF(rr.center().x(), rr.top()),          // 6 = top
        QPointF(rr.center().x(), rr.bottom()),       // 7 = bottom
        QPointF(rr.left(), rr.center().y()),         // 8 = left
        QPointF(rr.right(), rr.center().y()),        // 9 = right
    };
    for (int i = 0; i < 8; ++i) {
        if ((handles[i] - pagePt).manhattanLength() <= tol) {
            return i + 2;
        }
    }
    return 0;
}

QRect Dx12Canvas::pageRectToGlobalRect(int pageIndex, const QRectF& pageRect) const {
    for (const PageRect& r : computeLayout()) {
        if (r.index != pageIndex) continue;
        const QRectF vr = pageRectToViewport(r, pageRect);
        return QRect(mapToGlobal(vr.topLeft().toPoint()),
                     QSize(std::max(24, static_cast<int>(std::lround(vr.width()))),
                           std::max(20, static_cast<int>(std::lround(vr.height())))));
    }
    return QRect(mapToGlobal(rect().center()), QSize(180, 28));
}

QRect Dx12Canvas::pageRectToCanvasRect(int pageIndex, const QRectF& pageRect) const {
    const QRect g = pageRectToGlobalRect(pageIndex, pageRect);
    return QRect(mapFromGlobal(g.topLeft()), g.size());
}

void Dx12Canvas::setActiveAnnotationHighlight(int pageIndex, const QRectF& pageRect) {
    activeAnnotPage_ = pageIndex;
    activeAnnotRect_ = pageRect;
    update();
}

void Dx12Canvas::clearActiveAnnotationHighlight() {
    if (activeAnnotPage_ < 0) return;
    activeAnnotPage_ = -1;
    activeAnnotRect_ = QRectF();
    update();
}

void Dx12Canvas::selectAnnotation(const PdfAnnot& annot) {
    selectedAnnotValid_ = true;
    selectedAnnot_ = annot;
    emit annotSelectionChanged(true, selectedAnnot_);
    update();
}

void Dx12Canvas::clearSelectedAnnotation() {
    if (!selectedAnnotValid_) return;
    selectedAnnotValid_ = false;
    selectedAnnot_ = PdfAnnot{};
    emit annotSelectionChanged(false, PdfAnnot{});
    update();
}

void Dx12Canvas::setAnnotDrawStyle(const QColor& color, float widthPt, float opacity) {
    if (color.isValid()) {
        annotDrawColor_ = color;
    }
    annotDrawWidth_ = std::clamp(widthPt, 0.5f, 24.0f);
    annotDrawOpacity_ = std::clamp(opacity, 0.05f, 1.0f);
    if (annotDrawing_) {
        update();
    }
}

void Dx12Canvas::clearSelection() {
    if (selectionPage_ == -1 && selectionRects_.isEmpty() && selectedText_.isEmpty()) {
        return;
    }
    selectionPage_ = -1;
    selectionRects_.clear();
    selectedText_.clear();
    emit selectionChanged(QString());
    update();
}

void Dx12Canvas::setSearchHighlights(const QVector<SearchHit>& hits, int activeIndex) {
    searchHits_ = hits;
    activeSearchIndex_ = (activeIndex >= 0 && activeIndex < hits.size()) ? activeIndex : -1;
    if (activeSearchIndex_ >= 0) {
        scrollToSearchHit(activeSearchIndex_);
    } else {
        update();
    }
}

void Dx12Canvas::scrollToSearchHit(int index) {
    if (index < 0 || index >= searchHits_.size() || pageSizes_.isEmpty()) return;
    activeSearchIndex_ = index;
    const SearchHit& hit = searchHits_[index];
    if (hit.pageIndex < 0 || hit.pageIndex >= pageSizes_.size()) return;

    if (currentPage_ != hit.pageIndex) {
        currentPage_ = hit.pageIndex;
        emit pageChanged(currentPage_);
    }

    const double prevScrollY = scrollY_;
    const double prevScrollX = scrollX_;
    scrollY_ = 0.0;
    scrollX_ = 0.0;
    const QVector<PageRect> rects = computeLayout();
    scrollY_ = prevScrollY;
    scrollX_ = prevScrollX;
    for (const PageRect& r : rects) {
        if (r.index != hit.pageIndex) continue;
        const QPointF centerVp = pageToViewport(r, hit.rect.center());
        scrollY_ = std::max(0.0, centerVp.y() - static_cast<double>(height()) * 0.45);
        const double viewW = static_cast<double>(width());
        if (maxContentWidth() > viewW) {
            scrollX_ = std::max(0.0, centerVp.x() - viewW * 0.5);
        }
        break;
    }

    clampScroll();
    sharpRequested_ = false;
    markMotion();
    emitScrollMetrics();
    update();
}

void Dx12Canvas::setPowerSaver(bool enabled) {
    powerSaver_ = enabled;
    settleTimer_.setInterval(settleIntervalMs());
}

void Dx12Canvas::markMotion() {
    inMotion_ = true;
    settleTimer_.start();
}

void Dx12Canvas::onSettleTimeout() {
    NativeProfile::Scope sample("Dx12Canvas::onSettleTimeout");
    if (!isVisible()) return;
    inMotion_ = false;
    sharpRequested_ = false;
    update();
}

void Dx12Canvas::onSharpSignaled() {
    NativeProfile::Scope sample("Dx12Canvas::onSharpSignaled");
    if (!isVisible() || !surface_) return;
    const auto& api = loadD2dApi();
    if (!api.isLoaded()) return;
    const std::int32_t st = api.sharp_status(surface_);
    if (st == 2 || st == 3) {
        update();
    }
}

void Dx12Canvas::requestGpuPage(int pageIndex, double scale, bool foreground, const QRectF& viewport) {
    NativeProfile::Scope sample("Dx12Canvas::requestGpuPage");
    if (!isVisible() || !service_ || pdfPath_.isEmpty() || pageIndex < 0 || pageIndex >= pageSizes_.size()) return;
    if (gpuUnsupportedPages_.contains(pageIndex) || pendingGpu_.contains(pageIndex)) return;
    pendingGpu_.insert(pageIndex);
    service_->requestScene(generation_, pdfPath_, pageIndex, scale, foreground, viewport, isCmyk_);
}

QRectF Dx12Canvas::visiblePageRectFor(const PageRect& r) const {
    if (r.index < 0 || r.index >= pageSizes_.size()) {
        return QRectF();
    }
    const double pw = pageSizes_[r.index].width();
    const double ph = pageSizes_[r.index].height();
    const QRectF visVp = QRectF(r.left, r.top, r.width, r.height)
                             .intersected(QRectF(0.0, 0.0, width(), height()));
    if (visVp.isEmpty()) {
        return QRectF();
    }
    const QPointF corners[4] = {
        viewportToPage(r, visVp.topLeft()),
        viewportToPage(r, visVp.topRight()),
        viewportToPage(r, visVp.bottomLeft()),
        viewportToPage(r, visVp.bottomRight()),
    };
    double minX = corners[0].x();
    double maxX = corners[0].x();
    double minY = corners[0].y();
    double maxY = corners[0].y();
    for (int ci = 1; ci < 4; ++ci) {
        minX = std::min(minX, corners[ci].x());
        maxX = std::max(maxX, corners[ci].x());
        minY = std::min(minY, corners[ci].y());
        maxY = std::max(maxY, corners[ci].y());
    }
    minX = std::clamp(minX, 0.0, pw);
    maxX = std::clamp(maxX, 0.0, pw);
    minY = std::clamp(minY, 0.0, ph);
    maxY = std::clamp(maxY, 0.0, ph);
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY));
}

void Dx12Canvas::requestCpuPage(int pageIndex, double scale) {
    NativeProfile::Scope sample("Dx12Canvas::requestCpuPage");
    if (!isVisible() || pdfPath_.isEmpty() || pageIndex < 0 || pageIndex >= pageSizes_.size()) return;
    if (pendingCpu_.contains(pageIndex)) return;
    pendingCpu_.insert(pageIndex);
    QPointer<Dx12Canvas> target(this);
    auto token = genToken_;
    const int gen = generation_;
    RasterWorkerPool::instance().enqueueRenderBgraBanded(
        0,
        trKo("CPU 래스터 · p.%1").arg(pageIndex + 1),
        pdfPath_,
        pageIndex,
        pageSizes_[pageIndex],
        static_cast<float>(scale),
        2048,
        isCmyk(),
        [token, gen]() { return !token || token->load(std::memory_order_relaxed) != gen; },
        [target, token, gen, pageIndex, scale](QImage image) {
            if (!token || token->load(std::memory_order_relaxed) != gen) return;
            QMetaObject::invokeMethod(
                qApp,
                [target, gen, pageIndex, scale, image = std::move(image)]() {
                    if (target) {
                        target->handleCpuRendered(gen, pageIndex, scale, image);
                    }
                },
                Qt::QueuedConnection);
        });
}

void Dx12Canvas::requestCpuSharp(int pageIndex, double scale, const QRectF& pageClip) {
    if (!isVisible() || pdfPath_.isEmpty() || pageIndex < 0 || pageIndex >= pageSizes_.size()) return;
    if (pendingCpuSharp_.contains(pageIndex) || !pageClip.isValid() || pageClip.isEmpty()) return;
    pendingCpuSharp_.insert(pageIndex);
    QPointer<Dx12Canvas> target(this);
    auto token = genToken_;
    const int gen = generation_;
    RasterWorkerPool::instance().enqueueRenderClipBgraBanded(
        0,
        trKo("선명 확대 · p.%1").arg(pageIndex + 1),
        pdfPath_,
        pageIndex,
        pageSizes_[pageIndex],
        static_cast<float>(scale),
        pageClip,
        4096,
        isCmyk(),
        [token, gen]() { return !token || token->load(std::memory_order_relaxed) != gen; },
        [target, token, gen, pageIndex, scale](PdfClipRender rendered) {
            if (!token || token->load(std::memory_order_relaxed) != gen) return;
            QMetaObject::invokeMethod(
                qApp,
                [target, gen, pageIndex, scale, rendered = std::move(rendered)]() {
                    if (target) {
                        target->handleCpuSharpRendered(gen, pageIndex, scale, rendered.actualPageRect, rendered.image);
                    }
                },
                Qt::QueuedConnection);
        });
}

void Dx12Canvas::requestNightMask(int pageIndex) {
    if (!isVisible() || pdfPath_.isEmpty() || pageIndex < 0 || pageIndex >= pageSizes_.size()) return;
    if (nightMaskCache_.contains(pageIndex) || pendingNight_.contains(pageIndex)) return;
    pendingNight_.insert(pageIndex);
    const auto& api = loadD2dApi();
    if (!api.isLoaded() || !api.document_night_mask) {
        handleNightMaskReady(generation_, pageIndex, true, QImage());
        return;
    }
    QPointer<Dx12Canvas> target(this);
    auto token = genToken_;
    const int gen = generation_;
    RasterWorkerPool::instance().enqueueRenderBgra(
        1,
        trKo("야간 마스크 · p.%1").arg(pageIndex + 1),
        pdfPath_,
        pageIndex,
        0.6f,
        512,
        false,
        [token, gen]() { return !token || token->load(std::memory_order_relaxed) != gen; },
        [target, token, gen, pageIndex](QImage preview) {
            if (!token || token->load(std::memory_order_relaxed) != gen) return;
            bool skipped = true;
            QImage maskImg;
            const auto& d2d = loadD2dApi();
            if (d2d.isLoaded() && d2d.document_night_mask && !preview.isNull()) {
                const QImage src = (preview.format() == QImage::Format_ARGB32)
                                       ? preview
                                       : preview.convertToFormat(QImage::Format_ARGB32);
                const std::uint32_t w = static_cast<std::uint32_t>(src.width());
                const std::uint32_t h = static_cast<std::uint32_t>(src.height());
                std::vector<unsigned char> coverage(static_cast<size_t>(w) * h, 0);
                std::uint32_t flags = 0;
                const std::int32_t hr = d2d.document_night_mask(
                    src.constBits(), w, h, static_cast<std::uint32_t>(src.bytesPerLine()),
                    coverage.data(), &flags);
                if (hr == 0) {
                    QImage out(static_cast<int>(w), static_cast<int>(h), QImage::Format_ARGB32_Premultiplied);
                    if (!out.isNull()) {
                        for (std::uint32_t y = 0; y < h; ++y) {
                            auto* dst = reinterpret_cast<std::uint32_t*>(out.scanLine(static_cast<int>(y)));
                            const unsigned char* covRow = coverage.data() + static_cast<size_t>(y) * w;
                            for (std::uint32_t x = 0; x < w; ++x) {
                                dst[x] = static_cast<std::uint32_t>(covRow[x]) << 24;
                            }
                        }
                        maskImg = std::move(out);
                        skipped = false;
                    }
                }
            }
            if (!token || token->load(std::memory_order_relaxed) != gen) return;
            QMetaObject::invokeMethod(
                qApp,
                [target, gen, pageIndex, skipped, maskImg = std::move(maskImg)]() {
                    if (target) {
                        target->handleNightMaskReady(gen, pageIndex, skipped, maskImg);
                    }
                },
                Qt::QueuedConnection);
        });
}

void Dx12Canvas::handleNightMaskReady(int generation, int pageIndex, bool skipped, const QImage& mask) {
    pendingNight_.remove(pageIndex);
    if (!isVisible() || generation != generation_ || pageIndex < 0 || pageIndex >= pageSizes_.size()) {
        return;
    }
    if (skipped || mask.isNull()) {
        nightMaskCache_.insert(pageIndex, NightMaskEntry{nullptr, true, ++useTick_});
        evictNightMasksIfNeeded(8);
        return;
    }
    ensureSurface();
    const auto& api = loadD2dApi();
    if (!surface_ || !api.isLoaded()) {
        return;
    }
    void* bmp = nullptr;
    NativeProfile::Scope upload("DX12::create_bitmap");
    const std::int32_t hr = api.create_bitmap(
        surface_,
        mask.constBits(),
        static_cast<std::uint32_t>(mask.width()),
        static_cast<std::uint32_t>(mask.height()),
        static_cast<std::uint32_t>(mask.bytesPerLine()),
        &bmp
    );
    if (hr < 0 || !bmp) {
        nightMaskCache_.insert(pageIndex, NightMaskEntry{nullptr, true, ++useTick_});
        return;
    }
    if (nightMaskCache_.contains(pageIndex)) {
        NightMaskEntry old = nightMaskCache_.take(pageIndex);
        if (old.bitmap) api.destroy_bitmap(old.bitmap);
    }
    nightMaskCache_.insert(pageIndex, NightMaskEntry{bmp, false, ++useTick_});
    evictNightMasksIfNeeded(8);
    if (documentNight_) {
        update();
    }
}

void Dx12Canvas::handleCpuRendered(int generation, int pageIndex, double scale, const QImage& image) {
    NativeProfile::Scope sample("Dx12Canvas::handleCpuRendered");
    pendingCpu_.remove(pageIndex);
    if (!isVisible() || generation != generation_ || pageIndex < 0 || pageIndex >= pageSizes_.size() || image.isNull()) {
        return;
    }
    ensureSurface();
    const auto& api = loadD2dApi();
    if (!surface_ || !api.isLoaded()) {
        return;
    }
    const QImage converted = (image.format() == QImage::Format_ARGB32_Premultiplied)
                                 ? image
                                 : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    void* bmp = nullptr;
    NativeProfile::Scope upload("DX12::create_bitmap");
    const std::int32_t hr = api.create_bitmap(
        surface_,
        converted.constBits(),
        static_cast<std::uint32_t>(converted.width()),
        static_cast<std::uint32_t>(converted.height()),
        static_cast<std::uint32_t>(converted.bytesPerLine()),
        &bmp
    );
    if (hr < 0 || !bmp) {
        return;
    }
    if (bitmapCache_.contains(pageIndex)) {
        BitmapEntry old = bitmapCache_.take(pageIndex);
        if (old.bitmap) api.destroy_bitmap(old.bitmap);
    }
    if (dirtyPages_.remove(pageIndex)) {
        if (cpuSharpCache_.contains(pageIndex)) {
            CpuSharpEntry oldSharp = cpuSharpCache_.take(pageIndex);
            if (oldSharp.bitmap) api.destroy_bitmap(oldSharp.bitmap);
        }
        if (sceneCache_.contains(pageIndex)) {
            SceneEntry oldScene = sceneCache_.take(pageIndex);
            if (oldScene.scene) api.destroy_scene(oldScene.scene);
        }
        if (baseSceneCache_.contains(pageIndex)) {
            SceneEntry oldBase = baseSceneCache_.take(pageIndex);
            if (oldBase.scene) api.destroy_scene(oldBase.scene);
        }
        if (nightMaskCache_.contains(pageIndex)) {
            NightMaskEntry oldNight = nightMaskCache_.take(pageIndex);
            if (oldNight.bitmap) api.destroy_bitmap(oldNight.bitmap);
            if (documentNight_) requestNightMask(pageIndex);
        }
    }
    const double effScale = static_cast<double>(converted.width()) / std::max(1.0, pageSizes_[pageIndex].width());
    bitmapCache_.insert(pageIndex, BitmapEntry{bmp, scale, effScale, ++useTick_});
    evictBitmapsIfNeeded(memoryCacheLimitMb_ > 0 ? std::clamp(memoryCacheLimitMb_ / 32, 2, 64) : 6);
    emit cpuPageRendered(pageIndex, converted);
    update();
}

void Dx12Canvas::handleCpuSharpRendered(
    int generation, int pageIndex, double scale, const QRectF& actualPageRect, const QImage& image) {
    NativeProfile::Scope sample("Dx12Canvas::handleCpuSharpRendered");
    pendingCpuSharp_.remove(pageIndex);
    if (!isVisible() || generation != generation_ || pageIndex < 0 || pageIndex >= pageSizes_.size() ||
        image.isNull() || !actualPageRect.isValid() || actualPageRect.isEmpty()) {
        return;
    }
    ensureSurface();
    const auto& api = loadD2dApi();
    if (!surface_ || !api.isLoaded()) {
        return;
    }
    const QImage converted = (image.format() == QImage::Format_ARGB32_Premultiplied)
                                 ? image
                                 : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    void* bmp = nullptr;
    NativeProfile::Scope upload("DX12::create_bitmap");
    const std::int32_t hr = api.create_bitmap(
        surface_,
        converted.constBits(),
        static_cast<std::uint32_t>(converted.width()),
        static_cast<std::uint32_t>(converted.height()),
        static_cast<std::uint32_t>(converted.bytesPerLine()),
        &bmp
    );
    if (hr < 0 || !bmp) {
        return;
    }
    if (cpuSharpCache_.contains(pageIndex)) {
        CpuSharpEntry old = cpuSharpCache_.take(pageIndex);
        if (old.bitmap) api.destroy_bitmap(old.bitmap);
    }
    const double effScale = static_cast<double>(converted.width()) / std::max(0.01, actualPageRect.width());
    Q_UNUSED(scale);
    cpuSharpCache_.insert(pageIndex, CpuSharpEntry{bmp, effScale, actualPageRect, ++useTick_});
    evictCpuSharpIfNeeded(memoryCacheLimitMb_ > 0 ? std::clamp(memoryCacheLimitMb_ / 64, 2, 32) : 4);
    update();
}

void Dx12Canvas::onSceneReady(
    int generation, int pageIndex, double scale, const QRectF& viewport,
    bool hasImageDownsample, const QByteArray& lfsc, quint32 /*commands*/) {
    NativeProfile::Scope sample("Dx12Canvas::onSceneReady");
    pendingGpu_.remove(pageIndex);
    if (!isVisible() || generation != generation_ || pageIndex < 0 || pageIndex >= pageSizes_.size()) {
        return;
    }
    ensureSurface();
    const auto& api = loadD2dApi();
    if (!surface_ || !api.isLoaded()) {
        return;
    }
    void* scene = nullptr;
    const float pw = static_cast<float>(pageSizes_[pageIndex].width());
    const float ph = static_cast<float>(pageSizes_[pageIndex].height());
    std::int32_t hr;
    {
        NativeProfile::Scope upload("DX12::import_scene");
        hr = api.import_packed_rust_scene
                                ? api.import_packed_rust_scene(
                                      surface_, lfsc.constData(), static_cast<std::size_t>(lfsc.size()),
                                      pw, ph, &scene, &leafletUnpackImage)
                                : api.import_rust_scene(
                                      surface_, lfsc.constData(), static_cast<std::size_t>(lfsc.size()),
                                      pw, ph, &scene);
    }
    if (hr < 0 || !scene) {
        if (sceneCache_.contains(pageIndex) && !dirtyPages_.contains(pageIndex)) {
            sceneCache_[pageIndex].failedRefineScale = scale;
            if (scale > 1.0 && sceneCache_[pageIndex].compiledViewport.isValid()) {
                update();
            }
            return;
        }
        if (dirtyPages_.remove(pageIndex)) {
            evictPageResources(pageIndex);
        }
        const quint32 code = static_cast<quint32>(hr);
        QString reason;
        if (code == 0x887A0004u) {
            reason = trKo("GPU 미지원 페이지 요소 (0x887A0004)");
        } else if (code == 0x8007000Eu) {
            reason = trKo("GPU 장면 메모리 부족 (0x8007000E)");
        } else {
            reason = trKo("GPU 장면 임포트 실패 (0x%1)")
                         .arg(code, 8, 16, QLatin1Char('0'))
                         .toUpper();
        }
        gpuUnsupportedPages_.insert(pageIndex);
        gpuFallbackReasons_.insert(pageIndex, reason);
        emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
        emit statusMessage(trKo("페이지 %1 CPU 폴백 (%2)").arg(pageIndex + 1).arg(reason));
        requestCpuPage(pageIndex, std::clamp(zoom_ * devicePixelRatioF(), 0.5, 2.0));
        update();
        return;
    }
    gpuFallbackReasons_.remove(pageIndex);
    if (!viewport.isValid()) {
        if (sceneCache_.contains(pageIndex)) {
            SceneEntry old = sceneCache_.take(pageIndex);
            if (old.scene) api.destroy_scene(old.scene);
        }
        if (baseSceneCache_.contains(pageIndex)) {
            SceneEntry oldBase = baseSceneCache_.take(pageIndex);
            if (oldBase.scene) api.destroy_scene(oldBase.scene);
        }
        if (overviewPage_ == pageIndex) {
            if (surface_ && api.retain_scene_overview) {
                api.retain_scene_overview(surface_, nullptr);
            }
            overviewPage_ = -1;
        }
    } else if (sceneCache_.contains(pageIndex)) {
        SceneEntry old = sceneCache_.take(pageIndex);
        if (!old.compiledViewport.isValid()) {
            if (baseSceneCache_.contains(pageIndex)) {
                SceneEntry prevBase = baseSceneCache_.take(pageIndex);
                if (prevBase.scene) api.destroy_scene(prevBase.scene);
            }
            baseSceneCache_.insert(pageIndex, old);
        } else if (old.scene) {
            api.destroy_scene(old.scene);
        }
    }
    if (dirtyPages_.remove(pageIndex)) {
        if (bitmapCache_.contains(pageIndex)) {
            BitmapEntry oldBmp = bitmapCache_.take(pageIndex);
            if (oldBmp.bitmap) api.destroy_bitmap(oldBmp.bitmap);
        }
        if (cpuSharpCache_.contains(pageIndex)) {
            CpuSharpEntry oldSharp = cpuSharpCache_.take(pageIndex);
            if (oldSharp.bitmap) api.destroy_bitmap(oldSharp.bitmap);
        }
        if (nightMaskCache_.contains(pageIndex)) {
            NightMaskEntry oldNight = nightMaskCache_.take(pageIndex);
            if (oldNight.bitmap) api.destroy_bitmap(oldNight.bitmap);
            if (documentNight_) requestNightMask(pageIndex);
        }
    }
    sceneCache_.insert(
        pageIndex,
        SceneEntry{scene, scale, pw, ph, ++useTick_, hasImageDownsample, viewport, 0.0});
    evictScenesIfNeeded(memoryCacheLimitMb_ > 0 ? std::clamp(memoryCacheLimitMb_ / 32, 2, 64) : 6);
    sharpRequested_ = false;
    emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
    if (!inMotion_) {
        settleTimer_.start(powerSaver_ ? 60 : 20);
    }
    update();
}

void Dx12Canvas::onSceneFailed(int generation, int pageIndex, double scale, const QString& reason) {
    pendingGpu_.remove(pageIndex);
    if (!isVisible() || generation != generation_) return;
    if (sceneCache_.contains(pageIndex) && !dirtyPages_.contains(pageIndex)) {
        sceneCache_[pageIndex].failedRefineScale = scale;
        if (scale > 1.0 && sceneCache_[pageIndex].compiledViewport.isValid()) {
            update();
        }
        return;
    }
    if (dirtyPages_.remove(pageIndex)) {
        evictPageResources(pageIndex);
    }
    gpuUnsupportedPages_.insert(pageIndex);
    gpuFallbackReasons_.insert(pageIndex, reason);
    emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
    emit statusMessage(trKo("페이지 %1 CPU 폴백 (%2)").arg(pageIndex + 1).arg(reason));
    requestCpuPage(pageIndex, std::clamp(zoom_ * devicePixelRatioF(), 0.5, 2.0));
    update();
}

void Dx12Canvas::paintEvent(QPaintEvent* /*event*/) {
    NativeProfile::Scope sample("Dx12Canvas::paintEvent");
    if (!isVisible()) return;
    if (pendingInitialFitWidth_ && !pageSizes_.isEmpty() && width() > 200) {
        pendingInitialFitWidth_ = false;
        fitWidth();
    }
    ensureSurface();
    const auto& api = loadD2dApi();
    if (!surface_ || !api.isLoaded()) return;

    const std::uint32_t bgColor = presentationMode_
                                      ? 0xFF000000u
                                      : (darkTheme_ ? 0xFF1C1C1Cu : 0xFFE8E8E8u);
    if (api.begin_frame(surface_, bgColor) < 0) {
        return;
    }
    void* staleAnnotPreviewBmp = nullptr;
    bool drewAnnotBitmapPreview = false;
    api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);

    bool drewRealPageContent = false;
    bool drewGpuScene = false;
    void* pendingSharpScene = nullptr;
    SpdfD2DTransform pendingSharpTx{};
    if (!pageSizes_.isEmpty()) {
        const QVector<PageRect> rects = computeLayout();
        const int primary = continuousScroll_
                                ? primaryVisiblePage(rects)
                                : std::clamp(currentPage_, 0, static_cast<int>(pageSizes_.size()) - 1);
        if (continuousScroll_ && primary != currentPage_) {
            currentPage_ = primary;
            emit pageChanged(currentPage_);
            emit viewportFractionChanged(currentPage_, currentPageVisibleFraction());
        }

        const double viewH = static_cast<double>(height());
        const double dpr = std::max(1.0, devicePixelRatioF());
        const double desiredGpuScale = std::clamp(zoom_ * dpr, 1.0, 64.0);
        const double desiredCpuScale = std::clamp(zoom_ * dpr, 0.5, 32.0);
        const double baseCpuScale = std::clamp(desiredCpuScale, 0.5, 2.0);

        QVector<PageRect> visibleRects;
        std::vector<SpdfD2DNightPage> nightPages;

        for (const PageRect& r : rects) {
            if (r.top + r.height < -64.0 || r.top > viewH + 64.0) {
                continue;
            }
            visibleRects.append(r);

            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            if (!presentationMode_) {
                api.fill_rect(surface_,
                              static_cast<float>(r.left + 2.0),
                              static_cast<float>(r.top + 3.0),
                              static_cast<float>(r.left + r.width + 2.0),
                              static_cast<float>(r.top + r.height + 3.0),
                              darkTheme_ ? 0x44000000u : 0x28000000u);
            }
            api.fill_rect(surface_,
                          static_cast<float>(r.left),
                          static_cast<float>(r.top),
                          static_cast<float>(r.left + r.width),
                          static_cast<float>(r.top + r.height),
                          0xFFFFFFFFu);

            const bool useGpu = !cpuMode_ && !isEpub_ && !gpuUnsupportedPages_.contains(r.index);
            bool drewPage = false;
            bool drewPageGpu = false;

            const SpdfD2DTransform tx = pageTransform(r);

            if (useGpu && sceneCache_.contains(r.index)) {
                if (sceneCache_[r.index].compiledViewport.isValid() && desiredGpuScale <= 1.5 &&
                    baseSceneCache_.contains(r.index)) {
                    SceneEntry cropped = sceneCache_.take(r.index);
                    if (cropped.scene) api.destroy_scene(cropped.scene);
                    sceneCache_.insert(r.index, baseSceneCache_.take(r.index));
                }
                SceneEntry& entry = sceneCache_[r.index];
                entry.lastUsed = ++useTick_;

                const QRectF strictVisPage = visiblePageRectFor(r);
                const bool hasCroppedViewport = entry.compiledViewport.isValid();
                bool cropCoversVisible = !hasCroppedViewport;
                if (hasCroppedViewport && strictVisPage.width() > 0.5 && strictVisPage.height() > 0.5) {
                    const double epsX = std::min(1.5, strictVisPage.width() * 0.25);
                    const double epsY = std::min(1.5, strictVisPage.height() * 0.25);
                    const QRectF innerCheck = strictVisPage.adjusted(epsX, epsY, -epsX, -epsY);
                    cropCoversVisible = innerCheck.isValid() && entry.compiledViewport.contains(innerCheck);
                }

                void* baseScene = baseSceneCache_.contains(r.index)
                                      ? baseSceneCache_[r.index].scene
                                      : nullptr;
                if (baseScene) {
                    baseSceneCache_[r.index].lastUsed = entry.lastUsed;
                }
                void* drawScene = (cropCoversVisible || !baseScene) ? entry.scene : baseScene;

                const bool isDirty = dirtyPages_.contains(r.index);
                if (!isDirty && !inMotion_ && r.index == primary && !sharpRequested_) {
                    pendingSharpScene = drawScene;
                    pendingSharpTx = tx;
                }

                std::int32_t drew = api.draw_sharp(surface_, drawScene, &tx);
                if (drew != 0) {
                    if (inMotion_ && api.draw_scene_preview && baseScene && !cropCoversVisible) {
                        drew = api.draw_scene_preview(surface_, baseScene, &tx);
                    } else if (inMotion_ && api.draw_scene_preview && overviewPage_ == r.index) {
                        drew = api.draw_scene_preview(surface_, nullptr, &tx);
                    }
                    if (drew != 0) {
                        NativeProfile::Scope draw("DX12::draw_scene");
                        if (api.draw_scene_motion) {
                            drew = api.draw_scene_motion(surface_, drawScene, &tx, inMotion_ ? 1u : 0u);
                        } else {
                            drew = api.draw_scene(surface_, drawScene, &tx);
                        }
                    }
                    if (drew >= 0 && api.draw_sharp_partial &&
                        (cropCoversVisible || entry.compiledViewport.intersects(strictVisPage))) {
                        api.draw_sharp_partial(surface_, entry.scene, &tx);
                    }
                }
                drewPage = (drew >= 0);
                drewPageGpu = drewPage;
                const bool canScaleUp = entry.hasImageDownsample && desiredGpuScale > 1.5 &&
                                        (entry.failedRefineScale <= 0.0 ||
                                         desiredGpuScale < entry.failedRefineScale * 0.95);
                if (isDirty) {
                    requestGpuPage(r.index, 1.0, r.index == primary, QRectF());
                } else if (!inMotion_ && (hasCroppedViewport || canScaleUp)) {
                    if (strictVisPage.width() > 0.5 && strictVisPage.height() > 0.5) {
                        const bool needCoverage = hasCroppedViewport && !cropCoversVisible;
                        const bool needScale = canScaleUp && (entry.compiledScale * 1.45 < desiredGpuScale);
                        if (needCoverage || needScale) {
                            const double pw = pageSizes_[r.index].width();
                            const double ph = pageSizes_[r.index].height();
                            const double padX = std::max(64.0 / desiredGpuScale, strictVisPage.width() * 0.50);
                            const double padY = std::max(64.0 / desiredGpuScale, strictVisPage.height() * 0.50);
                            const QRectF paddedVisPage(
                                QPointF(std::max(0.0, strictVisPage.left() - padX),
                                        std::max(0.0, strictVisPage.top() - padY)),
                                QPointF(std::min(pw, strictVisPage.right() + padX),
                                        std::min(ph, strictVisPage.bottom() + padY)));
                            const double pageArea = std::max(1.0, pw * ph);
                            const double vpArea = paddedVisPage.width() * paddedVisPage.height();
                            if (desiredGpuScale <= 1.5) {
                                requestGpuPage(r.index, 1.0, r.index == primary, QRectF());
                            } else if (vpArea >= pageArea * 0.85) {
                                const double clampedScale = std::min(desiredGpuScale, 2.0);
                                if (hasCroppedViewport || (canScaleUp && entry.compiledScale * 1.25 < clampedScale)) {
                                    requestGpuPage(r.index, canScaleUp ? clampedScale : 1.0,
                                                   r.index == primary, QRectF());
                                }
                            } else {
                                const double targetScale = canScaleUp ? desiredGpuScale : std::min(desiredGpuScale, 1.5);
                                requestGpuPage(r.index, targetScale, r.index == primary, paddedVisPage);
                            }
                        }
                    }
                }
            } else if (useGpu) {
                requestGpuPage(r.index, 1.0, r.index == primary, QRectF());
            }

            if (!drewPage) {
                if (bitmapCache_.contains(r.index)) {
                    BitmapEntry& b = bitmapCache_[r.index];
                    b.lastUsed = ++useTick_;
                    if (viewRotation_ == 0) {
                        api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
                        api.draw_bitmap(surface_, b.bitmap,
                                        static_cast<float>(r.left),
                                        static_cast<float>(r.top),
                                        static_cast<float>(r.left + r.width),
                                        static_cast<float>(r.top + r.height),
                                        1.0f, 1u);
                    } else {
                        api.set_transform(surface_, tx.m11, tx.m12, tx.m21, tx.m22, tx.dx, tx.dy);
                        api.draw_bitmap(surface_, b.bitmap,
                                        0.0f, 0.0f,
                                        static_cast<float>(pageSizes_[r.index].width()),
                                        static_cast<float>(pageSizes_[r.index].height()),
                                        1.0f, 1u);
                        api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
                    }
                    drewPage = true;
                    if (!useGpu && (dirtyPages_.contains(r.index) ||
                                    (b.effectiveScale * 1.35 < baseCpuScale && !inMotion_))) {
                        requestCpuPage(r.index, baseCpuScale);
                    }
                } else if (!useGpu) {
                    requestCpuPage(r.index, baseCpuScale);
                }

                if (!useGpu) {
                    const double pw = pageSizes_[r.index].width();
                    const double ph = pageSizes_[r.index].height();
                    const QRectF strictVisPage = visiblePageRectFor(r);
                    if (!strictVisPage.isEmpty()) {

                        if (cpuSharpCache_.contains(r.index)) {
                            CpuSharpEntry& s = cpuSharpCache_[r.index];
                            s.lastUsed = ++useTick_;
                            if (s.pageRect.intersects(strictVisPage)) {
                                api.set_transform(surface_, tx.m11, tx.m12, tx.m21, tx.m22, tx.dx, tx.dy);
                                api.draw_bitmap(surface_, s.bitmap,
                                                static_cast<float>(s.pageRect.left()),
                                                static_cast<float>(s.pageRect.top()),
                                                static_cast<float>(s.pageRect.right()),
                                                static_cast<float>(s.pageRect.bottom()),
                                                1.0f, 1u);
                                api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
                                drewPage = true;
                            }
                        }

                        const bool baseEnough = bitmapCache_.contains(r.index) &&
                                                bitmapCache_[r.index].effectiveScale >= desiredCpuScale * 0.90;
                        if (!baseEnough && strictVisPage.width() > 0.5 && strictVisPage.height() > 0.5) {
                            bool needSharp = !cpuSharpCache_.contains(r.index);
                            if (!needSharp) {
                                const CpuSharpEntry& s = cpuSharpCache_[r.index];
                                const double epsX = std::min(1.5, strictVisPage.width() * 0.25);
                                const double epsY = std::min(1.5, strictVisPage.height() * 0.25);
                                const QRectF innerCheck = strictVisPage.adjusted(epsX, epsY, -epsX, -epsY);
                                needSharp = (s.scale < desiredCpuScale * 0.88) ||
                                            (s.scale > desiredCpuScale * 1.35) ||
                                            (innerCheck.isValid() && !s.pageRect.contains(innerCheck));
                            }
                            if (needSharp && !inMotion_) {
                                const double padX = std::max(64.0 / desiredCpuScale, strictVisPage.width() * 0.15);
                                const double padY = std::max(64.0 / desiredCpuScale, strictVisPage.height() * 0.15);
                                const QRectF paddedVisPage(
                                    QPointF(std::max(0.0, strictVisPage.left() - padX),
                                            std::max(0.0, strictVisPage.top() - padY)),
                                    QPointF(std::min(pw, strictVisPage.right() + padX),
                                            std::min(ph, strictVisPage.bottom() + padY)));
                                requestCpuSharp(r.index, desiredCpuScale, paddedVisPage);
                            }
                        } else if (baseEnough && cpuSharpCache_.contains(r.index)) {
                            CpuSharpEntry old = cpuSharpCache_.take(r.index);
                            if (old.bitmap) api.destroy_bitmap(old.bitmap);
                        }
                    }
                }
            }

            if (drewPage) {
                drewRealPageContent = true;
                if (drewPageGpu) {
                    drewGpuScene = true;
                }
            }

            const bool applyNightMask = documentNight_ && !(isEpub_ && epubNativeThemeActive_);
            if (applyNightMask) {
                if (nightMaskCache_.contains(r.index)) {
                    NightMaskEntry& nm = nightMaskCache_[r.index];
                    nm.lastUsed = ++useTick_;
                    if (!nm.skipped && nm.bitmap) {
                        SpdfD2DNightPage np{};
                        np.mask = nm.bitmap;
                        np.transform = tx;
                        np.width = static_cast<float>(pageSizes_[r.index].width());
                        np.height = static_cast<float>(pageSizes_[r.index].height());
                        nightPages.push_back(np);
                    }
                } else {
                    requestNightMask(r.index);
                }
            }
        }

        // Apply GPU document night mode after pages and before search/selection overlays.
        if (documentNight_ && !(isEpub_ && epubNativeThemeActive_) && !nightPages.empty() &&
            api.set_document_night_lut && api.apply_document_night) {
            if (!nightLutUploaded_) {
                if (api.set_document_night_lut(surface_, nullptr, 0, 33) >= 0) {
                    nightLutUploaded_ = true;
                }
            }
            if (nightLutUploaded_) {
                api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
                api.apply_document_night(
                    surface_, nightPages.data(), static_cast<std::uint32_t>(nightPages.size()));
            }
        }

        // Draw real-size millimeter grid overlay on visible pages.
        if (gridVisible_ && !visibleRects.isEmpty()) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            constexpr double kPtPerMm = 72.0 / 25.4;
            const double pxPerMm = zoom_ * kPtPerMm;
            if (pxPerMm > 0.05) {
                const double majorMm = (pxPerMm >= 1.2) ? 10.0 : ((pxPerMm >= 0.5) ? 20.0 : 50.0);
                const double minorMm = (pxPerMm >= 10.0) ? 1.0 : ((pxPerMm >= 3.0) ? 5.0 : 0.0);
                const double stepMm = (minorMm > 0.0) ? minorMm : majorMm;
                const std::uint32_t majorCol =
                    (darkTheme_ && documentNight_) ? 0x4460A5FAu : 0x362563EBu;
                const std::uint32_t minorCol =
                    (darkTheme_ && documentNight_) ? 0x2260A5FAu : 0x182563EBu;
                const double vpW = static_cast<double>(width());
                const double vpH = static_cast<double>(height());
                for (const PageRect& r : visibleRects) {
                    const double visL = std::max(0.0, r.left);
                    const double visR = std::min(vpW, r.left + r.width);
                    const double visT = std::max(0.0, r.top);
                    const double visB = std::min(vpH, r.top + r.height);
                    if (visR <= visL || visB <= visT) continue;

                    const int startX = std::max(0, static_cast<int>(std::floor((visL - r.left) / (stepMm * pxPerMm))));
                    const int endX = static_cast<int>(std::ceil((visR - r.left) / (stepMm * pxPerMm)));
                    for (int ix = startX; ix <= endX; ++ix) {
                        const double mm = ix * stepMm;
                        const double x = r.left + mm * pxPerMm;
                        if (x < visL - 0.5 || x > visR + 0.5) continue;
                        const bool isMajor = std::fabs(std::fmod(mm, majorMm)) < 1e-4 ||
                                             std::fabs(majorMm - std::fmod(mm, majorMm)) < 1e-4;
                        const float half = isMajor ? 0.5f : 0.375f;
                        api.fill_rect(surface_,
                                      static_cast<float>(x) - half, static_cast<float>(visT),
                                      static_cast<float>(x) + half, static_cast<float>(visB),
                                      isMajor ? majorCol : minorCol);
                    }

                    const int startY = std::max(0, static_cast<int>(std::floor((visT - r.top) / (stepMm * pxPerMm))));
                    const int endY = static_cast<int>(std::ceil((visB - r.top) / (stepMm * pxPerMm)));
                    for (int iy = startY; iy <= endY; ++iy) {
                        const double mm = iy * stepMm;
                        const double y = r.top + mm * pxPerMm;
                        if (y < visT - 0.5 || y > visB + 0.5) continue;
                        const bool isMajor = std::fabs(std::fmod(mm, majorMm)) < 1e-4 ||
                                             std::fabs(majorMm - std::fmod(mm, majorMm)) < 1e-4;
                        const float half = isMajor ? 0.5f : 0.375f;
                        api.fill_rect(surface_,
                                      static_cast<float>(visL), static_cast<float>(y) - half,
                                      static_cast<float>(visR), static_cast<float>(y) + half,
                                      isMajor ? majorCol : minorCol);
                    }
                }
            }
        }

        // Draw search highlights & active outline on visible pages.
        if (!searchHits_.isEmpty()) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                for (int i = 0; i < searchHits_.size(); ++i) {
                    const SearchHit& hit = searchHits_[i];
                    if (hit.pageIndex != r.index) continue;
                    const QRectF vr = pageRectToViewport(r, hit.rect);
                    const float x0 = static_cast<float>(vr.left());
                    const float y0 = static_cast<float>(vr.top());
                    const float x1 = static_cast<float>(vr.right());
                    const float y1 = static_cast<float>(vr.bottom());
                    const bool isActive = (i == activeSearchIndex_);
                    api.fill_rect(surface_, x0, y0, x1, y1, isActive ? 0x99FF9800u : 0x55FFD54Fu);
                    if (isActive && api.stroke_rect) {
                        api.stroke_rect(surface_, x0, y0, x1, y1, 0xFFFF6F00u, 1.5f);
                    }
                }
            }
        }

        // Draw text selection highlights.
        if (selectionPage_ >= 0 && !selectionRects_.isEmpty()) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                if (r.index != selectionPage_) continue;
                for (const QRectF& sr : selectionRects_) {
                    const QRectF vr = pageRectToViewport(r, sr);
                    api.fill_rect(surface_,
                                  static_cast<float>(vr.left()),
                                  static_cast<float>(vr.top()),
                                  static_cast<float>(vr.right()),
                                  static_cast<float>(vr.bottom()),
                                  0x552979FFu);
                }
            }
        }

        // Draw hovered PDF link underline.
        if (hoveredLinkPage_ >= 0 && hoveredLinkRect_.isValid() && !hoveredLinkRect_.isEmpty()) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                if (r.index != hoveredLinkPage_) continue;
                const QRectF vr = pageRectToViewport(r, hoveredLinkRect_);
                api.fill_rect(surface_,
                              static_cast<float>(vr.left()),
                              static_cast<float>(vr.bottom() - 1.5),
                              static_cast<float>(vr.right()),
                              static_cast<float>(vr.bottom()),
                              0xCC2563EBu);
                break;
            }
        }

        // Draw active annotation highlight outline when jumped from Annotation Manager.
        if (activeAnnotPage_ >= 0 && activeAnnotRect_.isValid() && api.stroke_rect) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                if (r.index != activeAnnotPage_) continue;
                const QRectF vr = pageRectToViewport(r, activeAnnotRect_).adjusted(-2.0, -2.0, 2.0, 2.0);
                api.stroke_rect(surface_,
                                static_cast<float>(vr.left()),
                                static_cast<float>(vr.top()),
                                static_cast<float>(vr.right()),
                                static_cast<float>(vr.bottom()),
                                0xFFD97706u, 2.0f);
                break;
            }
        }

        // Draw transparent-interior selection outline around the clicked annotation in the document.
        if (selectedAnnotValid_ && selectedAnnot_.pageIndex >= 0 && selectedAnnot_.rect.isValid() && api.stroke_rect) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                if (r.index != selectedAnnot_.pageIndex) continue;
                const QRectF vr = pageRectToViewport(r, selectedAnnot_.rect).adjusted(-3.0, -3.0, 3.0, 3.0);
                api.stroke_rect(surface_,
                                static_cast<float>(vr.left()),
                                static_cast<float>(vr.top()),
                                static_cast<float>(vr.right()),
                                static_cast<float>(vr.bottom()),
                                darkTheme_ ? 0xFF60B4FFu : 0xFF0F6CBDu, 2.0f);
                break;
            }
        }

        // Draw AcroForm interactive field highlights.
        if (formHighlightEnabled_ && !formWidgetsByPage_.isEmpty()) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                const auto it = formWidgetsByPage_.constFind(r.index);
                if (it == formWidgetsByPage_.constEnd()) continue;
                for (const PdfFormWidget& fw : it.value()) {
                    const QRectF vr = pageRectToViewport(r, fw.rect);
                    const float x0 = static_cast<float>(vr.left());
                    const float y0 = static_cast<float>(vr.top());
                    const float x1 = static_cast<float>(vr.right());
                    const float y1 = static_cast<float>(vr.bottom());
                    const bool isHover = (r.index == hoveredWidgetPage_ && fw.xref == hoveredWidgetXref_);
                    if (fw.readonly || !formEditable_) {
                        if (api.stroke_rect) {
                            api.stroke_rect(surface_, x0, y0, x1, y1, 0x5564748Bu, 1.0f);
                        }
                    } else {
                        api.fill_rect(surface_, x0, y0, x1, y1, isHover ? 0x382563EBu : 0x1E2563EBu);
                        if (api.stroke_rect) {
                            api.stroke_rect(surface_, x0, y0, x1, y1,
                                            isHover ? 0xFF2563EBu : 0x882563EBu,
                                            isHover ? 1.8f : 1.0f);
                        }
                    }
                }
            }
        }

        // Draw live drag-crop mask and border in editor DragCrop mode.
        if (cropDragging_ && cropDragPage_ >= 0) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            const QRectF cropPageRect = QRectF(cropStartPagePt_, cropCurrentPagePt_).normalized();
            for (const PageRect& r : visibleRects) {
                if (r.index != cropDragPage_) continue;
                const QRectF pvr(r.left, r.top, r.width, r.height);
                const QRectF cvr = pageRectToViewport(r, cropPageRect).intersected(pvr);
                const std::uint32_t dim = 0x59000000u;
                if (cvr.top() > pvr.top()) {
                    api.fill_rect(surface_, static_cast<float>(pvr.left()), static_cast<float>(pvr.top()),
                                  static_cast<float>(pvr.right()), static_cast<float>(cvr.top()), dim);
                }
                if (cvr.bottom() < pvr.bottom()) {
                    api.fill_rect(surface_, static_cast<float>(pvr.left()), static_cast<float>(cvr.bottom()),
                                  static_cast<float>(pvr.right()), static_cast<float>(pvr.bottom()), dim);
                }
                if (cvr.left() > pvr.left()) {
                    api.fill_rect(surface_, static_cast<float>(pvr.left()), static_cast<float>(cvr.top()),
                                  static_cast<float>(cvr.left()), static_cast<float>(cvr.bottom()), dim);
                }
                if (cvr.right() < pvr.right()) {
                    api.fill_rect(surface_, static_cast<float>(cvr.right()), static_cast<float>(cvr.top()),
                                  static_cast<float>(pvr.right()), static_cast<float>(cvr.bottom()), dim);
                }
                if (api.stroke_rect && !cvr.isEmpty()) {
                    api.stroke_rect(surface_, static_cast<float>(cvr.left()), static_cast<float>(cvr.top()),
                                    static_cast<float>(cvr.right()), static_cast<float>(cvr.bottom()),
                                    0xFF2563EBu, 2.0f);
                }
                break;
            }
        }

        // Draw live permanent redaction blackout preview in editor DragRedact mode.
        if (redactDragging_ && redactDragPage_ >= 0) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            const QRectF redactPageRect = QRectF(redactStartPagePt_, redactCurrentPagePt_).normalized();
            for (const PageRect& r : visibleRects) {
                if (r.index != redactDragPage_) continue;
                const QRectF pvr(r.left, r.top, r.width, r.height);
                const QRectF rvr = pageRectToViewport(r, redactPageRect).intersected(pvr);
                if (!rvr.isEmpty()) {
                    api.fill_rect(surface_, static_cast<float>(rvr.left()), static_cast<float>(rvr.top()),
                                  static_cast<float>(rvr.right()), static_cast<float>(rvr.bottom()),
                                  0xB3000000u);
                    if (api.stroke_rect) {
                        api.stroke_rect(surface_, static_cast<float>(rvr.left()), static_cast<float>(rvr.top()),
                                        static_cast<float>(rvr.right()), static_cast<float>(rvr.bottom()),
                                        0xFFDC2626u, 2.0f);
                    }
                }
                break;
            }
        }

        // Draw live preview for interactive annotation shapes/ink.
        if (annotDrawing_ && annotDrawPage_ >= 0) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                if (r.index != annotDrawPage_) continue;
                if (editOverlayMode_ == EditOverlayMode::DrawAnnotRect) {
                    const QRectF vr = pageRectToViewport(r, QRectF(annotDrawStartPt_, annotDrawCurPt_).normalized());
                    const std::uint32_t rC = static_cast<std::uint32_t>(annotDrawColor_.red());
                    const std::uint32_t gC = static_cast<std::uint32_t>(annotDrawColor_.green());
                    const std::uint32_t bC = static_cast<std::uint32_t>(annotDrawColor_.blue());
                    const std::uint32_t fillA = static_cast<std::uint32_t>(std::clamp(qRound(annotDrawOpacity_ * 255.0 * 0.12), 4, 180));
                    const std::uint32_t strokeA = static_cast<std::uint32_t>(std::clamp(qRound(annotDrawOpacity_ * 255.0), 12, 255));
                    const std::uint32_t fillArgb = (fillA << 24) | (rC << 16) | (gC << 8) | bC;
                    const std::uint32_t strokeArgb = (strokeA << 24) | (rC << 16) | (gC << 8) | bC;
                    api.fill_rect(surface_, static_cast<float>(vr.left()), static_cast<float>(vr.top()),
                                  static_cast<float>(vr.right()), static_cast<float>(vr.bottom()), fillArgb);
                    if (api.stroke_rect) {
                        const float sw = static_cast<float>(std::clamp(annotDrawWidth_ * zoom_, 1.5, 16.0));
                        api.stroke_rect(surface_, static_cast<float>(vr.left()), static_cast<float>(vr.top()),
                                        static_cast<float>(vr.right()), static_cast<float>(vr.bottom()),
                                        strokeArgb, sw);
                    }
                } else if ((editOverlayMode_ == EditOverlayMode::DrawAnnotArrow ||
                            (editOverlayMode_ == EditOverlayMode::DrawAnnotInk && !annotInkPts_.isEmpty())) &&
                           api.create_bitmap && api.draw_bitmap) {
                    const double strokeW = std::clamp(static_cast<double>(annotDrawWidth_) * zoom_, 1.5, 24.0);
                    const double pad = strokeW + 6.0;
                    const QRectF vpBounds(0.0, 0.0, static_cast<double>(width()), static_cast<double>(height()));
                    QRectF rawBox;
                    QPointF p0, p1, h1, h2;
                    QVector<QPointF> inkVpPts;

                    if (editOverlayMode_ == EditOverlayMode::DrawAnnotArrow) {
                        p0 = pageToViewport(r, annotDrawStartPt_);
                        p1 = pageToViewport(r, annotDrawCurPt_);
                        const double ang = std::atan2(p1.y() - p0.y(), p1.x() - p0.x());
                        const double headLen = std::clamp(std::max(11.0 * zoom_, strokeW * 3.8), 10.0, 48.0);
                        h1 = QPointF(p1.x() - headLen * std::cos(ang - 0.48),
                                     p1.y() - headLen * std::sin(ang - 0.48));
                        h2 = QPointF(p1.x() - headLen * std::cos(ang + 0.48),
                                     p1.y() - headLen * std::sin(ang + 0.48));
                        const double minX = std::min({p0.x(), p1.x(), h1.x(), h2.x()});
                        const double maxX = std::max({p0.x(), p1.x(), h1.x(), h2.x()});
                        const double minY = std::min({p0.y(), p1.y(), h1.y(), h2.y()});
                        const double maxY = std::max({p0.y(), p1.y(), h1.y(), h2.y()});
                        rawBox = QRectF(QPointF(minX, minY), QPointF(maxX, maxY))
                                     .adjusted(-pad, -pad, pad, pad);
                    } else {
                        inkVpPts.reserve(annotInkPts_.size());
                        double minX = std::numeric_limits<double>::infinity();
                        double maxX = -std::numeric_limits<double>::infinity();
                        double minY = std::numeric_limits<double>::infinity();
                        double maxY = -std::numeric_limits<double>::infinity();
                        for (const QPointF& pt : annotInkPts_) {
                            const QPointF vp = pageToViewport(r, pt);
                            inkVpPts.append(vp);
                            minX = std::min(minX, vp.x());
                            maxX = std::max(maxX, vp.x());
                            minY = std::min(minY, vp.y());
                            maxY = std::max(maxY, vp.y());
                        }
                        rawBox = QRectF(QPointF(minX, minY), QPointF(maxX, maxY))
                                     .adjusted(-pad, -pad, pad, pad);
                    }

                    const QRectF box = rawBox.intersected(vpBounds);
                    if (box.width() >= 1.0 && box.height() >= 1.0) {
                        const qreal previewDpr = std::max<qreal>(1.0, devicePixelRatioF());
                        const int pw = std::clamp(static_cast<int>(std::ceil(box.width() * previewDpr)), 1, 4096);
                        const int ph = std::clamp(static_cast<int>(std::ceil(box.height() * previewDpr)), 1, 4096);
                        const QRectF drawBox(box.left(), box.top(),
                                             static_cast<double>(pw) / previewDpr,
                                             static_cast<double>(ph) / previewDpr);
                        QImage img(pw, ph, QImage::Format_ARGB32_Premultiplied);
                        img.fill(Qt::transparent);
                        QPainter painter(&img);
                        painter.setRenderHint(QPainter::Antialiasing, true);
                        painter.scale(previewDpr, previewDpr);
                        painter.translate(-drawBox.left(), -drawBox.top());
                        QColor col = annotDrawColor_.isValid() ? annotDrawColor_ : QColor(0xDC, 0x26, 0x26);
                        col.setAlphaF(std::clamp(annotDrawOpacity_, 0.05f, 1.0f));
                        if (editOverlayMode_ == EditOverlayMode::DrawAnnotArrow) {
                            QPen pen(col, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
                            painter.setPen(pen);
                            painter.setBrush(Qt::NoBrush);
                            painter.drawLine(p0, p1);
                            QPainterPath head(h1);
                            head.lineTo(p1);
                            head.lineTo(h2);
                            painter.drawPath(head);
                        } else if (inkVpPts.size() == 1) {
                            painter.setPen(Qt::NoPen);
                            painter.setBrush(col);
                            painter.drawEllipse(inkVpPts[0], strokeW * 0.5, strokeW * 0.5);
                        } else {
                            QPen pen(col, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
                            painter.setPen(pen);
                            painter.setBrush(Qt::NoBrush);
                            QPainterPath inkPath(inkVpPts[0]);
                            for (int i = 1; i < inkVpPts.size(); ++i) {
                                inkPath.lineTo(inkVpPts[i]);
                            }
                            painter.drawPath(inkPath);
                        }
                        painter.end();

                        void* newBmp = nullptr;
                        if (api.create_bitmap(
                                surface_,
                                img.constBits(),
                                static_cast<std::uint32_t>(pw),
                                static_cast<std::uint32_t>(ph),
                                static_cast<std::uint32_t>(img.bytesPerLine()),
                                &newBmp) >= 0 && newBmp) {
                            api.draw_bitmap(surface_, newBmp,
                                            static_cast<float>(drawBox.left()),
                                            static_cast<float>(drawBox.top()),
                                            static_cast<float>(drawBox.right()),
                                            static_cast<float>(drawBox.bottom()),
                                            1.0f, 1u);
                            staleAnnotPreviewBmp = annotPreviewBmp_;
                            annotPreviewBmp_ = newBmp;
                            drewAnnotBitmapPreview = true;
                        }
                    }
                }
                break;
            }
        }
        if (!drewAnnotBitmapPreview && annotPreviewBmp_) {
            staleAnnotPreviewBmp = annotPreviewBmp_;
            annotPreviewBmp_ = nullptr;
        }

        // Draw editor object arrangement overlays, corner handles, and magnetic snap guides.
        if (editOverlayMode_ == EditOverlayMode::ArrangeObjects && editorObjectsPage_ >= 0) {
            api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            for (const PageRect& r : visibleRects) {
                if (r.index != editorObjectsPage_) continue;
                for (const auto& obj : editorObjects_) {
                    const bool isSel = (obj.id == selectedObjectId_);
                    const bool isHover = (!isSel && obj.id == hoveredObjectId_);
                    const QRectF displayR = (isSel && objDragMode_ != 0) ? objDragCurRect_ : obj.rect;
                    const QRectF vr = pageRectToViewport(r, displayR);
                    const float x0 = static_cast<float>(vr.left());
                    const float y0 = static_cast<float>(vr.top());
                    const float x1 = static_cast<float>(vr.right());
                    const float y1 = static_cast<float>(vr.bottom());
                    if (isSel) {
                        api.fill_rect(surface_, x0, y0, x1, y1, 0x1A2563EBu);
                        if (api.stroke_rect) api.stroke_rect(surface_, x0, y0, x1, y1, 0xFF2563EBu, 1.8f);
                        const float hs = 4.0f;
                        const QPointF handles[8] = {
                            vr.topLeft(),
                            vr.topRight(),
                            vr.bottomLeft(),
                            vr.bottomRight(),
                            QPointF(vr.center().x(), vr.top()),
                            QPointF(vr.center().x(), vr.bottom()),
                            QPointF(vr.left(), vr.center().y()),
                            QPointF(vr.right(), vr.center().y()),
                        };
                        for (const QPointF hp : handles) {
                            api.fill_rect(surface_, static_cast<float>(hp.x()) - hs, static_cast<float>(hp.y()) - hs,
                                          static_cast<float>(hp.x()) + hs, static_cast<float>(hp.y()) + hs, 0xFFFFFFFFu);
                            if (api.stroke_rect) {
                                api.stroke_rect(surface_, static_cast<float>(hp.x()) - hs, static_cast<float>(hp.y()) - hs,
                                                static_cast<float>(hp.x()) + hs, static_cast<float>(hp.y()) + hs, 0xFF2563EBu, 1.4f);
                            }
                        }
                    } else if (isHover) {
                        api.fill_rect(surface_, x0, y0, x1, y1, 0x102563EBu);
                        if (api.stroke_rect) api.stroke_rect(surface_, x0, y0, x1, y1, 0xCC2563EBu, 1.5f);
                    } else if (api.stroke_rect) {
                        api.stroke_rect(surface_, x0, y0, x1, y1, 0x662563EBu, 1.0f);
                    }
                }
                const QSizeF ps = pageSize(r.index);
                for (const auto& g : snapGuides_) {
                    const QPointF p0 = g.first
                                           ? pageToViewport(r, QPointF(g.second, 0.0))
                                           : pageToViewport(r, QPointF(0.0, g.second));
                    const QPointF p1 = g.first
                                           ? pageToViewport(r, QPointF(g.second, ps.height()))
                                           : pageToViewport(r, QPointF(ps.width(), g.second));
                    api.fill_rect(surface_,
                                  static_cast<float>(std::min(p0.x(), p1.x())) - 0.7f,
                                  static_cast<float>(std::min(p0.y(), p1.y())) - 0.7f,
                                  static_cast<float>(std::max(p0.x(), p1.x())) + 0.7f,
                                  static_cast<float>(std::max(p0.y(), p1.y())) + 0.7f,
                                  0xFFE11D48u);
                }
                break;
            }
        }

        // Draw live signature / stamp preview under page transform.
        if (editOverlayMode_ == EditOverlayMode::PlaceStamp && !stampPreviewImg_.isNull() &&
            api.create_bitmap && api.draw_bitmap) {
            if (!stampPreviewBmp_) {
                void* bmp = nullptr;
                if (api.create_bitmap(
                        surface_,
                        stampPreviewImg_.constBits(),
                        static_cast<std::uint32_t>(stampPreviewImg_.width()),
                        static_cast<std::uint32_t>(stampPreviewImg_.height()),
                        static_cast<std::uint32_t>(stampPreviewImg_.bytesPerLine()),
                        &bmp) >= 0 && bmp) {
                    stampPreviewBmp_ = bmp;
                }
            }
            const int targetPage = stampDragging_ ? stampDragPage_ : stampHoverPage_;
            if (stampPreviewBmp_ && targetPage >= 0 && targetPage < pageSizes_.size()) {
                const QSizeF ps = pageSize(targetPage);
                const double aspect = (stampPreviewImg_.height() > 0)
                                          ? (static_cast<double>(stampPreviewImg_.width()) / stampPreviewImg_.height())
                                          : 1.0;
                QRectF pr;
                if (stampDragging_) {
                    double dx = stampCurrentPagePt_.x() - stampStartPagePt_.x();
                    double dy = stampCurrentPagePt_.y() - stampStartPagePt_.y();
                    if (!stampDragFreeform_ && aspect > 0.05) {
                        const double sx = (dx < 0.0) ? -1.0 : 1.0;
                        const double sy = (dy < 0.0) ? -1.0 : 1.0;
                        const double adx = std::fabs(dx);
                        const double ady = std::fabs(dy);
                        if (adx / aspect >= ady) {
                            dy = sy * (adx / aspect);
                        } else {
                            dx = sx * (ady * aspect);
                        }
                    }
                    pr = QRectF(stampStartPagePt_, QPointF(stampStartPagePt_.x() + dx, stampStartPagePt_.y() + dy)).normalized();
                } else {
                    const double defW = (aspect > 1.35) ? 130.0 : 72.0;
                    const double defH = defW / std::max(0.05, aspect);
                    const double x0 = std::clamp(stampHoverPagePt_.x() - defW * 0.5, 0.0, std::max(0.0, ps.width() - defW));
                    const double y0 = std::clamp(stampHoverPagePt_.y() - defH * 0.5, 0.0, std::max(0.0, ps.height() - defH));
                    pr = QRectF(x0, y0, std::min(defW, ps.width()), std::min(defH, ps.height()));
                }
                if (pr.width() >= 2.0 && pr.height() >= 2.0) {
                    for (const PageRect& r : visibleRects) {
                        if (r.index != targetPage) continue;
                        const SpdfD2DTransform tx = pageTransform(r);
                        api.set_transform(surface_, tx.m11, tx.m12, tx.m21, tx.m22, tx.dx, tx.dy);
                        api.draw_bitmap(surface_, stampPreviewBmp_,
                                        static_cast<float>(pr.left()),
                                        static_cast<float>(pr.top()),
                                        static_cast<float>(pr.right()),
                                        static_cast<float>(pr.bottom()),
                                        static_cast<float>(stampPreviewOpacity_), 1u);
                        api.set_transform(surface_, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
                        if (api.stroke_rect) {
                            const QRectF vr = pageRectToViewport(r, pr);
                            api.stroke_rect(surface_,
                                            static_cast<float>(vr.left()),
                                            static_cast<float>(vr.top()),
                                            static_cast<float>(vr.right()),
                                            static_cast<float>(vr.bottom()),
                                            0xFF2563EBu, 1.5f);
                        }
                        break;
                    }
                }
            }
        }

        // Prefetch immediate neighbor page in GPU mode (disabled in Battery Saver).
        if (!cpuMode_ && !isEpub_ && !powerSaver_ && primary + 1 < pageSizes_.size() && !sceneCache_.contains(primary + 1)) {
            requestGpuPage(primary + 1, 1.0, false);
        }
    }

    { NativeProfile::Scope end("DX12::end_frame"); api.end_frame(surface_); }
    if (staleAnnotPreviewBmp && api.destroy_bitmap) {
        api.destroy_bitmap(staleAnnotPreviewBmp);
    }

    if (pendingSharpScene != nullptr && api.request_sharp) {
        NativeProfile::Scope request("DX12::request_sharp");
        lastSharpRequestHr_ = api.request_sharp(surface_, pendingSharpScene, &pendingSharpTx);
        sharpRequested_ = true;
    }

    if (api.take_drawn_tile_backends) {
        const std::uint32_t mask = api.take_drawn_tile_backends(surface_);
        if (mask != 0) {
            const bool usedDx12 = (mask & 2u) != 0u;
            const QString nextLabel = cpuMode_
                                          ? QStringLiteral("CPU")
                                          : (usedDx12 ? QStringLiteral("DX12") : QStringLiteral("D2D"));
            if (nextLabel != backendLabel_) {
                backendLabel_ = nextLabel;
                emit diagnosticsChanged(backendLabel_, adapterName_, isDx12_);
            }
        }
    }

    const int resolvedPage = (!pageSizes_.isEmpty())
                                 ? std::clamp(currentPage_, 0, static_cast<int>(pageSizes_.size()) - 1)
                                 : 0;
    const bool readyForSmoke = drewRealPageContent &&
                               (drewGpuScene || cpuMode_ || isEpub_ || gpuUnsupportedPages_.contains(resolvedPage));
    if (readyForSmoke && !firstFrameEmitted_) {
        firstFrameEmitted_ = true;
        emit firstFrameRendered(
            backendLabel_, adapterName_, isDx12_,
            drewGpuScene, gpuFallbackReasons_.value(resolvedPage));
    }
}

bool Dx12Canvas::viewportToPagePoint(const QPointF& vpPos, int& outPage, QPointF& outPagePt) const {
    const QVector<PageRect> rects = computeLayout();
    for (const PageRect& r : rects) {
        if (vpPos.x() >= r.left && vpPos.x() <= r.left + r.width &&
            vpPos.y() >= r.top && vpPos.y() <= r.top + r.height) {
            outPage = r.index;
            outPagePt = viewportToPage(r, vpPos);
            return true;
        }
    }
    return false;
}

const QVector<PdfLink>& Dx12Canvas::linksForPage(int pageIndex, bool syncFallback) const {
    static const QVector<PdfLink> kEmptyLinks;
    auto it = pageLinksCache_.constFind(pageIndex);
    if (it != pageLinksCache_.cend()) {
        return it.value();
    }
    if (pdfPath_.isEmpty() || pageIndex < 0 || pageIndex >= pageSizes_.size()) {
        return kEmptyLinks;
    }
    if (syncFallback) {
        QVector<PdfLink> loaded = PdfBridge::instance().pageLinks(pdfPath_, pageIndex);
        pendingLinkPages_.remove(pageIndex);
        return pageLinksCache_.insert(pageIndex, std::move(loaded)).value();
    }
    if (!pendingLinkPages_.contains(pageIndex)) {
        pendingLinkPages_.insert(pageIndex);
        const QString path = pdfPath_;
        const int gen = linkLoadGen_;
        QPointer<Dx12Canvas> self(const_cast<Dx12Canvas*>(this));
        QThreadPool::globalInstance()->start([self, path, pageIndex, gen]() {
            QVector<PdfLink> loaded = PdfBridge::instance().pageLinks(path, pageIndex);
            if (!qApp) return;
            QMetaObject::invokeMethod(qApp, [self, path, pageIndex, gen, loaded = std::move(loaded)]() mutable {
                if (!self || self->linkLoadGen_ != gen || self->pdfPath_ != path) {
                    return;
                }
                self->pendingLinkPages_.remove(pageIndex);
                self->pageLinksCache_.insert(pageIndex, std::move(loaded));
            }, Qt::QueuedConnection);
        });
    }
    return kEmptyLinks;
}

bool Dx12Canvas::linkAtViewportPos(const QPointF& vpPos, int& outPage, PdfLink& outLink, bool syncFallback) const {
    int pageIdx = -1;
    QPointF pagePt;
    if (!viewportToPagePoint(vpPos, pageIdx, pagePt)) {
        return false;
    }
    const QVector<PdfLink>& links = linksForPage(pageIdx, syncFallback);
    for (const PdfLink& link : links) {
        if (link.rect.contains(pagePt)) {
            outPage = pageIdx;
            outLink = link;
            return true;
        }
    }
    return false;
}

void Dx12Canvas::invalidatePageAnnotsCache() {
    pageAnnotsCache_.clear();
    pendingAnnotPages_.clear();
    ++annotLoadGen_;
    hoveredAnnotPage_ = -1;
    hoveredAnnotXref_ = -1;
    hoveredAnnotNm_.clear();
    pressedAnnotValid_ = false;
    const bool wasSelected = selectedAnnotValid_;
    selectedAnnotValid_ = false;
    selectedAnnot_ = PdfAnnot{};
    if (wasSelected) {
        emit annotSelectionChanged(false, PdfAnnot{});
    }
    QToolTip::hideText();
}

const QVector<PdfAnnot>& Dx12Canvas::annotsForPage(int pageIndex, bool syncFallback) const {
    static const QVector<PdfAnnot> kEmptyAnnots;
    auto it = pageAnnotsCache_.constFind(pageIndex);
    if (it != pageAnnotsCache_.cend()) {
        return it.value();
    }
    if (pdfPath_.isEmpty() || pageIndex < 0 || pageIndex >= pageSizes_.size()) {
        return kEmptyAnnots;
    }
    if (syncFallback) {
        QVector<PdfAnnot> loaded = PdfBridge::instance().pageAnnots(pdfPath_, pageIndex);
        pendingAnnotPages_.remove(pageIndex);
        return pageAnnotsCache_.insert(pageIndex, std::move(loaded)).value();
    }
    if (!pendingAnnotPages_.contains(pageIndex)) {
        pendingAnnotPages_.insert(pageIndex);
        const QString path = pdfPath_;
        const int gen = annotLoadGen_;
        QPointer<Dx12Canvas> self(const_cast<Dx12Canvas*>(this));
        QThreadPool::globalInstance()->start([self, path, pageIndex, gen]() {
            QVector<PdfAnnot> loaded = PdfBridge::instance().pageAnnots(path, pageIndex);
            if (!qApp) return;
            QMetaObject::invokeMethod(qApp, [self, path, pageIndex, gen, loaded = std::move(loaded)]() mutable {
                if (!self || self->annotLoadGen_ != gen || self->pdfPath_ != path) {
                    return;
                }
                self->pendingAnnotPages_.remove(pageIndex);
                self->pageAnnotsCache_.insert(pageIndex, std::move(loaded));
            }, Qt::QueuedConnection);
        });
    }
    return kEmptyAnnots;
}

bool Dx12Canvas::annotAtViewportPos(const QPointF& vpPos, int& outPage, PdfAnnot& outAnnot, bool syncFallback) const {
    int pageIdx = -1;
    QPointF pagePt;
    if (!viewportToPagePoint(vpPos, pageIdx, pagePt)) {
        return false;
    }
    const QVector<PdfAnnot>& annots = annotsForPage(pageIdx, syncFallback);
    for (int i = annots.size() - 1; i >= 0; --i) {
        const PdfAnnot& a = annots[i];
        if (a.type == QLatin1String("note") && a.rect.adjusted(-5.0, -5.0, 5.0, 5.0).contains(pagePt)) {
            outPage = pageIdx;
            outAnnot = a;
            return true;
        }
    }
    int bestIdx = -1;
    bool bestIsQuad = false;
    double bestArea = 1e18;
    for (int i = annots.size() - 1; i >= 0; --i) {
        const PdfAnnot& a = annots[i];
        if (a.type == QLatin1String("note")) continue;
        bool quadHit = false;
        for (const QRectF& q : a.quads) {
            if (q.adjusted(-2.0, -2.0, 2.0, 2.0).contains(pagePt)) {
                quadHit = true;
                break;
            }
        }
        const bool rectHit = a.rect.adjusted(-5.0, -5.0, 5.0, 5.0).contains(pagePt);
        if (!quadHit && !rectHit) continue;
        const double area = std::max(0.0, a.rect.width()) * std::max(0.0, a.rect.height());
        const bool better = (bestIdx < 0) ||
                            (quadHit && !bestIsQuad) ||
                            (quadHit == bestIsQuad && area < bestArea - 1e-3);
        if (better) {
            bestIdx = i;
            bestIsQuad = quadHit;
            bestArea = area;
        }
    }
    if (bestIdx >= 0) {
        outPage = pageIdx;
        outAnnot = annots[bestIdx];
        return true;
    }
    return false;
}

void Dx12Canvas::updateSelectionTo(const QPointF& vpPos, bool force) {
    if (selectionPage_ < 0 || selectionPage_ >= pageSizes_.size()) return;
    if (!force && selectThrottle_.isValid() && selectThrottle_.elapsed() < 30) {
        return;
    }
    selectThrottle_.restart();

    const QVector<PageRect> rects = computeLayout();
    PageRect pageRect{};
    bool found = false;
    for (const PageRect& r : rects) {
        if (r.index == selectionPage_) {
            pageRect = r;
            found = true;
            break;
        }
    }
    if (!found) return;

    const QPointF rawPt = viewportToPage(pageRect, vpPos);
    const double px = std::clamp(rawPt.x(), 0.0, pageSizes_[selectionPage_].width());
    const double py = std::clamp(rawPt.y(), 0.0, pageSizes_[selectionPage_].height());
    selectEndPage_ = QPointF(px, py);
    const PdfSelection sel = PdfBridge::instance().selectText(
        pdfPath_, selectionPage_, selectAnchorPage_, selectEndPage_);
    selectionRects_ = sel.rects;
    selectedText_ = sel.text;
    emit selectionChanged(selectedText_);
    update();
}

void Dx12Canvas::applyViewState(
    int page, double zoom, double scrollX, double scrollY, bool twoPage, int rotation) {
    if (pageSizes_.isEmpty()) return;
    pendingInitialFitWidth_ = false;
    const int n = pageSizes_.size();
    const int clampedPage = std::clamp(page, 0, n - 1);
    const double clampedZoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    int normRot = rotation % 360;
    if (normRot < 0) normRot += 360;
    normRot = (normRot / 90) * 90;

    if (width() <= 200) {
        pendingViewRestore_ = PendingViewRestore{
            true, clampedPage, clampedZoom, scrollX, scrollY, twoPage, normRot
        };
        currentPage_ = clampedPage;
        twoPageMode_ = twoPage;
        viewRotation_ = normRot;
        zoom_ = clampedZoom;
        return;
    }

    pendingViewRestore_.active = false;
    if (currentPage_ == clampedPage && twoPageMode_ == twoPage && viewRotation_ == normRot &&
        std::fabs(zoom_ - clampedZoom) < 1e-4 &&
        std::fabs(scrollX_ - scrollX) < 0.5 &&
        std::fabs(scrollY_ - scrollY) < 0.5) {
        return;
    }
    const bool rotChanged = (viewRotation_ != normRot);
    twoPageMode_ = twoPage;
    viewRotation_ = normRot;
    zoom_ = clampedZoom;
    currentPage_ = clampedPage;
    if (rotChanged) {
        emit viewRotationChanged(viewRotation_);
    }
    if (!continuousScroll_) {
        scrollX_ = std::max(0.0, scrollX);
        scrollY_ = std::max(0.0, scrollY);
    } else if (scrollX > 0.0 || scrollY > 0.0) {
        scrollX_ = scrollX;
        scrollY_ = scrollY;
    } else {
        goToPage(clampedPage);
        emit zoomChanged(zoom_);
        return;
    }
    clampScroll();
    sharpRequested_ = false;
    emit pageChanged(currentPage_);
    emit zoomChanged(zoom_);
    emitScrollMetrics();
    update();
}

void Dx12Canvas::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (pendingViewRestore_.active && hasDocument() && width() > 200) {
        const auto s = pendingViewRestore_;
        pendingViewRestore_.active = false;
        applyViewState(s.page, s.zoom, s.scrollX, s.scrollY, s.twoPage, s.rotation);
        return;
    }
    if (pendingInitialFitWidth_ && hasDocument() && width() > 200) {
        pendingInitialFitWidth_ = false;
        fitWidth();
        return;
    }
    clampScroll();
    sharpRequested_ = false;
    emitScrollMetrics();
    emit viewportResized();
    update();
}

void Dx12Canvas::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (pendingViewRestore_.active && hasDocument() && width() > 200) {
        const auto s = pendingViewRestore_;
        pendingViewRestore_.active = false;
        applyViewState(s.page, s.zoom, s.scrollX, s.scrollY, s.twoPage, s.rotation);
    } else if (pendingInitialFitWidth_ && hasDocument() && width() > 200) {
        pendingInitialFitWidth_ = false;
        fitWidth();
    }
    ensureSurface();
    emitScrollMetrics();
    update();
}

void Dx12Canvas::hideEvent(QHideEvent* event) {
    settleTimer_.stop();
    panning_ = false;
    selecting_ = false;
    inMotion_ = false;
    sharpRequested_ = false;
    if (service_) {
        service_->cancelGeneration(generation_);
    }
    generation_ = nextCanvasGeneration();
    if (genToken_) {
        genToken_->store(generation_, std::memory_order_relaxed);
    }
    releaseSurfaceResources();
    releaseSurface();
    QWidget::hideEvent(event);
}

bool Dx12Canvas::event(QEvent* event) {
    if (event && event->type() == QEvent::NativeGesture) {
        auto* nge = static_cast<QNativeGestureEvent*>(event);
        if (nge->gestureType() == Qt::ZoomNativeGesture) {
            if (!pageSizes_.isEmpty()) {
                const double factor = std::clamp(1.0 + nge->value(), 0.5, 2.0);
                const QPointF pos = nge->position();
                setZoom(zoom_ * factor, &pos);
                nge->accept();
                return true;
            }
        }
    }
    return QWidget::event(event);
}

void Dx12Canvas::wheelEvent(QWheelEvent* event) {
    NativeProfile::Scope sample("Dx12Canvas::wheelEvent");
    if (pageSizes_.isEmpty()) {
        event->ignore();
        return;
    }
    const QPoint numDeg = event->angleDelta();
    const QPoint pix = event->pixelDelta();
    const double delta = !numDeg.isNull()
                             ? ((numDeg.y() != 0) ? numDeg.y() : numDeg.x())
                             : ((pix.y() != 0) ? pix.y() * 4.0 : pix.x() * 4.0);
    if (event->modifiers() & Qt::ControlModifier) {
        const double factor = std::pow(1.15, delta / 120.0);
        const QPointF pos = event->position();
        setZoom(zoom_ * factor, &pos);
        event->accept();
        return;
    }
    if (event->modifiers() & Qt::AltModifier) {
        const double factor = std::pow(1.01, delta / 120.0);
        const QPointF pos = event->position();
        setZoom(zoom_ * factor, &pos);
        event->accept();
        return;
    }
    if (!pix.isNull() && continuousScroll_) {
        if ((event->modifiers() & Qt::ShiftModifier) && pix.x() == 0) {
            scrollX_ -= pix.y();
        } else {
            scrollX_ -= pix.x();
            scrollY_ -= pix.y();
        }
        clampScroll();
        sharpRequested_ = false;
        markMotion();
        emitScrollMetrics();
        update();
        event->accept();
        return;
    }
    if (event->modifiers() & Qt::ShiftModifier || (numDeg.y() == 0 && numDeg.x() != 0)) {
        scrollX_ -= delta * 0.5;
    } else if (!continuousScroll_) {
        const double maxY = std::max(0.0, totalContentHeight() - static_cast<double>(height()));
        const int step = twoPageMode_ ? 2 : 1;
        if (singlePageWheelTimer_.isValid() && singlePageWheelTimer_.elapsed() > 400) {
            singlePageWheelAccum_ = 0.0;
        }
        if (delta < 0.0 && (maxY <= 0.5 || scrollY_ >= maxY - 0.5)) {
            if (singlePageWheelAccum_ > 0.0) singlePageWheelAccum_ = 0.0;
            singlePageWheelAccum_ += delta;
            if (std::abs(singlePageWheelAccum_) >= 120.0 &&
                (!singlePageWheelTimer_.isValid() || singlePageWheelTimer_.elapsed() >= 140)) {
                singlePageWheelAccum_ = 0.0;
                const int nextIdx = std::min(static_cast<int>(pageSizes_.size()) - 1, currentPage_ + step);
                if (nextIdx != currentPage_) {
                    goToPage(nextIdx);
                    singlePageWheelTimer_.restart();
                }
            }
            event->accept();
            return;
        }
        if (delta > 0.0 && (maxY <= 0.5 || scrollY_ <= 0.5)) {
            if (singlePageWheelAccum_ < 0.0) singlePageWheelAccum_ = 0.0;
            singlePageWheelAccum_ += delta;
            if (std::abs(singlePageWheelAccum_) >= 120.0 &&
                (!singlePageWheelTimer_.isValid() || singlePageWheelTimer_.elapsed() >= 140)) {
                singlePageWheelAccum_ = 0.0;
                const int prevIdx = std::max(0, currentPage_ - step);
                if (prevIdx != currentPage_) {
                    goToPage(prevIdx);
                    const double newMaxY = std::max(0.0, totalContentHeight() - static_cast<double>(height()));
                    if (newMaxY > 0.5) {
                        scrollY_ = newMaxY;
                        clampScroll();
                        emitScrollMetrics();
                        update();
                    }
                    singlePageWheelTimer_.restart();
                }
            }
            event->accept();
            return;
        }
        singlePageWheelAccum_ = 0.0;
        scrollY_ -= delta * 0.6;
    } else {
        scrollY_ -= delta * 0.6;
    }
    clampScroll();
    sharpRequested_ = false;
    markMotion();
    emitScrollMetrics();
    update();
    event->accept();
}

void Dx12Canvas::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (event->button() == Qt::BackButton) {
        emit navigateBackRequested();
        event->accept();
        return;
    }
    if (event->button() == Qt::ForwardButton) {
        emit navigateForwardRequested();
        event->accept();
        return;
    }
    if (notePlacementMode_ && event->button() == Qt::LeftButton) {
        int pageIdx = -1;
        QPointF pagePt;
        if (viewportToPagePoint(event->position(), pageIdx, pagePt)) {
            setNotePlacementMode(false);
            emit notePlaceRequested(pageIdx, pagePt);
        }
        event->accept();
        return;
    }
    if (editOverlayMode_ != EditOverlayMode::None && event->button() == Qt::LeftButton) {
        int pageIdx = -1;
        QPointF pagePt;
        if (viewportToPagePoint(event->position(), pageIdx, pagePt)) {
            if (editOverlayMode_ == EditOverlayMode::ClickText) {
                emit editClickTextRequested(pageIdx, pagePt);
            } else if (editOverlayMode_ == EditOverlayMode::AddText) {
                emit editAddTextRequested(pageIdx, pagePt);
            } else if (editOverlayMode_ == EditOverlayMode::DragCrop) {
                cropDragging_ = true;
                cropDragPage_ = pageIdx;
                cropStartPagePt_ = pagePt;
                cropCurrentPagePt_ = pagePt;
                update();
            } else if (editOverlayMode_ == EditOverlayMode::DragRedact) {
                redactDragging_ = true;
                redactDragPage_ = pageIdx;
                redactStartPagePt_ = pagePt;
                redactCurrentPagePt_ = pagePt;
                update();
            } else if (editOverlayMode_ == EditOverlayMode::DrawAnnotRect ||
                       editOverlayMode_ == EditOverlayMode::DrawAnnotArrow ||
                       editOverlayMode_ == EditOverlayMode::DrawAnnotInk) {
                annotDrawing_ = true;
                annotDrawPage_ = pageIdx;
                annotDrawStartPt_ = pagePt;
                annotDrawCurPt_ = pagePt;
                annotInkPts_.clear();
                if (editOverlayMode_ == EditOverlayMode::DrawAnnotInk) {
                    annotInkPts_.append(pagePt);
                }
                update();
            } else if (editOverlayMode_ == EditOverlayMode::PlaceStamp) {
                stampDragging_ = true;
                stampDragFreeform_ = (event->modifiers() & Qt::ShiftModifier) != 0;
                stampDragPage_ = pageIdx;
                stampStartPagePt_ = pagePt;
                stampCurrentPagePt_ = pagePt;
                stampHoverPage_ = pageIdx;
                stampHoverPagePt_ = pagePt;
                update();
            } else if (editOverlayMode_ == EditOverlayMode::ArrangeObjects && pageIdx != editorObjectsPage_) {
                currentPage_ = pageIdx;
                emit pageChanged(currentPage_);
                update();
            } else if (editOverlayMode_ == EditOverlayMode::ArrangeObjects && pageIdx == editorObjectsPage_) {
                const double handleTol = 7.0 / std::max(0.1, zoom_);
                int hitMode = 0;
                int hitIdx = -1;
                // Check selected object's 8 resize handles first.
                for (int i = editorObjects_.size() - 1; i >= 0; --i) {
                    if (editorObjects_[i].id != selectedObjectId_) continue;
                    const int h = hitTestObjectHandle(editorObjects_[i].rect, pagePt, handleTol);
                    if (h > 0) {
                        hitIdx = i;
                        hitMode = h;
                    }
                    break;
                }
                if (hitIdx < 0) {
                    for (int i = editorObjects_.size() - 1; i >= 0; --i) {
                        if (editorObjects_[i].rect.adjusted(-2, -2, 2, 2).contains(pagePt)) {
                            hitIdx = i;
                            hitMode = 1;
                            break;
                        }
                    }
                }
                if (hitIdx >= 0) {
                    selectedObjectId_ = editorObjects_[hitIdx].id;
                    objDragMode_ = hitMode;
                    objDragStartPt_ = pagePt;
                    objDragOrigRect_ = editorObjects_[hitIdx].rect;
                    objDragCurRect_ = objDragOrigRect_;
                    snapGuides_.clear();
                    emit objectSelected(pageIdx, editorObjects_[hitIdx]);
                } else {
                    selectedObjectId_.clear();
                    objDragMode_ = 0;
                    snapGuides_.clear();
                    emit objectSelected(pageIdx, CanvasEditorObject{});
                }
                update();
            }
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && editOverlayMode_ == EditOverlayMode::None &&
        !notePlacementMode_ && formEditable_ && !spacePressed_ && toolMode_ != ToolMode::HandPan &&
        !(event->modifiers() & Qt::ControlModifier)) {
        int pageIdx = -1;
        QPointF pagePt;
        if (viewportToPagePoint(event->position(), pageIdx, pagePt)) {
            const auto it = formWidgetsByPage_.constFind(pageIdx);
            if (it != formWidgetsByPage_.constEnd()) {
                for (const PdfFormWidget& fw : it.value()) {
                    if (!fw.readonly && fw.rect.adjusted(-1.5, -1.5, 1.5, 1.5).contains(pagePt)) {
                        pressedWidgetValid_ = true;
                        pressedWidget_ = fw;
                        pressedWidgetVp_ = event->position();
                        event->accept();
                        return;
                    }
                }
            }
        }
    }
    if (event->button() == Qt::LeftButton && editOverlayMode_ == EditOverlayMode::None &&
        !notePlacementMode_ && !spacePressed_ && !(event->modifiers() & Qt::ControlModifier) &&
        hasDocument()) {
        int ap = -1;
        PdfAnnot annot;
        if (annotAtViewportPos(event->position(), ap, annot, false) &&
            annot.type == QLatin1String("note")) {
            pressedAnnotValid_ = true;
            pressedAnnot_ = annot;
            pressedAnnotVp_ = event->position();
            event->accept();
            return;
        }
    }
    const bool linkActive = (event->button() == Qt::LeftButton) &&
                            ((toolMode_ == ToolMode::HandPan) || (event->modifiers() & Qt::ControlModifier));
    if (linkActive) {
        int lp = -1;
        PdfLink link;
        if (linkAtViewportPos(event->position(), lp, link, true)) {
            lastPanPos_ = event->position();
            if (event->modifiers() & Qt::ControlModifier) {
                emit linkActivated(link);
                event->accept();
                return;
            }
        }
    }
    const bool wantsPan = (event->button() == Qt::MiddleButton) ||
                          (event->button() == Qt::LeftButton &&
                           (toolMode_ == ToolMode::HandPan || spacePressed_));
    if (wantsPan) {
        panning_ = true;
        lastPanPos_ = event->position();
        selectAnchorVp_ = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && toolMode_ == ToolMode::TextSelect) {
        int pageIdx = -1;
        QPointF pagePt;
        if (viewportToPagePoint(event->position(), pageIdx, pagePt)) {
            selecting_ = true;
            selectionPage_ = pageIdx;
            selectAnchorPage_ = pagePt;
            selectEndPage_ = pagePt;
            selectAnchorVp_ = event->position();
            selectionRects_.clear();
            selectedText_.clear();
            selectThrottle_.invalidate();
            emit selectionChanged(QString());
            update();
        } else {
            clearSelection();
        }
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void Dx12Canvas::mouseMoveEvent(QMouseEvent* event) {
    emit cursorViewportMoved(event->position());
    if (editOverlayMode_ == EditOverlayMode::ArrangeObjects && objDragMode_ != 0 && editorObjectsPage_ >= 0) {
        for (const PageRect& r : computeLayout()) {
            if (r.index != editorObjectsPage_) continue;
            const QPointF p = viewportToPage(r, event->position());
            double dx = p.x() - objDragStartPt_.x();
            double dy = p.y() - objDragStartPt_.y();
            if (objDragMode_ == 1 && (event->modifiers() & Qt::ShiftModifier)) {
                if (std::fabs(dx) >= std::fabs(dy)) dy = 0.0;
                else dx = 0.0;
            }
            QRectF next = objDragOrigRect_;
            const bool keepAspect = objectAspectLocked_ || ((event->modifiers() & Qt::ShiftModifier) != 0);
            const double origRatio = objDragOrigRect_.width() / std::max(1.0, objDragOrigRect_.height());
            if (objDragMode_ == 1) {
                next.translate(dx, dy);
            } else if (objDragMode_ >= 2 && objDragMode_ <= 5) {
                double nw = objDragOrigRect_.width();
                double nh = objDragOrigRect_.height();
                if (objDragMode_ == 2) { nw -= dx; nh -= dy; }
                else if (objDragMode_ == 3) { nw += dx; nh -= dy; }
                else if (objDragMode_ == 4) { nw -= dx; nh += dy; }
                else if (objDragMode_ == 5) { nw += dx; nh += dy; }
                nw = std::max(4.0, nw);
                nh = std::max(4.0, nh);
                if (keepAspect && origRatio > 0.01) {
                    if (std::fabs(dx) >= std::fabs(dy)) {
                        nh = std::max(4.0, nw / origRatio);
                    } else {
                        nw = std::max(4.0, nh * origRatio);
                    }
                }
                if (objDragMode_ == 2) next = QRectF(objDragOrigRect_.right() - nw, objDragOrigRect_.bottom() - nh, nw, nh);
                else if (objDragMode_ == 3) next = QRectF(objDragOrigRect_.left(), objDragOrigRect_.bottom() - nh, nw, nh);
                else if (objDragMode_ == 4) next = QRectF(objDragOrigRect_.right() - nw, objDragOrigRect_.top(), nw, nh);
                else next = QRectF(objDragOrigRect_.left(), objDragOrigRect_.top(), nw, nh);
            } else if (objDragMode_ == 6) {
                next.setTop(std::min(next.bottom() - 4.0, next.top() + dy));
            } else if (objDragMode_ == 7) {
                next.setBottom(std::max(next.top() + 4.0, next.bottom() + dy));
            } else if (objDragMode_ == 8) {
                next.setLeft(std::min(next.right() - 4.0, next.left() + dx));
            } else if (objDragMode_ == 9) {
                next.setRight(std::max(next.left() + 4.0, next.right() + dx));
            }
            snapGuides_.clear();
            const bool snapActive = objectSnapping_ && !(event->modifiers() & Qt::ControlModifier);
            const double tol = 6.0 / std::max(0.1, zoom_);
            const QSizeF ps = pageSize(editorObjectsPage_);
            QVector<double> vTargets = {0.0, ps.width() * 0.5, ps.width()};
            QVector<double> hTargets = {0.0, ps.height() * 0.5, ps.height()};
            for (const auto& o : editorObjects_) {
                if (o.id == selectedObjectId_) continue;
                vTargets << o.rect.left() << o.rect.center().x() << o.rect.right();
                hTargets << o.rect.top() << o.rect.center().y() << o.rect.bottom();
            }
            if (objDragMode_ == 1) {
                double bestDx = tol + 1.0, snapX = 0.0, guideX = 0.0;
                double bestDy = tol + 1.0, snapY = 0.0, guideY = 0.0;
                for (const double srcX : {next.left(), next.center().x(), next.right()}) {
                    for (const double t : vTargets) {
                        const double d = t - srcX;
                        if (std::fabs(d) <= tol && std::fabs(d) < std::fabs(bestDx)) {
                            bestDx = d; snapX = d; guideX = t;
                        }
                    }
                }
                for (const double srcY : {next.top(), next.center().y(), next.bottom()}) {
                    for (const double t : hTargets) {
                        const double d = t - srcY;
                        if (std::fabs(d) <= tol && std::fabs(d) < std::fabs(bestDy)) {
                            bestDy = d; snapY = d; guideY = t;
                        }
                    }
                }
                if (std::fabs(bestDx) <= tol) {
                    if (snapActive) next.translate(snapX, 0.0);
                    snapGuides_.append({true, guideX});
                }
                if (std::fabs(bestDy) <= tol) {
                    if (snapActive) next.translate(0.0, snapY);
                    snapGuides_.append({false, guideY});
                }
            }
            objDragCurRect_ = next;
            update();
            break;
        }
        event->accept();
        return;
    }
    if (editOverlayMode_ == EditOverlayMode::ArrangeObjects && objDragMode_ == 0 && !panning_ && !selecting_) {
        QString nextHoverId;
        int nextHandle = 0;
        int pageIdx = -1;
        QPointF pagePt;
        if (viewportToPagePoint(event->position(), pageIdx, pagePt) && pageIdx == editorObjectsPage_) {
            const double handleTol = 7.0 / std::max(0.1, zoom_);
            for (int i = editorObjects_.size() - 1; i >= 0; --i) {
                if (editorObjects_[i].id != selectedObjectId_) continue;
                const int h = hitTestObjectHandle(editorObjects_[i].rect, pagePt, handleTol);
                if (h > 0) {
                    nextHoverId = editorObjects_[i].id;
                    nextHandle = h;
                }
                break;
            }
            if (nextHandle == 0) {
                for (int i = editorObjects_.size() - 1; i >= 0; --i) {
                    if (editorObjects_[i].rect.adjusted(-2, -2, 2, 2).contains(pagePt)) {
                        nextHoverId = editorObjects_[i].id;
                        nextHandle = 1;
                        break;
                    }
                }
            }
        }
        if (nextHoverId != hoveredObjectId_ || nextHandle != hoveredObjHandle_) {
            hoveredObjectId_ = nextHoverId;
            hoveredObjHandle_ = nextHandle;
            if (nextHandle == 2 || nextHandle == 5) setCursor(Qt::SizeFDiagCursor);
            else if (nextHandle == 3 || nextHandle == 4) setCursor(Qt::SizeBDiagCursor);
            else if (nextHandle == 6 || nextHandle == 7) setCursor(Qt::SizeVerCursor);
            else if (nextHandle == 8 || nextHandle == 9) setCursor(Qt::SizeHorCursor);
            else if (nextHandle == 1) setCursor(Qt::SizeAllCursor);
            else setCursor(Qt::ArrowCursor);
            update();
        }
        event->accept();
        return;
    }
    if (editOverlayMode_ == EditOverlayMode::PlaceStamp) {
        if (stampDragging_ && stampDragPage_ >= 0) {
            stampDragFreeform_ = (event->modifiers() & Qt::ShiftModifier) != 0;
            for (const PageRect& r : computeLayout()) {
                if (r.index != stampDragPage_) continue;
                const QPointF p = viewportToPage(r, event->position());
                const QSizeF ps = pageSize(stampDragPage_);
                stampCurrentPagePt_ = QPointF(
                    std::clamp(p.x(), 0.0, ps.width()),
                    std::clamp(p.y(), 0.0, ps.height()));
                update();
                break;
            }
        } else {
            int pageIdx = -1;
            QPointF pagePt;
            if (viewportToPagePoint(event->position(), pageIdx, pagePt)) {
                stampHoverPage_ = pageIdx;
                stampHoverPagePt_ = pagePt;
            } else {
                stampHoverPage_ = -1;
            }
            update();
        }
        event->accept();
        return;
    }
    if (cropDragging_ && cropDragPage_ >= 0) {
        for (const PageRect& r : computeLayout()) {
            if (r.index != cropDragPage_) continue;
            const QPointF p = viewportToPage(r, event->position());
            const QSizeF ps = pageSize(cropDragPage_);
            cropCurrentPagePt_ = QPointF(
                std::clamp(p.x(), 0.0, ps.width()),
                std::clamp(p.y(), 0.0, ps.height()));
            update();
            break;
        }
        event->accept();
        return;
    }
    if (redactDragging_ && redactDragPage_ >= 0) {
        for (const PageRect& r : computeLayout()) {
            if (r.index != redactDragPage_) continue;
            const QPointF p = viewportToPage(r, event->position());
            const QSizeF ps = pageSize(redactDragPage_);
            redactCurrentPagePt_ = QPointF(
                std::clamp(p.x(), 0.0, ps.width()),
                std::clamp(p.y(), 0.0, ps.height()));
            update();
            break;
        }
        event->accept();
        return;
    }
    if (annotDrawing_ && annotDrawPage_ >= 0) {
        for (const PageRect& r : computeLayout()) {
            if (r.index != annotDrawPage_) continue;
            const QPointF p = viewportToPage(r, event->position());
            const QSizeF ps = pageSize(annotDrawPage_);
            const QPointF clamped(std::clamp(p.x(), 0.0, ps.width()),
                                  std::clamp(p.y(), 0.0, ps.height()));
            annotDrawCurPt_ = clamped;
            if (editOverlayMode_ == EditOverlayMode::DrawAnnotInk) {
                if (annotInkPts_.isEmpty() ||
                    std::hypot(clamped.x() - annotInkPts_.last().x(),
                               clamped.y() - annotInkPts_.last().y()) >= 0.75) {
                    annotInkPts_.append(clamped);
                }
            }
            update();
            break;
        }
        event->accept();
        return;
    }
    if (panning_) {
        const QPointF delta = event->position() - lastPanPos_;
        lastPanPos_ = event->position();
        scrollX_ -= delta.x();
        scrollY_ -= delta.y();
        clampScroll();
        sharpRequested_ = false;
        markMotion();
        emitScrollMetrics();
        update();
        event->accept();
        return;
    }
    if (selecting_) {
        if ((event->position() - selectAnchorVp_).manhattanLength() >= 4.0) {
            updateSelectionTo(event->position(), false);
        }
        event->accept();
        return;
    }
    if (!notePlacementMode_ && editOverlayMode_ == EditOverlayMode::None && formEditable_ &&
        !formWidgetsByPage_.isEmpty() && !panning_ && !selecting_) {
        int pageIdx = -1;
        QPointF pagePt;
        int hitPage = -1;
        int hitXref = -1;
        QString hitType;
        if (viewportToPagePoint(event->position(), pageIdx, pagePt)) {
            const auto it = formWidgetsByPage_.constFind(pageIdx);
            if (it != formWidgetsByPage_.constEnd()) {
                for (const PdfFormWidget& fw : it.value()) {
                    if (!fw.readonly && fw.rect.adjusted(-1.5, -1.5, 1.5, 1.5).contains(pagePt)) {
                        hitPage = pageIdx;
                        hitXref = fw.xref;
                        hitType = fw.type;
                        break;
                    }
                }
            }
        }
        if (hitPage != hoveredWidgetPage_ || hitXref != hoveredWidgetXref_) {
            hoveredWidgetPage_ = hitPage;
            hoveredWidgetXref_ = hitXref;
            if (hitPage >= 0) {
                setCursor(hitType == QLatin1String("text") ? Qt::IBeamCursor : Qt::PointingHandCursor);
            } else {
                updateDefaultCursor();
            }
            update();
        }
    }
    if (!notePlacementMode_ && editOverlayMode_ == EditOverlayMode::None && !panning_ && !selecting_ && hasDocument()) {
        int ap = -1;
        PdfAnnot annot;
        const bool overAnnot = annotAtViewportPos(event->position(), ap, annot, false) &&
                               (annot.type == QLatin1String("note") || !annot.contents.trimmed().isEmpty());
        if (overAnnot) {
            const bool annotChanged =
                (hoveredAnnotPage_ != ap || hoveredAnnotXref_ != annot.xref || hoveredAnnotNm_ != annot.nm);
            if (annotChanged) {
                hoveredAnnotPage_ = ap;
                hoveredAnnotXref_ = annot.xref;
                hoveredAnnotNm_ = annot.nm;
                if (annot.type == QLatin1String("note") && hoveredWidgetPage_ < 0 && hoveredLinkPage_ < 0) {
                    setCursor(Qt::PointingHandCursor);
                } else if (hoveredWidgetPage_ < 0 && hoveredLinkPage_ < 0) {
                    updateDefaultCursor();
                }
            }
            if (annotChanged || !QToolTip::isVisible()) {
                QString tip = annot.contents.trimmed();
                if (tip.isEmpty()) {
                    tip = trKo("메모 (클릭하여 보기/편집)");
                }
                if (!annot.author.trimmed().isEmpty()) {
                    tip = annot.author.trimmed() + QStringLiteral("\n") + tip;
                }
                const QRect annotVpRect = pageRectToCanvasRect(ap, annot.rect).adjusted(-6, -6, 6, 6);
                const QPoint anchor = annotVpRect.isValid()
                    ? mapToGlobal(QPoint(annotVpRect.right(), annotVpRect.top()))
                    : event->globalPosition().toPoint();
                QToolTip::showText(anchor, tip, this, annotVpRect);
            }
        } else if (hoveredAnnotPage_ >= 0) {
            hoveredAnnotPage_ = -1;
            hoveredAnnotXref_ = -1;
            hoveredAnnotNm_.clear();
            QToolTip::hideText();
            if (hoveredWidgetPage_ < 0 && hoveredLinkPage_ < 0) {
                updateDefaultCursor();
            }
        }
    }
    if (!notePlacementMode_ && editOverlayMode_ == EditOverlayMode::None && hasDocument()) {
        const bool canFollow = (toolMode_ == ToolMode::HandPan) ||
                               (event->modifiers() & Qt::ControlModifier);
        int lp = -1;
        PdfLink link;
        if (canFollow && linkAtViewportPos(event->position(), lp, link)) {
            if (hoveredLinkPage_ != lp || hoveredLinkRect_ != link.rect) {
                hoveredLinkPage_ = lp;
                hoveredLinkRect_ = link.rect;
                setCursor(Qt::PointingHandCursor);
                const QString hint = link.external
                                         ? link.uri
                                         : (link.targetPage >= 0
                                                ? trKo("페이지 %1로 이동").arg(link.targetPage + 1)
                                                : link.uri);
                emit statusMessage(hint);
                update();
            }
        } else if (hoveredLinkPage_ >= 0) {
            hoveredLinkPage_ = -1;
            hoveredLinkRect_ = QRectF();
            updateDefaultCursor();
            update();
        }
    }
    QWidget::mouseMoveEvent(event);
}

void Dx12Canvas::mouseReleaseEvent(QMouseEvent* event) {
    if (objDragMode_ != 0 && event->button() == Qt::LeftButton) {
        objDragMode_ = 0;
        snapGuides_.clear();
        const QRectF finalRect = objDragCurRect_.normalized();
        if (!selectedObjectId_.isEmpty() && finalRect != objDragOrigRect_ &&
            finalRect.width() >= 2.0 && finalRect.height() >= 2.0) {
            emit objectGeometryCommitted(editorObjectsPage_, selectedObjectId_, finalRect);
        }
        update();
        event->accept();
        return;
    }
    if (stampDragging_ && event->button() == Qt::LeftButton) {
        stampDragging_ = false;
        const int page = stampDragPage_;
        stampDragPage_ = -1;
        if (page >= 0 && page < pageSizes_.size() && !stampPreviewImg_.isNull()) {
            const QSizeF ps = pageSize(page);
            const double aspect = (stampPreviewImg_.height() > 0)
                                      ? (static_cast<double>(stampPreviewImg_.width()) / stampPreviewImg_.height())
                                      : 1.0;
            double dx = stampCurrentPagePt_.x() - stampStartPagePt_.x();
            double dy = stampCurrentPagePt_.y() - stampStartPagePt_.y();
            if (!stampDragFreeform_ && aspect > 0.05) {
                const double sx = (dx < 0.0) ? -1.0 : 1.0;
                const double sy = (dy < 0.0) ? -1.0 : 1.0;
                const double adx = std::fabs(dx);
                const double ady = std::fabs(dy);
                if (adx / aspect >= ady) {
                    dy = sy * (adx / aspect);
                } else {
                    dx = sx * (ady * aspect);
                }
            }
            QRectF pr = QRectF(stampStartPagePt_, QPointF(stampStartPagePt_.x() + dx, stampStartPagePt_.y() + dy)).normalized();
            if (pr.width() < 8.0 || pr.height() < 8.0) {
                const double defW = (aspect > 1.35) ? 130.0 : 72.0;
                const double defH = defW / std::max(0.05, aspect);
                const double x0 = std::clamp(stampStartPagePt_.x() - defW * 0.5, 0.0, std::max(0.0, ps.width() - defW));
                const double y0 = std::clamp(stampStartPagePt_.y() - defH * 0.5, 0.0, std::max(0.0, ps.height() - defH));
                pr = QRectF(x0, y0, std::min(defW, ps.width()), std::min(defH, ps.height()));
            } else {
                const double x0 = std::clamp(pr.left(), 0.0, ps.width());
                const double y0 = std::clamp(pr.top(), 0.0, ps.height());
                const double x1 = std::clamp(pr.right(), 0.0, ps.width());
                const double y1 = std::clamp(pr.bottom(), 0.0, ps.height());
                pr = QRectF(QPointF(x0, y0), QPointF(x1, y1)).normalized();
            }
            if (pr.width() >= 2.0 && pr.height() >= 2.0) {
                emit stampRectSelected(page, pr);
            }
            setEditOverlayMode(EditOverlayMode::None);
        } else {
            setEditOverlayMode(EditOverlayMode::None);
        }
        event->accept();
        return;
    }
    if (pressedAnnotValid_ && event->button() == Qt::LeftButton) {
        const PdfAnnot annot = pressedAnnot_;
        const bool shortClick = (event->position() - pressedAnnotVp_).manhattanLength() < 4.0;
        pressedAnnotValid_ = false;
        if (shortClick) {
            const bool wasSameNote =
                selectedAnnotValid_ &&
                selectedAnnot_.pageIndex == annot.pageIndex &&
                ((!annot.nm.isEmpty() && selectedAnnot_.nm == annot.nm) ||
                 (annot.nm.isEmpty() && selectedAnnot_.xref == annot.xref));
            selectAnnotation(annot);
            setFocus();
            if (wasSameNote) {
                emit noteAnnotClicked(annot);
            }
        }
        event->accept();
        return;
    }
    if (pressedWidgetValid_ && event->button() == Qt::LeftButton) {
        const PdfFormWidget fw = pressedWidget_;
        const bool shortClick = (event->position() - pressedWidgetVp_).manhattanLength() < 4.0;
        pressedWidgetValid_ = false;
        if (shortClick) {
            QRect globalRect(mapToGlobal(event->position().toPoint()), QSize(180, 28));
            for (const PageRect& r : computeLayout()) {
                if (r.index != fw.pageIndex) continue;
                const QRectF vr = pageRectToViewport(r, fw.rect);
                globalRect = QRect(mapToGlobal(vr.topLeft().toPoint()),
                                   QSize(std::max(24, static_cast<int>(std::lround(vr.width()))),
                                         std::max(20, static_cast<int>(std::lround(vr.height())))));
                break;
            }
            emit formWidgetClicked(fw, globalRect);
        }
        event->accept();
        return;
    }
    if (cropDragging_ && event->button() == Qt::LeftButton) {
        cropDragging_ = false;
        const int page = cropDragPage_;
        cropDragPage_ = -1;
        if (page >= 0 && page < pageSizes_.size()) {
            const QSizeF ps = pageSize(page);
            const QRectF crop = QRectF(cropStartPagePt_, cropCurrentPagePt_).normalized();
            if (ps.width() > 1.0 && ps.height() > 1.0) {
                const double x0 = std::clamp(crop.left() / ps.width(), 0.0, 1.0);
                const double y0 = std::clamp(crop.top() / ps.height(), 0.0, 1.0);
                const double x1 = std::clamp(crop.right() / ps.width(), 0.0, 1.0);
                const double y1 = std::clamp(crop.bottom() / ps.height(), 0.0, 1.0);
                if ((x1 - x0) >= 0.03 && (y1 - y0) >= 0.03) {
                    emit editCropRectSelected(page, QRectF(x0, y0, x1 - x0, y1 - y0));
                }
            }
        }
        update();
        event->accept();
        return;
    }
    if (redactDragging_ && event->button() == Qt::LeftButton) {
        redactDragging_ = false;
        const int page = redactDragPage_;
        redactDragPage_ = -1;
        if (page >= 0 && page < pageSizes_.size()) {
            const QSizeF ps = pageSize(page);
            const QRectF rr = QRectF(redactStartPagePt_, redactCurrentPagePt_).normalized()
                                  .intersected(QRectF(0.0, 0.0, ps.width(), ps.height()));
            if (rr.width() >= 4.0 && rr.height() >= 4.0) {
                emit editRedactRectSelected(page, rr);
            }
        }
        update();
        event->accept();
        return;
    }
    if (annotDrawing_ && event->button() == Qt::LeftButton) {
        annotDrawing_ = false;
        const int page = annotDrawPage_;
        annotDrawPage_ = -1;
        const QPointF p0 = annotDrawStartPt_;
        const QPointF p1 = annotDrawCurPt_;
        const QVector<QPointF> inkPts = annotInkPts_;
        annotInkPts_.clear();
        if (page >= 0) {
            if (editOverlayMode_ == EditOverlayMode::DrawAnnotRect) {
                const QRectF rr = QRectF(p0, p1).normalized();
                if (rr.width() >= 4.0 && rr.height() >= 4.0) {
                    emit annotRectDrawn(page, rr);
                }
            } else if (editOverlayMode_ == EditOverlayMode::DrawAnnotArrow) {
                if (std::hypot(p1.x() - p0.x(), p1.y() - p0.y()) >= 6.0) {
                    emit annotArrowDrawn(page, p0, p1);
                }
            } else if (editOverlayMode_ == EditOverlayMode::DrawAnnotInk) {
                QVector<QPointF> finalPts = inkPts;
                if (!finalPts.isEmpty()) {
                    for (const PageRect& r : computeLayout()) {
                        if (r.index != page) continue;
                        const QPointF p = viewportToPage(r, event->position());
                        const QSizeF ps = pageSize(page);
                        const QPointF clamped(std::clamp(p.x(), 0.0, ps.width()),
                                              std::clamp(p.y(), 0.0, ps.height()));
                        if (std::hypot(clamped.x() - finalPts.last().x(),
                                       clamped.y() - finalPts.last().y()) >= 0.1) {
                            finalPts.append(clamped);
                        }
                        break;
                    }
                }
                if (finalPts.size() >= 2) {
                    emit annotInkDrawn(page, finalPts);
                }
            }
        }
        update();
        event->accept();
        return;
    }
    if (panning_ && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        panning_ = false;
        const bool shortClick = (event->button() == Qt::LeftButton) &&
                                ((event->position() - selectAnchorVp_).manhattanLength() < 4.0);
        if (shortClick && toolMode_ == ToolMode::HandPan) {
            int lp = -1;
            PdfLink link;
            if (linkAtViewportPos(event->position(), lp, link, true)) {
                emit linkActivated(link);
            } else if (editOverlayMode_ == EditOverlayMode::None && !notePlacementMode_ && hasDocument()) {
                int ap = -1;
                PdfAnnot annot;
                if (annotAtViewportPos(event->position(), ap, annot, true) &&
                    (annot.xref > 0 || !annot.nm.isEmpty())) {
                    selectAnnotation(annot);
                    setFocus();
                } else {
                    clearSelectedAnnotation();
                    clearActiveAnnotationHighlight();
                }
            }
        }
        updateDefaultCursor();
        event->accept();
        return;
    }
    if (selecting_ && event->button() == Qt::LeftButton) {
        selecting_ = false;
        if ((event->position() - selectAnchorVp_).manhattanLength() < 4.0) {
            clearSelection();
            if (editOverlayMode_ == EditOverlayMode::None && !notePlacementMode_ && hasDocument()) {
                int ap = -1;
                PdfAnnot annot;
                if (annotAtViewportPos(event->position(), ap, annot, true) &&
                    (annot.xref > 0 || !annot.nm.isEmpty())) {
                    selectAnnotation(annot);
                    setFocus();
                } else {
                    clearSelectedAnnotation();
                    clearActiveAnnotationHighlight();
                }
            }
        } else {
            updateSelectionTo(event->position(), true);
        }
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void Dx12Canvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && !notePlacementMode_ && hasDocument()) {
        int pageIdx = -1;
        QPointF pagePt;
        if (viewportToPagePoint(event->position(), pageIdx, pagePt)) {
            if (editOverlayMode_ == EditOverlayMode::ArrangeObjects && pageIdx == editorObjectsPage_) {
                for (int i = editorObjects_.size() - 1; i >= 0; --i) {
                    if (editorObjects_[i].kind == QLatin1String("image") &&
                        editorObjects_[i].rect.adjusted(-2, -2, 2, 2).contains(pagePt)) {
                        selectedObjectId_ = editorObjects_[i].id;
                        emit objectSelected(pageIdx, editorObjects_[i]);
                        emit objectReplaceImageRequested(pageIdx, editorObjects_[i].id);
                        event->accept();
                        return;
                    }
                }
            }
            if (editorDoubleClickText_ &&
                (editOverlayMode_ == EditOverlayMode::None || editOverlayMode_ == EditOverlayMode::ClickText)) {
                emit editDoubleClickTextRequested(pageIdx, pagePt);
                event->accept();
                return;
            }
            if (editOverlayMode_ == EditOverlayMode::None) {
                int ap = -1;
                PdfAnnot annot;
                if (annotAtViewportPos(event->position(), ap, annot, true) &&
                    annot.type == QLatin1String("note")) {
                    selectAnnotation(annot);
                    emit noteAnnotClicked(annot);
                    event->accept();
                    return;
                }
            }
            const PdfWordHit hit = PdfBridge::instance().wordAt(pdfPath_, pageIdx, pagePt);
            if (!hit.text.isEmpty() && hit.rect.isValid()) {
                selectionPage_ = pageIdx;
                selectAnchorPage_ = hit.rect.topLeft();
                selectEndPage_ = hit.rect.bottomRight();
                selectionRects_ = {hit.rect};
                selectedText_ = hit.text;
                emit selectionChanged(selectedText_);
                update();
                event->accept();
                return;
            }
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void Dx12Canvas::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);
    if (presentationMode_) {
        connect(menu.addAction(fluentIcon(QStringLiteral("presentation")), trKo("프레젠테이션 종료 (Esc)")),
                &QAction::triggered, this, &Dx12Canvas::exitPresentationRequested);
        menu.addSeparator();
    }
    if (hasDocument()) {
        int ap = -1;
        PdfAnnot annot;
        if (annotAtViewportPos(event->pos(), ap, annot, true) && annot.xref > 0) {
            selectAnnotation(annot);
            const bool canEditComment =
                annot.type == QLatin1String("note") ||
                annot.type == QLatin1String("highlight") ||
                annot.type == QLatin1String("underline") ||
                annot.type == QLatin1String("strikeout") ||
                annot.type == QLatin1String("squiggly") ||
                annot.type == QLatin1String("square") ||
                annot.type == QLatin1String("circle") ||
                annot.type == QLatin1String("line") ||
                annot.type == QLatin1String("ink");
            if (canEditComment) {
                connect(menu.addAction(fluentIcon(QStringLiteral("edit_text")), trKo("메모 편집...")),
                        &QAction::triggered, this, [this, annot]() {
                    emit annotEditRequested(annot);
                });
            }
            connect(menu.addAction(fluentIcon(QStringLiteral("delete")), trKo("주석 삭제")),
                    &QAction::triggered, this, [this, annot]() {
                emit annotDeleteRequested(annot);
            });
            menu.addSeparator();
        }
    }
    QAction* copyAct = menu.addAction(fluentIcon(QStringLiteral("copy")), trKo("복사 (Ctrl+C)"));
    copyAct->setEnabled(!selectedText_.isEmpty());
    connect(copyAct, &QAction::triggered, this, &Dx12Canvas::copySelection);
    QAction* orderedCopyAct = menu.addAction(fluentIcon(QStringLiteral("copy")), trKo("읽기 순서로 복사 (Ctrl+Shift+C)"));
    orderedCopyAct->setEnabled(!selectedText_.isEmpty());
    connect(orderedCopyAct, &QAction::triggered, this, &Dx12Canvas::copyReadingOrderSelection);
    QAction* selectAllAct = menu.addAction(fluentIcon(QStringLiteral("select_all")), trKo("현재 페이지 모두 선택 (Ctrl+A)"));
    selectAllAct->setEnabled(hasDocument());
    connect(selectAllAct, &QAction::triggered, this, &Dx12Canvas::selectAllOnCurrentPage);

    menu.addSeparator();
    int ctxPage = -1;
    QPointF ctxPagePt;
    const bool hasCtxPt = hasDocument() && !isEpub_ &&
                          viewportToPagePoint(QPointF(event->pos()), ctxPage, ctxPagePt);
    const bool canMarkup = hasDocument() && !isEpub_ && selectionPage_ >= 0 && !selectionRects_.isEmpty();

    QMenu* addAnnotMenu = menu.addMenu(fluentIcon(QStringLiteral("annotate")), trKo("주석 추가"));
    addAnnotMenu->setEnabled(hasDocument() && !isEpub_);
    QAction* quickNoteAct = addAnnotMenu->addAction(fluentIcon(QStringLiteral("notes")), trKo("여기에 메모 추가..."));
    quickNoteAct->setEnabled(hasCtxPt && ctxPage >= 0);
    connect(quickNoteAct, &QAction::triggered, this, [this, ctxPage, ctxPagePt]() {
        emit quickNoteAtRequested(ctxPage, ctxPagePt);
    });
    QAction* hlNoteAct = addAnnotMenu->addAction(
        fluentIcon(QStringLiteral("notes")), trKo("선택 영역 하이라이트 + 메모... (Ctrl+Shift+H)"));
    hlNoteAct->setEnabled(canMarkup);
    connect(hlNoteAct, &QAction::triggered, this, &Dx12Canvas::highlightWithNoteRequested);
    addAnnotMenu->addSeparator();
    connect(addAnnotMenu->addAction(fluentIcon(QStringLiteral("rectangle")), trKo("사각형 주석")),
            &QAction::triggered, this, [this]() {
        emit annotDrawModeRequested(EditOverlayMode::DrawAnnotRect);
    });
    connect(addAnnotMenu->addAction(fluentIcon(QStringLiteral("arrow")), trKo("화살표 주석")),
            &QAction::triggered, this, [this]() {
        emit annotDrawModeRequested(EditOverlayMode::DrawAnnotArrow);
    });
    connect(addAnnotMenu->addAction(fluentIcon(QStringLiteral("ink")), trKo("자유 필기 (잉크)")),
            &QAction::triggered, this, [this]() {
        emit annotDrawModeRequested(EditOverlayMode::DrawAnnotInk);
    });

    QAction* highlightAct = menu.addAction(fluentIcon(QStringLiteral("notes")), trKo("선택 영역 하이라이트 (Ctrl+H)"));
    highlightAct->setEnabled(canMarkup);
    connect(highlightAct, &QAction::triggered, this, &Dx12Canvas::highlightSelectionRequested);
    QAction* underlineAct = menu.addAction(fluentIcon(QStringLiteral("underline")), trKo("선택 영역 밑줄"));
    underlineAct->setEnabled(canMarkup);
    connect(underlineAct, &QAction::triggered, this, &Dx12Canvas::underlineSelectionRequested);
    QAction* strikeoutAct = menu.addAction(fluentIcon(QStringLiteral("strikeout")), trKo("선택 영역 취소선"));
    strikeoutAct->setEnabled(canMarkup);
    connect(strikeoutAct, &QAction::triggered, this, &Dx12Canvas::strikeoutSelectionRequested);

    QAction* addBookmarkAct = menu.addAction(fluentIcon(QStringLiteral("bookmark")), trKo("책갈피 추가 (Ctrl+B)"));
    addBookmarkAct->setEnabled(hasDocument());
    connect(addBookmarkAct, &QAction::triggered, this, &Dx12Canvas::addBookmarkRequested);

    menu.addSeparator();
    connect(menu.addAction(fluentIcon(QStringLiteral("fit_width")), trKo("폭 맞춤 (Ctrl+0)")),
            &QAction::triggered, this, &Dx12Canvas::fitWidth);
    connect(menu.addAction(fluentIcon(QStringLiteral("fit_page")), trKo("쪽 맞춤 (Ctrl+9)")),
            &QAction::triggered, this, &Dx12Canvas::fitPage);
    connect(menu.addAction(fluentIcon(QStringLiteral("actual_size")), trKo("실제 크기 100% (Ctrl+1)")),
            &QAction::triggered, this, &Dx12Canvas::actualSize);
    menu.addSeparator();
    connect(menu.addAction(fluentIcon(QStringLiteral("rotate_ccw")), trKo("왼쪽으로 회전 (Ctrl+[)")),
            &QAction::triggered, this, &Dx12Canvas::rotateViewCcw);
    connect(menu.addAction(fluentIcon(QStringLiteral("rotate_cw")), trKo("오른쪽으로 회전 (Ctrl+])")),
            &QAction::triggered, this, &Dx12Canvas::rotateViewCw);

    menu.addSeparator();
    QAction* toggleToolAct = menu.addAction(
        fluentIcon(toolMode_ == ToolMode::TextSelect ? QStringLiteral("hand") : QStringLiteral("text_select")),
        toolMode_ == ToolMode::TextSelect
            ? trKo("손바닥 이동 모드로 전환")
            : trKo("텍스트 선택 모드로 전환"));
    connect(toggleToolAct, &QAction::triggered, this, [this]() {
        setToolMode(toolMode_ == ToolMode::TextSelect ? ToolMode::HandPan : ToolMode::TextSelect);
    });

    menu.exec(event->globalPos());
}

void Dx12Canvas::keyPressEvent(QKeyEvent* event) {
    if (editOverlayMode_ == EditOverlayMode::ArrangeObjects && !selectedObjectId_.isEmpty()) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            emit objectDeleteRequested(editorObjectsPage_, selectedObjectId_);
            event->accept();
            return;
        }
        constexpr double kNudgePt = 72.0 / 25.4; // 1 mm
        const double step = (event->modifiers() & Qt::ShiftModifier) ? (10.0 * kNudgePt) : kNudgePt;
        double dx = 0.0, dy = 0.0;
        if (event->key() == Qt::Key_Left) dx = -step;
        else if (event->key() == Qt::Key_Right) dx = step;
        else if (event->key() == Qt::Key_Up) dy = -step;
        else if (event->key() == Qt::Key_Down) dy = step;
        if (dx != 0.0 || dy != 0.0) {
            for (const auto& o : editorObjects_) {
                if (o.id == selectedObjectId_) {
                    emit objectGeometryCommitted(editorObjectsPage_, selectedObjectId_, o.rect.translated(dx, dy));
                    break;
                }
            }
            event->accept();
            return;
        }
    }
    if (selectedAnnotValid_ && editOverlayMode_ == EditOverlayMode::None && !notePlacementMode_) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            const PdfAnnot target = selectedAnnot_;
            emit annotDeleteRequested(target);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            const QString& t = selectedAnnot_.type;
            const bool canEditComment =
                t == QLatin1String("note") || t == QLatin1String("highlight") ||
                t == QLatin1String("underline") || t == QLatin1String("strikeout") ||
                t == QLatin1String("squiggly") || t == QLatin1String("square") ||
                t == QLatin1String("circle") || t == QLatin1String("line") ||
                t == QLatin1String("ink");
            if (canEditComment) {
                emit annotEditRequested(selectedAnnot_);
                event->accept();
                return;
            }
        }
        if (event->key() == Qt::Key_Escape) {
            clearSelectedAnnotation();
            clearActiveAnnotationHighlight();
            event->accept();
            return;
        }
    }
    if (editOverlayMode_ != EditOverlayMode::None && event->key() == Qt::Key_Escape) {
        setEditOverlayMode(EditOverlayMode::None);
        event->accept();
        return;
    }
    if (notePlacementMode_ && event->key() == Qt::Key_Escape) {
        setNotePlacementMode(false);
        emit statusMessage(trKo("메모 추가를 취소했습니다."));
        event->accept();
        return;
    }
    if (presentationMode_ &&
        (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::KeypadModifier)) {
        if (event->key() == Qt::Key_Right || event->key() == Qt::Key_Down || event->key() == Qt::Key_Space) {
            goToPage(currentPage_ + (twoPageMode_ ? 2 : 1));
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Up) {
            goToPage(currentPage_ - (twoPageMode_ ? 2 : 1));
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat() && event->modifiers() == Qt::NoModifier) {
        spacePressed_ = true;
        if (!panning_) setCursor(Qt::OpenHandCursor);
    }
    switch (event->key()) {
    case Qt::Key_Home:
        goToPage(0);
        event->accept();
        return;
    case Qt::Key_End:
        if (!pageSizes_.isEmpty()) goToPage(static_cast<int>(pageSizes_.size()) - 1);
        event->accept();
        return;
    case Qt::Key_PageUp:
        if (!continuousScroll_) {
            goToPage(std::max(0, currentPage_ - (twoPageMode_ ? 2 : 1)));
        } else {
            setScrollY(scrollY_ - height() * 0.88);
            emitScrollMetrics();
        }
        event->accept();
        return;
    case Qt::Key_PageDown:
        if (!continuousScroll_) {
            goToPage(std::min(static_cast<int>(pageSizes_.size()) - 1, currentPage_ + (twoPageMode_ ? 2 : 1)));
        } else {
            setScrollY(scrollY_ + height() * 0.88);
            emitScrollMetrics();
        }
        event->accept();
        return;
    case Qt::Key_Up:
        setScrollY(scrollY_ - 64.0);
        emitScrollMetrics();
        event->accept();
        return;
    case Qt::Key_Down:
        setScrollY(scrollY_ + 64.0);
        emitScrollMetrics();
        event->accept();
        return;
    case Qt::Key_Left:
        setScrollX(scrollX_ - 64.0);
        emitScrollMetrics();
        event->accept();
        return;
    case Qt::Key_Right:
        setScrollX(scrollX_ + 64.0);
        emitScrollMetrics();
        event->accept();
        return;
    default:
        break;
    }
    QWidget::keyPressEvent(event);
}

void Dx12Canvas::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePressed_ = false;
        if (!panning_) {
            updateDefaultCursor();
        }
    }
    QWidget::keyReleaseEvent(event);
}

void Dx12Canvas::leaveEvent(QEvent* event) {
    if (hoveredAnnotPage_ >= 0) {
        hoveredAnnotPage_ = -1;
        hoveredAnnotXref_ = -1;
        hoveredAnnotNm_.clear();
        QToolTip::hideText();
    }
    emit cursorViewportMoved(QPointF(-1.0, -1.0));
    QWidget::leaveEvent(event);
}

void Dx12Canvas::focusOutEvent(QFocusEvent* event) {
    spacePressed_ = false;
    panning_ = false;
    updateDefaultCursor();
    QWidget::focusOutEvent(event);
}
