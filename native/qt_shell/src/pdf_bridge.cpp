#include "native_profile.h"
#include "pdf_bridge.h"

#include "d2d_api.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <cstring>
#include <vector>
#include <windows.h>

namespace {

QString resolveMupdfDir(const QString& nativeBinDir) {
    const QString env = qEnvironmentVariable("LEAFLET_MUPDF_DIR");
    if (!env.isEmpty() && QFileInfo::exists(QDir(env).filePath("mupdfcpp64.dll"))) {
        return QDir(env).absolutePath();
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    for (const QString& base : {appDir, nativeBinDir}) {
        if (QFileInfo::exists(QDir(base).filePath("mupdfcpp64.dll"))) {
            return QDir(base).absolutePath();
        }
    }
    QDir dir(appDir);
    for (int depth = 0; depth < 6; ++depth) {
        const QString venvCandidate = dir.filePath(".venv/Lib/site-packages/pymupdf");
        if (QFileInfo::exists(QDir(venvCandidate).filePath("mupdfcpp64.dll"))) {
            return QDir(venvCandidate).absolutePath();
        }
        if (!dir.cdUp()) {
            break;
        }
    }
    return {};
}

} // namespace

PdfBridge& PdfBridge::instance() {
    static PdfBridge bridge;
    return bridge;
}

PdfBridge::PdfBridge() {
    const QString nativeDir = resolveNativeBinDir();
    bridgeDll_ = QDir(nativeDir).filePath("leaflet_mupdf_path.dll");
    if (!QFileInfo::exists(bridgeDll_)) {
        loadError_ = QStringLiteral("leaflet_mupdf_path.dll not found under %1").arg(nativeDir);
        return;
    }

    const QString mupdfDir = resolveMupdfDir(nativeDir);
    if (mupdfDir.isEmpty()) {
        loadError_ = QStringLiteral("mupdfcpp64.dll not found; set LEAFLET_MUPDF_DIR");
        return;
    }
    mupdfDll_ = QDir(mupdfDir).filePath("mupdfcpp64.dll");

    const std::wstring wMupdfDir = mupdfDir.toStdWString();
    SetDllDirectoryW(wMupdfDir.c_str());

    const std::wstring wBridge = bridgeDll_.toStdWString();
    HMODULE mod = LoadLibraryExW(wBridge.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) {
        mod = LoadLibraryW(wBridge.c_str());
    }
    if (!mod) {
        loadError_ = QStringLiteral("Failed to load %1 (Win32 error %2)")
                         .arg(bridgeDll_)
                         .arg(GetLastError());
        return;
    }

    fnVersion_ = reinterpret_cast<VersionFn>(GetProcAddress(mod, "leaflet_path_version"));
    fnFree_ = reinterpret_cast<FreeFn>(GetProcAddress(mod, "leaflet_pdf_free"));
    fnInspect_ = reinterpret_cast<InspectFn>(GetProcAddress(mod, "leaflet_pdf_inspect"));
    fnAuth_ = reinterpret_cast<AuthFn>(GetProcAddress(mod, "leaflet_pdf_authenticate"));
    proof_ = reinterpret_cast<void(*)(int)>(GetProcAddress(mod, "leaflet_pdf_proof_cmyk"));
    fnRender_ = reinterpret_cast<RenderFn>(GetProcAddress(mod, "leaflet_pdf_render_bgra"));
    fnRenderOverprint_ = reinterpret_cast<RenderFn>(GetProcAddress(mod, "leaflet_pdf_render_overprint_bgra"));
    fnRenderClip_ = reinterpret_cast<RenderClipFn>(GetProcAddress(mod, "leaflet_pdf_render_clip_bgra"));
    fnSearch_ = reinterpret_cast<SearchPageFn>(GetProcAddress(mod, "leaflet_pdf_search_page"));
    fnSelect_ = reinterpret_cast<SelectTextFn>(GetProcAddress(mod, "leaflet_pdf_select_text"));
    fnOutline_ = reinterpret_cast<OutlineFn>(GetProcAddress(mod, "leaflet_pdf_outline"));
    fnLuminosityLut_ = reinterpret_cast<LuminosityLutFn>(GetProcAddress(mod, "leaflet_pdf_luminosity_lut"));

    if (!fnVersion_ || !fnFree_ || !fnInspect_ || !fnRender_) {
        loadError_ = QStringLiteral("Missing PDF exports in %1").arg(bridgeDll_);
        return;
    }

    const char* ver = fnVersion_();
    mupdfVersion_ = ver ? QString::fromUtf8(ver) : QString();
    loaded_ = !mupdfVersion_.isEmpty();
    if (!loaded_) {
        loadError_ = QStringLiteral("Invalid MuPDF version returned by bridge");
    }
}

PdfInfo PdfBridge::inspect(const QString& pdfPath) const {
    NativeProfile::Scope sample("PdfBridge::inspect");
    PdfInfo info;
    if (!loaded_) {
        info.error = loadError_;
        return info;
    }
    const QByteArray utf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    int capacity = 512;
    std::vector<double> sizes(static_cast<size_t>(capacity) * 2, 0.0);
    int pageCount = 0;
    int isCmyk = 0;
    int needsPassword = 0;
    {
        QMutexLocker locker(&mu_);
        if (!fnInspect_(utf8.constData(), &pageCount, sizes.data(), capacity, &isCmyk, &needsPassword)) {
            info.error = QStringLiteral("PDF 문서를 열 수 없습니다.");
            return info;
        }
        if (needsPassword) {
            info.needsPassword = true;
            info.error = QStringLiteral("암호로 보호된 PDF 문서입니다.");
            return info;
        }
        if (pageCount > capacity) {
            capacity = pageCount;
            sizes.assign(static_cast<size_t>(capacity) * 2, 0.0);
            if (!fnInspect_(utf8.constData(), &pageCount, sizes.data(), capacity, &isCmyk, &needsPassword)) {
                info.error = QStringLiteral("PDF 페이지 정보를 읽을 수 없습니다.");
                return info;
            }
        }
    }
    info.ok = pageCount > 0;
    if (!info.ok) {
        info.error = QStringLiteral("빈 PDF 문서입니다.");
        return info;
    }
    info.pageCount = pageCount;
    info.isCmyk = isCmyk != 0;
    info.pageSizes.reserve(pageCount);
    for (int i = 0; i < pageCount; ++i) {
        info.pageSizes.append(QSizeF(sizes[static_cast<size_t>(i) * 2],
                                     sizes[static_cast<size_t>(i) * 2 + 1]));
    }
    return info;
}

bool PdfBridge::authenticate(const QString& pdfPath, const QString& password) const {
    if (!loaded_ || !fnAuth_) {
        return false;
    }
    const QString nativePath = QDir::toNativeSeparators(pdfPath);
    const QByteArray pathUtf8 = nativePath.toUtf8();
    const QByteArray pwUtf8 = password.toUtf8();
    QMutexLocker locker(&mu_);
    const int ok = fnAuth_(pathUtf8.constData(), pwUtf8.constData());
    if (ok) {
        passwords_.insert(nativePath, password);
        return true;
    }
    return false;
}

QString PdfBridge::passwordFor(const QString& pdfPath) const {
    const QString nativePath = QDir::toNativeSeparators(pdfPath);
    QMutexLocker locker(&mu_);
    return passwords_.value(nativePath);
}

QImage PdfBridge::renderWithFn(
    RenderFn fn, const QString& pdfPath, int pageIndex, float scale, int maxDim) const {
    if (!loaded_ || !fn || pageIndex < 0) {
        return {};
    }
    const QByteArray utf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    int w = 0;
    int h = 0;
    int stride = 0;
    unsigned char* pixels = nullptr;
    {
        QMutexLocker locker(&mu_);
        if (!fn(utf8.constData(), pageIndex, scale, maxDim, &w, &h, &stride, &pixels) || !pixels) {
            return {};
        }
    }
    QImage image(w, h, QImage::Format_ARGB32_Premultiplied);
    if (!image.isNull() && stride >= w * 4) {
        for (int y = 0; y < h; ++y) {
            std::memcpy(image.scanLine(y), pixels + static_cast<size_t>(y) * stride,
                        static_cast<size_t>(w) * 4);
        }
    }
    fnFree_(pixels);
    return image;
}

QImage PdfBridge::renderBgra(const QString& pdfPath, int pageIndex, float scale, int maxDim) const {
    return renderWithFn(fnRender_, pdfPath, pageIndex, scale, maxDim);
}

QImage PdfBridge::renderOverprintBgra(const QString& pdfPath, int pageIndex, float scale, int maxDim) const {
    return renderWithFn(fnRenderOverprint_ ? fnRenderOverprint_ : fnRender_, pdfPath, pageIndex, scale, maxDim);
}

PdfClipRender PdfBridge::renderClipBgra(
    const QString& pdfPath, int pageIndex, float scale, const QRectF& pageClip, int maxDim) const {
    PdfClipRender result;
    if (!loaded_ || !fnRenderClip_ || pageIndex < 0 || !pageClip.isValid() || pageClip.isEmpty()) {
        return result;
    }
    const QByteArray utf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    float actualLtrb[4] = {};
    int w = 0;
    int h = 0;
    int stride = 0;
    unsigned char* pixels = nullptr;
    {
        QMutexLocker locker(&mu_);
        if (!fnRenderClip_(
                utf8.constData(),
                pageIndex,
                scale,
                static_cast<float>(pageClip.left()),
                static_cast<float>(pageClip.top()),
                static_cast<float>(pageClip.right()),
                static_cast<float>(pageClip.bottom()),
                maxDim,
                actualLtrb,
                &w,
                &h,
                &stride,
                &pixels) || !pixels) {
            return result;
        }
    }
    QImage image(w, h, QImage::Format_ARGB32_Premultiplied);
    if (!image.isNull() && stride >= w * 4) {
        for (int y = 0; y < h; ++y) {
            std::memcpy(image.scanLine(y), pixels + static_cast<size_t>(y) * stride,
                        static_cast<size_t>(w) * 4);
        }
        result.actualPageRect = QRectF(
            QPointF(actualLtrb[0], actualLtrb[1]),
            QPointF(actualLtrb[2], actualLtrb[3]));
        result.image = std::move(image);
    }
    fnFree_(pixels);
    return result;
}

QVector<QRectF> PdfBridge::searchPage(const QString& pdfPath, int pageIndex, const QString& query) const {
    QVector<QRectF> out;
    if (!loaded_ || !fnSearch_ || pageIndex < 0 || query.isEmpty()) {
        return out;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    const QByteArray queryUtf8 = query.toUtf8();
    constexpr int kMaxRects = 256;
    std::vector<float> buf(static_cast<size_t>(kMaxRects) * 4, 0.0f);
    int count = 0;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnSearch_(pathUtf8.constData(), pageIndex, queryUtf8.constData(), buf.data(), kMaxRects, &count);
    }
    if (!ok || count <= 0) {
        return out;
    }
    const int n = std::min(count, kMaxRects);
    out.reserve(n);
    for (int i = 0; i < n; ++i) {
        const float l = buf[static_cast<size_t>(i) * 4 + 0];
        const float t = buf[static_cast<size_t>(i) * 4 + 1];
        const float r = buf[static_cast<size_t>(i) * 4 + 2];
        const float b = buf[static_cast<size_t>(i) * 4 + 3];
        out.append(QRectF(QPointF(l, t), QPointF(r, b)).normalized());
    }
    return out;
}

PdfSelection PdfBridge::selectText(
    const QString& pdfPath, int pageIndex, QPointF a, QPointF b) const {
    PdfSelection sel;
    if (!loaded_ || !fnSelect_ || pageIndex < 0) {
        return sel;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    constexpr int kMaxRects = 256;
    std::vector<float> buf(static_cast<size_t>(kMaxRects) * 4, 0.0f);
    int count = 0;
    char* textRaw = nullptr;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnSelect_(
            pathUtf8.constData(),
            pageIndex,
            static_cast<float>(a.x()),
            static_cast<float>(a.y()),
            static_cast<float>(b.x()),
            static_cast<float>(b.y()),
            buf.data(),
            kMaxRects,
            &count,
            &textRaw
        );
    }
    if (textRaw) {
        if (ok) {
            sel.text = QString::fromUtf8(textRaw);
        }
        fnFree_(textRaw);
    }
    if (!ok || count <= 0) {
        return sel;
    }
    const int n = std::min(count, kMaxRects);
    sel.rects.reserve(n);
    for (int i = 0; i < n; ++i) {
        const float l = buf[static_cast<size_t>(i) * 4 + 0];
        const float t = buf[static_cast<size_t>(i) * 4 + 1];
        const float r = buf[static_cast<size_t>(i) * 4 + 2];
        const float bottom = buf[static_cast<size_t>(i) * 4 + 3];
        sel.rects.append(QRectF(QPointF(l, t), QPointF(r, bottom)).normalized());
    }
    return sel;
}

QVector<PdfOutlineItem> PdfBridge::outline(const QString& pdfPath) const {
    QVector<PdfOutlineItem> items;
    if (!loaded_ || !fnOutline_) {
        return items;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    char* jsonRaw = nullptr;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnOutline_(pathUtf8.constData(), &jsonRaw);
    }
    QByteArray jsonBytes;
    if (jsonRaw) {
        if (ok) {
            jsonBytes = QByteArray(jsonRaw);
        }
        fnFree_(jsonRaw);
    }
    if (!ok || jsonBytes.isEmpty()) {
        return items;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isArray()) {
        return items;
    }
    const QJsonArray arr = doc.array();
    items.reserve(arr.size());
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject obj = v.toObject();
        PdfOutlineItem item;
        item.level = std::max(1, obj.value(QStringLiteral("level")).toInt(1));
        item.title = obj.value(QStringLiteral("title")).toString();
        item.page = obj.value(QStringLiteral("page")).toInt(-1);
        items.append(item);
    }
    return items;
}

const QByteArray& PdfBridge::luminosityLut(int* outEdge) const {
    QMutexLocker locker(&mu_);
    if (!lutBuilt_) {
        lutBuilt_ = true;
        if (loaded_ && fnLuminosityLut_) {
            constexpr int kEdge = 65;
            unsigned char* raw = nullptr;
            int size = 0;
            if (fnLuminosityLut_(kEdge, &raw, &size) && raw && size > 0) {
                lutBytes_ = QByteArray(reinterpret_cast<const char*>(raw), size);
                lutEdge_ = kEdge;
            }
            if (raw) {
                fnFree_(raw);
            }
        }
    }
    if (outEdge) {
        *outEdge = lutEdge_;
    }
    return lutBytes_;
}
