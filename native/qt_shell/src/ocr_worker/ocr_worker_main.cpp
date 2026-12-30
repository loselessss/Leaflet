#include "ocr_onnx_engine.h"
#include "../i18n.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QString>
#include <QStringList>
#include <QTranslator>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#pragma warning(push)
#pragma warning(disable: 4100 4189 4458 4611)
#include "mupdf/functions.h"
#pragma warning(pop)

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <io.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr double kTargetLongPx = 5100.0;
constexpr double kZoomMin = 1.0;
constexpr double kZoomMax = 6.0;
constexpr size_t kMaxPageBytes = 256u * 1024u * 1024u;

void emitJsonLine(const QJsonObject& obj) {
    const QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n';
    std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
    std::fflush(stdout);
}

QByteArray readStdinLine() {
    QByteArray line;
    int ch = 0;
    while ((ch = std::fgetc(stdin)) != EOF) {
        if (ch == '\n') break;
        line.append(static_cast<char>(ch));
    }
    return line;
}

bool readExactStdin(uint8_t* dst, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        const size_t n = std::fread(dst + offset, 1, size - offset, stdin);
        if (n == 0) return false;
        offset += n;
    }
    return true;
}

bool ensureMuPdfDllLoaded(QString* errorOut) {
    static bool loaded = false;
    if (loaded) return true;
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList dirs = {
        appDir,
        QDir(appDir).filePath(QStringLiteral("..")),
        appDir + QStringLiteral("/_internal/pymupdf"),
        QDir(appDir).filePath(QStringLiteral("../_internal/pymupdf")),
    };
    const QString envDir = qEnvironmentVariable("LEAFLET_MUPDF_DIR");
    if (!envDir.isEmpty()) dirs.prepend(envDir);

    for (const QString& d : dirs) {
        const QString dll = QDir(d).filePath(QStringLiteral("mupdfcpp64.dll"));
        if (QFile::exists(dll)) {
            SetDllDirectoryW(QDir::toNativeSeparators(d).toStdWString().c_str());
            if (LoadLibraryW(QDir::toNativeSeparators(dll).toStdWString().c_str())) {
                loaded = true;
                return true;
            }
        }
    }
    if (LoadLibraryW(L"mupdfcpp64.dll")) {
        loaded = true;
        return true;
    }
    if (errorOut) *errorOut = trKo("mupdfcpp64.dll을 찾을 수 없습니다.");
    return false;
}

struct DocGuard {
    pdf_document* ptr = nullptr;
    explicit DocGuard(pdf_document* p = nullptr) noexcept : ptr(p) {}
    ~DocGuard() {
        if (ptr) { try { mupdf::ll_pdf_drop_document(ptr); } catch (...) {} }
    }
    DocGuard(const DocGuard&) = delete;
    DocGuard& operator=(const DocGuard&) = delete;
};

struct PageGuard {
    pdf_page* ptr = nullptr;
    explicit PageGuard(pdf_page* p = nullptr) noexcept : ptr(p) {}
    ~PageGuard() {
        if (ptr) { try { mupdf::ll_pdf_drop_page(ptr); } catch (...) {} }
    }
    PageGuard(const PageGuard&) = delete;
    PageGuard& operator=(const PageGuard&) = delete;
};

struct PixGuard {
    fz_pixmap* ptr = nullptr;
    explicit PixGuard(fz_pixmap* p = nullptr) noexcept : ptr(p) {}
    ~PixGuard() {
        if (ptr) { try { mupdf::ll_fz_drop_pixmap(ptr); } catch (...) {} }
    }
    PixGuard(const PixGuard&) = delete;
    PixGuard& operator=(const PixGuard&) = delete;
};

QJsonArray itemsToJson(const std::vector<leaflet::ocr::OcrItem>& items) {
    QJsonArray arr;
    for (const auto& it : items) {
        arr.append(QJsonArray{it.x0, it.y0, it.x1, it.y1, it.text});
    }
    return arr;
}

leaflet::ocr::RgbImage renderPdfPage(pdf_document* doc, int pageIndex, double explicitZoom, double* zoomOut) {
    const int pageCount = mupdf::ll_pdf_count_pages(doc);
    if (pageIndex < 0 || pageIndex >= pageCount) {
        throw std::runtime_error(trKo("페이지 범위를 확인하세요.").toUtf8().constData());
    }
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_rect rect = mupdf::ll_pdf_bound_page(page.ptr, FZ_CROP_BOX);
    const double longPt = std::max(static_cast<double>(rect.x1 - rect.x0), static_cast<double>(rect.y1 - rect.y0));
    double zoom = explicitZoom > 0.0 ? explicitZoom : (longPt > 0.0 ? kTargetLongPx / longPt : 3.0);
    zoom = std::clamp(zoom, kZoomMin, kZoomMax);
    if (zoomOut) *zoomOut = zoom;

    const fz_matrix ctm = mupdf::ll_fz_scale(static_cast<float>(zoom), static_cast<float>(zoom));
    PixGuard pix(mupdf::ll_fz_new_pixmap_from_page(
        reinterpret_cast<fz_page*>(page.ptr), ctm, mupdf::ll_fz_device_rgb(), 0));
    const int w = pix.ptr->w;
    const int h = pix.ptr->h;
    const int stride = pix.ptr->stride;
    const size_t expected = static_cast<size_t>(w) * h * 3;
    if (w <= 0 || h <= 0 || expected > kMaxPageBytes) {
        throw std::runtime_error(trKo("렌더링된 OCR 페이지 크기가 허용 범위를 초과했습니다.").toUtf8().constData());
    }
    leaflet::ocr::RgbImage img;
    img.w = w;
    img.h = h;
    img.data.resize(expected);
    for (int y = 0; y < h; ++y) {
        std::memcpy(img.data.data() + static_cast<size_t>(y) * w * 3,
                    pix.ptr->samples + static_cast<size_t>(y) * stride,
                    static_cast<size_t>(w) * 3);
    }
    return img;
}

bool isRegularFile(const wchar_t* path) noexcept {
    const DWORD attrs = GetFileAttributesW(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

void preloadQtCoreFromParent() noexcept {
    wchar_t exePath[32768]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
    if (len == 0 || len >= std::size(exePath)) return;

    std::wstring ocrDir(exePath, len);
    const size_t lastSep = ocrDir.find_last_of(L"\\/");
    if (lastSep == std::wstring::npos) return;
    ocrDir.resize(lastSep);

    auto tryLoad = [](const std::wstring& dir) -> bool {
        if (dir.empty()) return false;
        std::wstring dll = dir;
        if (dll.back() != L'\\' && dll.back() != L'/') dll.push_back(L'\\');
        dll += L"Qt6Core.dll";
        if (!isRegularFile(dll.c_str())) return false;
        return LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) != nullptr;
    };

    if (tryLoad(ocrDir)) return;
    const size_t parentSep = ocrDir.find_last_of(L"\\/");
    if (parentSep != std::wstring::npos && tryLoad(ocrDir.substr(0, parentSep))) return;

    wchar_t qtDir[32768]{};
    const DWORD qtLen = GetEnvironmentVariableW(L"LEAFLET_QT_DIR", qtDir, static_cast<DWORD>(std::size(qtDir)));
    if (qtLen > 0 && qtLen < std::size(qtDir)) {
        std::wstring binDir(qtDir, qtLen);
        if (binDir.back() != L'\\' && binDir.back() != L'/') binDir.push_back(L'\\');
        binDir += L"bin";
        tryLoad(binDir);
    }
}

__declspec(noinline) int runOcrWorker(int argc, char* argv[]) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);

    QCoreApplication app(argc, argv);
    QTranslator workerTranslator;
    installLeafletWorkerTranslator(app, workerTranslator);

    const QByteArray firstLine = readStdinLine();
    QJsonParseError parseErr{};
    const QJsonDocument jobDoc = QJsonDocument::fromJson(firstLine, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !jobDoc.isObject()) {
        emitJsonLine(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("error")},
            {QStringLiteral("message"), trKo("잘못된 작업 입력: %1").arg(parseErr.errorString())},
        });
        return 1;
    }

    const QJsonObject job = jobDoc.object();
    const QString engineName = job.value(QStringLiteral("engine")).toString(QStringLiteral("rapidocr"));
    if (engineName != QLatin1String("rapidocr")) {
        emitJsonLine(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("error")},
            {QStringLiteral("message"), trKo("지원하지 않는 OCR 엔진입니다.")},
        });
        return 1;
    }

    const QJsonArray pages = job.value(QStringLiteral("pages")).toArray();
    const bool preprocess = job.value(QStringLiteral("preprocess")).toBool(true);
    const bool pooledRaster = job.value(QStringLiteral("pooled_raster")).toBool(false);
    const double explicitZoom = job.value(QStringLiteral("zoom")).toDouble(0.0);
    const int defaultBrightness = job.value(QStringLiteral("brightness")).toInt(0);
    const int defaultContrast = job.value(QStringLiteral("contrast")).toInt(0);
    const QJsonObject pageAdjustments = job.value(QStringLiteral("page_adjustments")).toObject();

    auto resolveAdjustment = [&](int pageIdx, int& outBrightness, int& outContrast) {
        outBrightness = defaultBrightness;
        outContrast = defaultContrast;
        const QString key = QString::number(pageIdx);
        if (pageAdjustments.contains(key) && pageAdjustments.value(key).isObject()) {
            const QJsonObject adj = pageAdjustments.value(key).toObject();
            outBrightness = adj.value(QStringLiteral("brightness")).toInt(defaultBrightness);
            outContrast = adj.value(QStringLiteral("contrast")).toInt(defaultContrast);
        }
    };

    try {
        leaflet::ocr::OnnxOcrEngine ocr;
        ocr.initialize();

        if (pooledRaster) {
            for (int i = 0; i < pages.size(); ++i) {
                const int pno = pages[i].toInt();
                emitJsonLine(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("raster")},
                    {QStringLiteral("page"), pno},
                    {QStringLiteral("target"), kTargetLongPx},
                });
                const QByteArray hdrBytes = readStdinLine();
                const QJsonObject hdr = QJsonDocument::fromJson(hdrBytes).object();
                if (hdr.isEmpty() || hdr.contains(QStringLiteral("error"))) {
                    throw std::runtime_error(
                        hdr.value(QStringLiteral("error")).toString(QStringLiteral("Invalid pooled raster header")).toUtf8().constData());
                }
                const int w = hdr.value(QStringLiteral("width")).toInt();
                const int h = hdr.value(QStringLiteral("height")).toInt();
                const double zoom = hdr.value(QStringLiteral("zoom")).toDouble();
                const size_t size = static_cast<size_t>(hdr.value(QStringLiteral("size")).toInteger());
                const size_t expected = static_cast<size_t>(w) * h * 3;
                if (w <= 0 || h <= 0 || !(zoom > 0.0 && zoom <= 64.0) || size != expected || size > kMaxPageBytes) {
                    throw std::runtime_error("Invalid pooled OCR raster response");
                }
                leaflet::ocr::RgbImage img;
                img.w = w;
                img.h = h;
                img.data.resize(size);
                if (!readExactStdin(img.data.data(), size)) {
                    throw std::runtime_error("Incomplete pooled OCR raster response");
                }
                int adjB = 0;
                int adjC = 0;
                resolveAdjustment(pno, adjB, adjC);
                if (adjB != 0 || adjC != 0) {
                    leaflet::ocr::applyBrightnessContrast(img, adjB, adjC);
                }
                const auto items = ocr.recognizePage(img, zoom, preprocess);
                emitJsonLine(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("page")},
                    {QStringLiteral("page"), pno},
                    {QStringLiteral("items"), itemsToJson(items)},
                });
                emitJsonLine(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("progress")},
                    {QStringLiteral("done"), i + 1},
                    {QStringLiteral("total"), pages.size()},
                });
            }
        } else {
            QString dllErr;
            if (!ensureMuPdfDllLoaded(&dllErr)) {
                throw std::runtime_error(dllErr.toUtf8().constData());
            }
            const QByteArray pathUtf8 = job.value(QStringLiteral("path")).toString().toUtf8();
            DocGuard doc(mupdf::ll_pdf_open_document(pathUtf8.constData()));
            if (mupdf::ll_pdf_needs_password(doc.ptr)) {
                const QByteArray pw = job.value(QStringLiteral("password")).toString().toUtf8();
                if (pw.isEmpty() || !mupdf::ll_pdf_authenticate_password(doc.ptr, pw.constData())) {
                    throw std::runtime_error(trKo("암호화된 PDF의 비밀번호가 올바르지 않습니다.").toUtf8().constData());
                }
            }
            for (int i = 0; i < pages.size(); ++i) {
                const int pno = pages[i].toInt();
                double zoom = 1.0;
                auto img = renderPdfPage(doc.ptr, pno, explicitZoom, &zoom);
                int adjB = 0;
                int adjC = 0;
                resolveAdjustment(pno, adjB, adjC);
                if (adjB != 0 || adjC != 0) {
                    leaflet::ocr::applyBrightnessContrast(img, adjB, adjC);
                }
                const auto items = ocr.recognizePage(img, zoom, preprocess);
                emitJsonLine(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("page")},
                    {QStringLiteral("page"), pno},
                    {QStringLiteral("items"), itemsToJson(items)},
                });
                emitJsonLine(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("progress")},
                    {QStringLiteral("done"), i + 1},
                    {QStringLiteral("total"), pages.size()},
                });
            }
        }

        emitJsonLine(QJsonObject{{QStringLiteral("type"), QStringLiteral("done")}});
        return 0;
    } catch (const std::exception& e) {
        emitJsonLine(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("error")},
            {QStringLiteral("message"), QString::fromUtf8(e.what())},
        });
        return 1;
    } catch (...) {
        emitJsonLine(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("error")},
            {QStringLiteral("message"), trKo("알 수 없는 OCR 오류가 발생했습니다.")},
        });
        return 1;
    }
}

} // namespace

int main(int argc, char* argv[]) {
    preloadQtCoreFromParent();
    return runOcrWorker(argc, argv);
}
