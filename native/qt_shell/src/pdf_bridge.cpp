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
#include <QUrl>
#include <QXmlStreamReader>
#include <algorithm>
#include <cstring>
#include <objbase.h>
#include <objidl.h>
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
    fnSetLayout_ = reinterpret_cast<SetLayoutFn>(GetProcAddress(mod, "leaflet_pdf_set_layout"));
    fnEvictDoc_ = reinterpret_cast<EvictDocFn>(GetProcAddress(mod, "leaflet_pdf_evict_doc"));
    fnIsReflowable_ = reinterpret_cast<IsReflowableFn>(GetProcAddress(mod, "leaflet_pdf_is_reflowable"));
    fnRelayout_ = reinterpret_cast<RelayoutFn>(GetProcAddress(mod, "leaflet_pdf_relayout"));
    fnConvertToPdf_ = reinterpret_cast<ConvertToPdfFn>(GetProcAddress(mod, "leaflet_pdf_convert_to_pdf"));
    fnZipReadEntry_ = reinterpret_cast<ZipReadEntryFn>(GetProcAddress(mod, "leaflet_zip_read_entry"));
    fnZipListEntries_ = reinterpret_cast<ZipListEntriesFn>(GetProcAddress(mod, "leaflet_zip_list_entries"));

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
        a.nm = obj.value(QStringLiteral("nm")).toString();
        a.type = obj.value(QStringLiteral("type")).toString();
        a.rect = QRectF(QPointF(r[0].toDouble(), r[1].toDouble()),
                        QPointF(r[2].toDouble(), r[3].toDouble())).normalized();
        a.contents = obj.value(QStringLiteral("contents")).toString();
        a.author = obj.value(QStringLiteral("author")).toString();
        a.quote = obj.value(QStringLiteral("quote")).toString();
        const QJsonArray colArr = obj.value(QStringLiteral("color")).toArray();
        if (colArr.size() >= 3) {
            a.color = QColor::fromRgbF(
                static_cast<float>(std::clamp(colArr[0].toDouble(), 0.0, 1.0)),
                static_cast<float>(std::clamp(colArr[1].toDouble(), 0.0, 1.0)),
                static_cast<float>(std::clamp(colArr[2].toDouble(), 0.0, 1.0)));
        }
        if (obj.contains(QStringLiteral("width"))) {
            a.borderWidth = static_cast<float>(std::clamp(obj.value(QStringLiteral("width")).toDouble(2.0), 0.0, 24.0));
        }
        if (obj.contains(QStringLiteral("opacity"))) {
            a.opacity = static_cast<float>(std::clamp(obj.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0));
        }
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

QString buildEpubUserCss(const EpubLayout& layout, bool darkTheme) {
    const int margin = std::clamp(layout.marginPt, 0, 128);
    QString effective = layout.theme.toLower();
    if (effective == QLatin1String("auto")) {
        effective = darkTheme ? QStringLiteral("dark") : QStringLiteral("light");
    }
    QString bg = QStringLiteral("#ffffff");
    QString fg = QStringLiteral("#1b1b1b");
    QString link = QStringLiteral("#0f6cbd");
    if (effective == QLatin1String("sepia")) {
        bg = QStringLiteral("#f6eedc");
        fg = QStringLiteral("#2f2618");
        link = QStringLiteral("#7a4b1e");
    } else if (effective == QLatin1String("dark")) {
        bg = QStringLiteral("#1e1e1e");
        fg = QStringLiteral("#e2e4e8");
        link = QStringLiteral("#6cb4ff");
    }
    return QStringLiteral(
               "@page { margin: %1pt; background-color: %2; } "
               "html, body { margin: 0; line-height: 1.65; background-color: %2; color: %3; } "
               "a { color: %4; }")
        .arg(margin)
        .arg(bg, fg, link);
}

bool PdfBridge::isReflowable(const QString& path) const {
    if (!loaded_ || !fnIsReflowable_ || path.isEmpty()) return false;
    const QByteArray utf8 = QDir::toNativeSeparators(path).toUtf8();
    QMutexLocker locker(&mu_);
    return fnIsReflowable_(utf8.constData()) != 0;
}

void PdfBridge::setEpubLayout(
    const QString& path, float width, float height, float fontSize, const QString& userCss) const {
    if (path.isEmpty()) return;
    const QString nativePath = QDir::toNativeSeparators(path);
    const QString key = QDir::cleanPath(nativePath).toLower();
    {
        QMutexLocker locker(&layoutMu_);
        epubLayouts_.insert(key, EpubLayoutEntry{width, height, fontSize, userCss});
    }
    if (!loaded_ || !fnSetLayout_) return;
    const QByteArray pathUtf8 = nativePath.toUtf8();
    const QByteArray cssUtf8 = userCss.toUtf8();
    QMutexLocker locker(&mu_);
    fnSetLayout_(pathUtf8.constData(), width, height, fontSize, cssUtf8.constData());
}

QByteArray PdfBridge::epubLayoutJsonFor(const QString& path) const {
    if (path.isEmpty()) return {};
    const QString key = QDir::cleanPath(QDir::toNativeSeparators(path)).toLower();
    EpubLayoutEntry entry;
    {
        QMutexLocker locker(&layoutMu_);
        const auto it = epubLayouts_.constFind(key);
        if (it == epubLayouts_.constEnd()) return {};
        entry = it.value();
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("w"), static_cast<double>(entry.width));
    obj.insert(QStringLiteral("h"), static_cast<double>(entry.height));
    obj.insert(QStringLiteral("em"), static_cast<double>(entry.fontSize));
    obj.insert(QStringLiteral("css"), entry.userCss);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

void PdfBridge::evictDocument(const QString& path) const {
    if (path.isEmpty()) return;
    const QString nativePath = QDir::toNativeSeparators(path);
    const QString key = QDir::cleanPath(nativePath).toLower();
    {
        QMutexLocker locker(&layoutMu_);
        epubLayouts_.remove(key);
    }
    if (!loaded_ || !fnEvictDoc_) return;
    const QByteArray utf8 = nativePath.toUtf8();
    QMutexLocker locker(&mu_);
    fnEvictDoc_(utf8.constData());
}

PdfInfo PdfBridge::relayoutEpub(
    const QString& path, int currentPage, float newW, float newH,
    float newFontSize, const QString& newCss, int* outNewPage) const {
    PdfInfo info;
    if (outNewPage) *outNewPage = 0;
    if (!loaded_ || !fnRelayout_) {
        info.error = loadError_;
        return info;
    }
    const QString nativePath = QDir::toNativeSeparators(path);
    const QString key = QDir::cleanPath(nativePath).toLower();
    const QByteArray pathUtf8 = nativePath.toUtf8();
    const QByteArray cssUtf8 = newCss.toUtf8();
    int capacity = 1024;
    std::vector<double> sizes(static_cast<size_t>(capacity) * 2, 0.0);
    int pageCount = 0;
    int newPage = 0;
    {
        QMutexLocker locker(&mu_);
        if (!fnRelayout_(pathUtf8.constData(), currentPage, newW, newH, newFontSize,
                         cssUtf8.constData(), &newPage, &pageCount, sizes.data(), capacity)) {
            info.error = trKo("EPUB 레이아웃을 갱신하지 못했습니다.");
            return info;
        }
        if (pageCount > capacity) {
            const double pw = (capacity > 0) ? sizes[0] : newW;
            const double ph = (capacity > 0) ? sizes[1] : newH;
            sizes.assign(static_cast<size_t>(pageCount) * 2, 0.0);
            for (int i = 0; i < pageCount; ++i) {
                sizes[static_cast<size_t>(i) * 2] = pw;
                sizes[static_cast<size_t>(i) * 2 + 1] = ph;
            }
        }
    }
    {
        QMutexLocker locker(&layoutMu_);
        epubLayouts_.insert(key, EpubLayoutEntry{newW, newH, newFontSize, newCss});
    }
    info.ok = pageCount > 0;
    info.pageCount = pageCount;
    info.pageSizes.reserve(pageCount);
    for (int i = 0; i < pageCount; ++i) {
        info.pageSizes.append(QSizeF(sizes[static_cast<size_t>(i) * 2],
                                     sizes[static_cast<size_t>(i) * 2 + 1]));
    }
    if (outNewPage) *outNewPage = newPage;
    return info;
}

bool PdfBridge::convertToPdf(const QString& path, const QString& outPdfPath, QString* errorOut) const {
    if (!loaded_ || !fnConvertToPdf_ || path.isEmpty() || outPdfPath.isEmpty()) {
        if (errorOut) *errorOut = trKo("PDF로 변환할 수 없습니다.");
        return false;
    }
    const QString nativeSrc = QDir::toNativeSeparators(path);
    const QString nativeDst = QDir::toNativeSeparators(outPdfPath);
    const QString tmpPath = nativeDst + QStringLiteral(".leaflet-tmp");
    QFile::remove(tmpPath);
    const QByteArray srcUtf8 = nativeSrc.toUtf8();
    const QByteArray tmpUtf8 = tmpPath.toUtf8();
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnConvertToPdf_(srcUtf8.constData(), tmpUtf8.constData());
    }
    if (!ok || !QFileInfo::exists(tmpPath) || QFileInfo(tmpPath).size() <= 0) {
        QFile::remove(tmpPath);
        if (errorOut) *errorOut = trKo("PDF 변환에 실패했습니다.");
        return false;
    }
    if (QFileInfo::exists(nativeDst)) {
        if (!MoveFileExW(tmpPath.toStdWString().c_str(), nativeDst.toStdWString().c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            QFile::remove(tmpPath);
            if (errorOut) *errorOut = trKo("대상 PDF 파일을 교체하지 못했습니다.");
            return false;
        }
    } else if (!QFile::rename(tmpPath, nativeDst)) {
        QFile::remove(tmpPath);
        if (errorOut) *errorOut = trKo("대상 PDF 파일을 저장하지 못했습니다.");
        return false;
    }
    return true;
}

QByteArray PdfBridge::zipReadEntry(const QString& archivePath, const QString& entryName) const {
    if (!loaded_ || !fnZipReadEntry_ || archivePath.isEmpty() || entryName.isEmpty()) {
        return {};
    }
    const QByteArray archUtf8 = QDir::toNativeSeparators(archivePath).toUtf8();
    const QByteArray entryUtf8 = entryName.toUtf8();
    unsigned char* raw = nullptr;
    int size = 0;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnZipReadEntry_(archUtf8.constData(), entryUtf8.constData(), &raw, &size);
    }
    if (!ok || !raw || size <= 0) {
        if (raw) fnFree_(raw);
        return {};
    }
    QByteArray out(reinterpret_cast<const char*>(raw), size);
    fnFree_(raw);
    return out;
}

QStringList PdfBridge::zipListEntries(const QString& archivePath) const {
    if (!loaded_ || !fnZipListEntries_ || archivePath.isEmpty()) {
        return {};
    }
    const QByteArray archUtf8 = QDir::toNativeSeparators(archivePath).toUtf8();
    char* raw = nullptr;
    int size = 0;
    int ok = 0;
    {
        QMutexLocker locker(&mu_);
        ok = fnZipListEntries_(archUtf8.constData(), &raw, &size);
    }
    if (!ok || !raw || size <= 0) {
        if (raw) fnFree_(raw);
        return {};
    }
    const QString text = QString::fromUtf8(raw, size);
    fnFree_(raw);
    return text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

namespace {

QString resolveZipHref(const QString& baseDir, const QString& rawHref) {
    QString href = rawHref.trimmed();
    const qsizetype fragIdx = href.indexOf(QLatin1Char('#'));
    if (fragIdx >= 0) href = href.left(fragIdx);
    const qsizetype qIdx = href.indexOf(QLatin1Char('?'));
    if (qIdx >= 0) href = href.left(qIdx);
    if (href.isEmpty()) return {};
    href = QUrl::fromPercentEncoding(href.toUtf8());
    href.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString combined = (href.startsWith(QLatin1Char('/')) || baseDir.isEmpty())
                                 ? href
                                 : (baseDir + QLatin1Char('/') + href);
    const QStringList parts = combined.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList stack;
    for (const QString& seg : parts) {
        if (seg == QLatin1String(".")) continue;
        if (seg == QLatin1String("..")) {
            if (stack.isEmpty()) return {};
            stack.removeLast();
        } else {
            stack.append(seg);
        }
    }
    return stack.join(QLatin1Char('/'));
}

QString zipParentDir(const QString& path) {
    QString p = path;
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const qsizetype slash = p.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? p.left(slash) : QString();
}

QString zipBaseNameLower(const QString& path) {
    QString p = path;
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const qsizetype slash = p.lastIndexOf(QLatin1Char('/'));
    return (slash >= 0 ? p.mid(slash + 1) : p).toLower();
}

bool isRasterImageMediaOrPath(const QString& mediaType, const QString& path) {
    const QString mt = mediaType.trimmed().toLower();
    if (mt.contains(QLatin1String("svg"))) return false;
    if (mt == QLatin1String("image/jpeg") || mt == QLatin1String("image/jpg") ||
        mt == QLatin1String("image/png") || mt == QLatin1String("image/webp") ||
        mt == QLatin1String("image/gif") || mt == QLatin1String("image/bmp")) {
        return true;
    }
    if (!mt.isEmpty()) return false;
    const QString lp = path.toLower();
    return lp.endsWith(QLatin1String(".jpg")) || lp.endsWith(QLatin1String(".jpeg")) ||
           lp.endsWith(QLatin1String(".png")) || lp.endsWith(QLatin1String(".webp")) ||
           lp.endsWith(QLatin1String(".gif")) || lp.endsWith(QLatin1String(".bmp"));
}

bool isHtmlMediaOrPath(const QString& mediaType, const QString& path) {
    const QString mt = mediaType.trimmed().toLower();
    if (mt == QLatin1String("application/xhtml+xml") || mt == QLatin1String("text/html")) {
        return true;
    }
    const QString lp = path.toLower();
    return lp.endsWith(QLatin1String(".xhtml")) || lp.endsWith(QLatin1String(".html")) ||
           lp.endsWith(QLatin1String(".htm"));
}

QString findImageHrefInCoverXhtml(const QByteArray& xhtmlBytes, const QString& xhtmlDir) {
    QXmlStreamReader xml(xhtmlBytes);
    while (!xml.atEnd()) {
        if (xml.readNext() == QXmlStreamReader::StartElement) {
            const QStringView local = xml.name();
            if (local == QLatin1String("img")) {
                const QString src = xml.attributes().value(QLatin1String("src")).toString();
                const QString resolved = resolveZipHref(xhtmlDir, src);
                if (!resolved.isEmpty() && isRasterImageMediaOrPath(QString(), resolved)) {
                    return resolved;
                }
            } else if (local == QLatin1String("image")) {
                QString href = xml.attributes().value(QLatin1String("href")).toString();
                if (href.isEmpty()) {
                    href = xml.attributes()
                               .value(QLatin1String("http://www.w3.org/1999/xlink"), QLatin1String("href"))
                               .toString();
                }
                const QString resolved = resolveZipHref(xhtmlDir, href);
                if (!resolved.isEmpty() && isRasterImageMediaOrPath(QString(), resolved)) {
                    return resolved;
                }
            }
        }
    }
    return {};
}

QImage decodeHwpOlePreviewImage(const QString& path) {
    const std::wstring wpath = QDir::toNativeSeparators(path).toStdWString();
    if (wpath.empty()) return {};
    IStorage* storage = nullptr;
    const HRESULT openHr = StgOpenStorageEx(
        wpath.c_str(),
        STGM_READ | STGM_SHARE_DENY_WRITE,
        STGFMT_STORAGE,
        0,
        nullptr,
        nullptr,
        IID_IStorage,
        reinterpret_cast<void**>(&storage));
    if (FAILED(openHr) || !storage) {
        return {};
    }
    IStream* stream = nullptr;
    const HRESULT streamHr = storage->OpenStream(
        L"PrvImage",
        nullptr,
        STGM_READ | STGM_SHARE_EXCLUSIVE,
        0,
        &stream);
    if (FAILED(streamHr) || !stream) {
        storage->Release();
        return {};
    }
    STATSTG st{};
    constexpr ULONGLONG kMaxBytes = 16ULL * 1024ULL * 1024ULL;
    QByteArray bytes;
    if (SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME)) &&
        st.cbSize.QuadPart > 0 && st.cbSize.QuadPart <= kMaxBytes) {
        const ULONG total = static_cast<ULONG>(st.cbSize.QuadPart);
        bytes.resize(static_cast<qsizetype>(total));
        ULONG offset = 0;
        while (offset < total) {
            ULONG readBytes = 0;
            const HRESULT rhr = stream->Read(bytes.data() + offset, total - offset, &readBytes);
            if (FAILED(rhr) || readBytes == 0) {
                bytes.clear();
                break;
            }
            offset += readBytes;
        }
    }
    stream->Release();
    storage->Release();
    if (bytes.isEmpty()) return {};
    return QImage::fromData(bytes);
}

QImage finalizeEmbeddedPreview(const QImage& raw, int maxDim) {
    if (raw.isNull() || raw.width() <= 0 || raw.height() <= 0) {
        return {};
    }
    const int clampedMax = std::clamp(maxDim, 64, 1024);
    QImage scaled = (raw.width() > clampedMax || raw.height() > clampedMax)
                        ? raw.scaled(clampedMax, clampedMax, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                        : raw;
    if (scaled.format() != QImage::Format_ARGB32_Premultiplied) {
        scaled = scaled.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
    return scaled;
}

} // namespace

QImage PdfBridge::extractEmbeddedPreview(const QString& path, int maxDim) const {
    if (path.isEmpty()) return {};

    if (path.endsWith(QLatin1String(".hwp"), Qt::CaseInsensitive)) {
        return finalizeEmbeddedPreview(decodeHwpOlePreviewImage(path), maxDim);
    }

    if (path.endsWith(QLatin1String(".hwpx"), Qt::CaseInsensitive)) {
        for (const char* entry : {
                 "Preview/PrvImage.png",
                 "Preview/PrvImage.gif",
                 "Preview/PrvImage.bmp",
                 "Preview/PrvImage.jpg",
                 "Preview/PrvImage.jpeg",
             }) {
            const QByteArray data = zipReadEntry(path, QString::fromLatin1(entry));
            if (!data.isEmpty()) {
                QImage img = QImage::fromData(data);
                if (!img.isNull()) {
                    return finalizeEmbeddedPreview(img, maxDim);
                }
            }
        }
        return {};
    }

    if (path.endsWith(QLatin1String(".epub"), Qt::CaseInsensitive)) {
        QString opfPath;
        const QByteArray containerXml = zipReadEntry(path, QStringLiteral("META-INF/container.xml"));
        if (!containerXml.isEmpty()) {
            QXmlStreamReader xml(containerXml);
            while (!xml.atEnd()) {
                if (xml.readNext() == QXmlStreamReader::StartElement &&
                    xml.name() == QLatin1String("rootfile")) {
                    const QString fp = xml.attributes().value(QLatin1String("full-path")).toString().trimmed();
                    if (!fp.isEmpty()) {
                        opfPath = resolveZipHref(QString(), fp);
                        break;
                    }
                }
            }
        }

        QStringList candidates;
        if (!opfPath.isEmpty()) {
            const QByteArray opfXml = zipReadEntry(path, opfPath);
            if (!opfXml.isEmpty()) {
                const QString opfDir = zipParentDir(opfPath);
                struct ManifestItem {
                    QString id;
                    QString path;
                    QString mediaType;
                    QStringList props;
                };
                QString coverId;
                QVector<ManifestItem> items;
                QXmlStreamReader xml(opfXml);
                while (!xml.atEnd()) {
                    if (xml.readNext() == QXmlStreamReader::StartElement) {
                        const QStringView local = xml.name();
                        if (local == QLatin1String("meta")) {
                            const auto attrs = xml.attributes();
                            if (attrs.value(QLatin1String("name")).compare(
                                    QLatin1String("cover"), Qt::CaseInsensitive) == 0) {
                                const QString content = attrs.value(QLatin1String("content")).toString().trimmed();
                                if (!content.isEmpty() && coverId.isEmpty()) {
                                    coverId = content;
                                }
                            }
                        } else if (local == QLatin1String("item")) {
                            const auto attrs = xml.attributes();
                            ManifestItem it;
                            it.id = attrs.value(QLatin1String("id")).toString().trimmed();
                            it.path = resolveZipHref(opfDir, attrs.value(QLatin1String("href")).toString());
                            it.mediaType = attrs.value(QLatin1String("media-type")).toString().trimmed();
                            it.props = attrs.value(QLatin1String("properties"))
                                           .toString()
                                           .split(QLatin1Char(' '), Qt::SkipEmptyParts);
                            if (!it.path.isEmpty()) {
                                items.append(std::move(it));
                            }
                        }
                    }
                }

                // (1) EPUB 3 properties="cover-image"
                for (const ManifestItem& it : items) {
                    if (it.props.contains(QLatin1String("cover-image"), Qt::CaseInsensitive) &&
                        isRasterImageMediaOrPath(it.mediaType, it.path)) {
                        candidates.append(it.path);
                    }
                }
                // (2) EPUB 2 <meta name="cover" content="id"> pointing directly to an image
                if (!coverId.isEmpty()) {
                    for (const ManifestItem& it : items) {
                        if (it.id == coverId && isRasterImageMediaOrPath(it.mediaType, it.path)) {
                            if (!candidates.contains(it.path)) candidates.append(it.path);
                        }
                    }
                    // (3) EPUB 2 <meta name="cover" content="id"> pointing to an XHTML wrapper
                    for (const ManifestItem& it : items) {
                        if (it.id == coverId && isHtmlMediaOrPath(it.mediaType, it.path)) {
                            const QByteArray xhtml = zipReadEntry(path, it.path);
                            if (!xhtml.isEmpty()) {
                                const QString imgPath =
                                    findImageHrefInCoverXhtml(xhtml, zipParentDir(it.path));
                                if (!imgPath.isEmpty() && !candidates.contains(imgPath)) {
                                    candidates.append(imgPath);
                                }
                            }
                        }
                    }
                }
                // (4) Manifest raster image whose id or basename contains "cover"
                for (const ManifestItem& it : items) {
                    if (isRasterImageMediaOrPath(it.mediaType, it.path)) {
                        if (it.id.contains(QLatin1String("cover"), Qt::CaseInsensitive) ||
                            zipBaseNameLower(it.path).contains(QLatin1String("cover"))) {
                            if (!candidates.contains(it.path)) candidates.append(it.path);
                        }
                    }
                }
            }
        }

        // (5) Fallback ZIP listing scan for any raster image containing "cover" in its filename
        if (candidates.isEmpty()) {
            for (const QString& entry : zipListEntries(path)) {
                if (isRasterImageMediaOrPath(QString(), entry) &&
                    zipBaseNameLower(entry).contains(QLatin1String("cover"))) {
                    candidates.append(entry);
                }
            }
        }

        for (const QString& cand : candidates) {
            const QByteArray imgBytes = zipReadEntry(path, cand);
            if (!imgBytes.isEmpty()) {
                QImage img = QImage::fromData(imgBytes);
                if (!img.isNull()) {
                    return finalizeEmbeddedPreview(img, maxDim);
                }
            }
        }
        return {};
    }

    return {};
}
