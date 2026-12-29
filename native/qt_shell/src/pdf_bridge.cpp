#include "native_profile.h"
#include "i18n.h"
#include "pdf_bridge.h"

#include "d2d_api.h"

#include <QCoreApplication>
#include <QDateTime>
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
    fnIsEncrypted_ = reinterpret_cast<IsEncryptedFn>(GetProcAddress(mod, "leaflet_pdf_is_encrypted"));
    fnAuth_ = reinterpret_cast<AuthFn>(GetProcAddress(mod, "leaflet_pdf_authenticate"));
    fnHasPermission_ = reinterpret_cast<HasPermFn>(GetProcAddress(mod, "leaflet_pdf_has_permission"));
    proof_ = reinterpret_cast<void(*)(int)>(GetProcAddress(mod, "leaflet_pdf_proof_cmyk"));
    fnRender_ = reinterpret_cast<RenderFn>(GetProcAddress(mod, "leaflet_pdf_render_bgra"));
    fnRenderOverprint_ = reinterpret_cast<RenderFn>(GetProcAddress(mod, "leaflet_pdf_render_overprint_bgra"));
    fnRenderClip_ = reinterpret_cast<RenderClipFn>(GetProcAddress(mod, "leaflet_pdf_render_clip_bgra"));
    fnSearch_ = reinterpret_cast<SearchPageFn>(GetProcAddress(mod, "leaflet_pdf_search_page"));
    fnSearchOpen_ = reinterpret_cast<SearchOpenFn>(GetProcAddress(mod, "leaflet_pdf_search_open"));
    fnSearchChunk_ = reinterpret_cast<SearchChunkFn>(GetProcAddress(mod, "leaflet_pdf_search_chunk"));
    fnSearchClose_ = reinterpret_cast<SearchCloseFn>(GetProcAddress(mod, "leaflet_pdf_search_close"));
    fnSelect_ = reinterpret_cast<SelectTextFn>(GetProcAddress(mod, "leaflet_pdf_select_text"));
    fnOutline_ = reinterpret_cast<OutlineFn>(GetProcAddress(mod, "leaflet_pdf_outline"));
    fnPageLinks_ = reinterpret_cast<PageJsonFn>(GetProcAddress(mod, "leaflet_pdf_page_links"));
    fnWordAt_ = reinterpret_cast<WordAtFn>(GetProcAddress(mod, "leaflet_pdf_word_at"));
    fnReadingOrder_ = reinterpret_cast<ReadingOrderFn>(GetProcAddress(mod, "leaflet_pdf_reading_order_text"));
    fnPageAnnots_ = reinterpret_cast<PageJsonFn>(GetProcAddress(mod, "leaflet_pdf_page_annots"));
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
            info.error = trKo("PDF 문서를 열 수 없습니다.");
            return info;
        }
        if (needsPassword) {
            info.needsPassword = true;
            info.error = trKo("암호로 보호된 PDF 문서입니다.");
            return info;
        }
        if (pageCount > capacity) {
            capacity = pageCount;
            sizes.assign(static_cast<size_t>(capacity) * 2, 0.0);
            if (!fnInspect_(utf8.constData(), &pageCount, sizes.data(), capacity, &isCmyk, &needsPassword)) {
                info.error = trKo("PDF 페이지 정보를 읽을 수 없습니다.");
                return info;
            }
        }
    }
    info.ok = pageCount > 0;
    if (!info.ok) {
        info.error = trKo("빈 PDF 문서입니다.");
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

bool PdfBridge::isEncrypted(const QString& pdfPath) const {
    if (pdfPath.isEmpty()) {
        return false;
    }
    const QString nativePath = QDir::toNativeSeparators(pdfPath);
    const QFileInfo fi(nativePath);
    const qint64 size = fi.exists() ? fi.size() : -1;
    const qint64 mtimeMs = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;
    if (size >= 0) {
        QMutexLocker locker(&encMu_);
        const auto it = encCache_.constFind(nativePath);
        if (it != encCache_.constEnd() && it->size == size && it->mtimeMs == mtimeMs) {
            return it->encrypted;
        }
    }
    const QByteArray pathUtf8 = nativePath.toUtf8();
    bool enc = false;
    {
        QMutexLocker locker(&mu_);
        if (passwords_.contains(nativePath)) {
            enc = true;
        } else {
            enc = fnIsEncrypted_ && fnIsEncrypted_(pathUtf8.constData()) != 0;
        }
    }
    if (size >= 0) {
        QMutexLocker locker(&encMu_);
        encCache_.insert(nativePath, EncCacheEntry{size, mtimeMs, enc});
    }
    return enc;
}

bool PdfBridge::authenticate(const QString& pdfPath, const QString& password) const {
    if (!loaded_ || !fnAuth_) {
        return false;
    }
    const QString nativePath = QDir::toNativeSeparators(pdfPath);
    const QByteArray pathUtf8 = nativePath.toUtf8();
    const QByteArray pwUtf8 = password.toUtf8();
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnAuth_(pathUtf8.constData(), pwUtf8.constData());
        if (ok) {
            passwords_.insert(nativePath, password);
        }
    }
    if (ok) {
        const QFileInfo fi(nativePath);
        if (fi.exists()) {
            QMutexLocker locker(&encMu_);
            encCache_.insert(nativePath, EncCacheEntry{
                fi.size(), fi.lastModified().toMSecsSinceEpoch(), true});
        }
        return true;
    }
    return false;
}

bool PdfBridge::canCopy(const QString& pdfPath) const {
    if (!loaded_ || !fnHasPermission_ || pdfPath.isEmpty()) {
        return true;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    QMutexLocker locker(&mu_);
    return fnHasPermission_(pathUtf8.constData(), 0) != 0;
}

bool PdfBridge::canPrint(const QString& pdfPath) const {
    if (!loaded_ || !fnHasPermission_ || pdfPath.isEmpty()) {
        return true;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    QMutexLocker locker(&mu_);
    return fnHasPermission_(pathUtf8.constData(), 1) != 0;
}

QString PdfBridge::passwordFor(const QString& pdfPath) const {
    const QString nativePath = QDir::toNativeSeparators(pdfPath);
    QMutexLocker locker(&mu_);
    return passwords_.value(nativePath);
}

void PdfBridge::propagatePassword(const QString& fromPath, const QString& toPath) const {
    if (fromPath.isEmpty() || toPath.isEmpty()) return;
    const QString pw = passwordFor(fromPath);
    if (!pw.isEmpty()) {
        authenticate(toPath, pw);
    }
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

void* PdfBridge::openSearchDocument(const QString& pdfPath) const {
    if (!loaded_ || !fnSearchOpen_ || pdfPath.isEmpty()) {
        return nullptr;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    QMutexLocker locker(&mu_);
    return fnSearchOpen_(pathUtf8.constData());
}

QVector<PdfSearchHit> PdfBridge::searchChunk(
    void* handle, const QString& query, int startPage, int endPage, int maxHits) const {
    QVector<PdfSearchHit> out;
    if (!loaded_ || !fnSearchChunk_ || !handle || query.isEmpty() || maxHits <= 0) {
        return out;
    }
    const QByteArray queryUtf8 = query.toUtf8();
    char* jsonRaw = nullptr;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnSearchChunk_(handle, queryUtf8.constData(), startPage, endPage, maxHits, &jsonRaw);
    }
    QByteArray jsonBytes;
    if (jsonRaw) {
        if (ok) jsonBytes = QByteArray(jsonRaw);
        fnFree_(jsonRaw);
    }
    if (!ok || jsonBytes.isEmpty()) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isArray()) return out;
    const QJsonArray arr = doc.array();
    out.reserve(arr.size());
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject obj = v.toObject();
        const QJsonArray r = obj.value(QStringLiteral("r")).toArray();
        if (r.size() != 4) continue;
        PdfSearchHit hit;
        hit.pageIndex = obj.value(QStringLiteral("p")).toInt(-1);
        hit.rect = QRectF(
            QPointF(r[0].toDouble(), r[1].toDouble()),
            QPointF(r[2].toDouble(), r[3].toDouble())).normalized();
        if (hit.pageIndex >= 0) out.append(hit);
    }
    return out;
}

void PdfBridge::closeSearchDocument(void* handle) const {
    if (!handle || !fnSearchClose_) return;
    QMutexLocker locker(&mu_);
    fnSearchClose_(handle);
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

QVector<PdfLink> PdfBridge::pageLinks(const QString& pdfPath, int pageIndex) const {
    QVector<PdfLink> links;
    if (!loaded_ || !fnPageLinks_ || pageIndex < 0) {
        return links;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    char* jsonRaw = nullptr;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnPageLinks_(pathUtf8.constData(), pageIndex, &jsonRaw);
    }
    QByteArray jsonBytes;
    if (jsonRaw) {
        if (ok) jsonBytes = QByteArray(jsonRaw);
        fnFree_(jsonRaw);
    }
    if (!ok || jsonBytes.isEmpty()) return links;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isArray()) return links;
    const QJsonArray arr = doc.array();
    links.reserve(arr.size());
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject obj = v.toObject();
        const QJsonArray r = obj.value(QStringLiteral("rect")).toArray();
        if (r.size() != 4) continue;
        PdfLink link;
        link.rect = QRectF(QPointF(r[0].toDouble(), r[1].toDouble()),
                           QPointF(r[2].toDouble(), r[3].toDouble())).normalized();
        link.external = obj.value(QStringLiteral("external")).toBool(false);
        link.uri = obj.value(QStringLiteral("uri")).toString();
        link.targetPage = obj.value(QStringLiteral("page")).toInt(-1);
        links.append(link);
    }
    return links;
}

PdfWordHit PdfBridge::wordAt(const QString& pdfPath, int pageIndex, QPointF pt) const {
    PdfWordHit hit;
    if (!loaded_ || !fnWordAt_ || pageIndex < 0) {
        return hit;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    float ltrb[4] = {};
    char* textRaw = nullptr;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnWordAt_(pathUtf8.constData(), pageIndex,
                       static_cast<float>(pt.x()), static_cast<float>(pt.y()),
                       ltrb, &textRaw);
    }
    if (textRaw) {
        if (ok) {
            hit.text = QString::fromUtf8(textRaw);
            hit.rect = QRectF(QPointF(ltrb[0], ltrb[1]), QPointF(ltrb[2], ltrb[3])).normalized();
        }
        fnFree_(textRaw);
    }
    return hit;
}

QString PdfBridge::selectReadingOrderText(
    const QString& pdfPath, int pageIndex, QPointF a, QPointF b) const {
    if (!loaded_ || !fnReadingOrder_ || pageIndex < 0) {
        return {};
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    char* textRaw = nullptr;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnReadingOrder_(pathUtf8.constData(), pageIndex,
                             static_cast<float>(a.x()), static_cast<float>(a.y()),
                             static_cast<float>(b.x()), static_cast<float>(b.y()),
                             &textRaw);
    }
    QString text;
    if (textRaw) {
        if (ok) text = QString::fromUtf8(textRaw);
        fnFree_(textRaw);
    }
    return text;
}

QVector<PdfAnnot> PdfBridge::pageAnnots(const QString& pdfPath, int pageIndex) const {
    QVector<PdfAnnot> out;
    if (!loaded_ || !fnPageAnnots_ || pageIndex < 0) {
        return out;
    }
    const QByteArray pathUtf8 = QDir::toNativeSeparators(pdfPath).toUtf8();
    char* jsonRaw = nullptr;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnPageAnnots_(pathUtf8.constData(), pageIndex, &jsonRaw);
    }
    QByteArray jsonBytes;
    if (jsonRaw) {
        if (ok) jsonBytes = QByteArray(jsonRaw);
        fnFree_(jsonRaw);
    }
    if (!ok || jsonBytes.isEmpty()) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isArray()) return out;
    const QJsonArray arr = doc.array();
    out.reserve(arr.size());
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject obj = v.toObject();
        const QJsonArray r = obj.value(QStringLiteral("rect")).toArray();
        if (r.size() != 4) continue;
        PdfAnnot a;
        a.pageIndex = pageIndex;
        a.xref = obj.value(QStringLiteral("xref")).toInt(0);
        a.type = obj.value(QStringLiteral("type")).toString();
        a.rect = QRectF(QPointF(r[0].toDouble(), r[1].toDouble()),
                        QPointF(r[2].toDouble(), r[3].toDouble())).normalized();
        a.contents = obj.value(QStringLiteral("contents")).toString();
        a.author = obj.value(QStringLiteral("author")).toString();
        a.quote = obj.value(QStringLiteral("quote")).toString();
        const QJsonArray quads = obj.value(QStringLiteral("quads")).toArray();
        for (const QJsonValue& qv : quads) {
            const QJsonArray qr = qv.toArray();
            if (qr.size() == 4) {
                a.quads.append(QRectF(QPointF(qr[0].toDouble(), qr[1].toDouble()),
                                      QPointF(qr[2].toDouble(), qr[3].toDouble())).normalized());
            }
        }
        out.append(a);
    }
    return out;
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
