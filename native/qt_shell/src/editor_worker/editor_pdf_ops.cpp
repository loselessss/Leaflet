#include "editor_pdf_ops.h"
#include "../i18n.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRectF>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUuid>
#include <QBuffer>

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
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace leaflet::editor {

namespace {

constexpr int kDefaultRasterizeDpi = 200;
constexpr int kMaxRasterizeDimension = 8192;
constexpr double kMaxRasterizePixels = 36000000.0;

// --- RAII wrappers for MuPDF objects ----------------------------------------

struct DocGuard {
    pdf_document* ptr = nullptr;
    explicit DocGuard(pdf_document* p = nullptr) noexcept : ptr(p) {}
    ~DocGuard() { reset(); }
    DocGuard(const DocGuard&) = delete;
    DocGuard& operator=(const DocGuard&) = delete;
    DocGuard(DocGuard&& o) noexcept : ptr(o.ptr) { o.ptr = nullptr; }
    DocGuard& operator=(DocGuard&& o) noexcept {
        if (this != &o) { reset(); ptr = o.ptr; o.ptr = nullptr; }
        return *this;
    }
    void reset(pdf_document* p = nullptr) noexcept {
        if (ptr) {
            try { mupdf::ll_pdf_drop_document(ptr); } catch (...) {}
            ptr = nullptr;
        }
        ptr = p;
    }
    pdf_document* get() const noexcept { return ptr; }
    explicit operator bool() const noexcept { return ptr != nullptr; }
};

struct PageGuard {
    pdf_page* ptr = nullptr;
    explicit PageGuard(pdf_page* p = nullptr) noexcept : ptr(p) {}
    ~PageGuard() { reset(); }
    PageGuard(const PageGuard&) = delete;
    PageGuard& operator=(const PageGuard&) = delete;
    void reset(pdf_page* p = nullptr) noexcept {
        if (ptr) {
            try { mupdf::ll_pdf_drop_page(ptr); } catch (...) {}
            ptr = nullptr;
        }
        ptr = p;
    }
    pdf_page* get() const noexcept { return ptr; }
};

struct ObjGuard {
    pdf_obj* ptr = nullptr;
    explicit ObjGuard(pdf_obj* p = nullptr) noexcept : ptr(p) {}
    ~ObjGuard() { reset(); }
    ObjGuard(const ObjGuard&) = delete;
    ObjGuard& operator=(const ObjGuard&) = delete;
    ObjGuard(ObjGuard&& o) noexcept : ptr(o.ptr) { o.ptr = nullptr; }
    ObjGuard& operator=(ObjGuard&& o) noexcept {
        if (this != &o) { reset(); ptr = o.ptr; o.ptr = nullptr; }
        return *this;
    }
    void reset(pdf_obj* p = nullptr) noexcept {
        if (ptr) {
            try { mupdf::ll_pdf_drop_obj(ptr); } catch (...) {}
            ptr = nullptr;
        }
        ptr = p;
    }
    pdf_obj* get() const noexcept { return ptr; }
    pdf_obj* release() noexcept { pdf_obj* p = ptr; ptr = nullptr; return p; }
};

struct BufGuard {
    fz_buffer* ptr = nullptr;
    explicit BufGuard(fz_buffer* p = nullptr) noexcept : ptr(p) {}
    ~BufGuard() {
        if (ptr) { try { mupdf::ll_fz_drop_buffer(ptr); } catch (...) {} }
    }
    BufGuard(const BufGuard&) = delete;
    BufGuard& operator=(const BufGuard&) = delete;
    fz_buffer* get() const noexcept { return ptr; }
};

struct FontGuard {
    fz_font* ptr = nullptr;
    explicit FontGuard(fz_font* p = nullptr) noexcept : ptr(p) {}
    ~FontGuard() {
        if (ptr) { try { mupdf::ll_fz_drop_font(ptr); } catch (...) {} }
    }
    FontGuard(const FontGuard&) = delete;
    FontGuard& operator=(const FontGuard&) = delete;
    fz_font* get() const noexcept { return ptr; }
};

struct PixGuard {
    fz_pixmap* ptr = nullptr;
    explicit PixGuard(fz_pixmap* p = nullptr) noexcept : ptr(p) {}
    ~PixGuard() {
        if (ptr) { try { mupdf::ll_fz_drop_pixmap(ptr); } catch (...) {} }
    }
    PixGuard(const PixGuard&) = delete;
    PixGuard& operator=(const PixGuard&) = delete;
    fz_pixmap* get() const noexcept { return ptr; }
};

struct ImageGuard {
    fz_image* ptr = nullptr;
    explicit ImageGuard(fz_image* p = nullptr) noexcept : ptr(p) {}
    ~ImageGuard() { reset(); }
    ImageGuard(const ImageGuard&) = delete;
    ImageGuard& operator=(const ImageGuard&) = delete;
    void reset(fz_image* p = nullptr) noexcept {
        if (ptr) {
            try { mupdf::ll_fz_drop_image(ptr); } catch (...) {}
            ptr = nullptr;
        }
        ptr = p;
    }
    fz_image* get() const noexcept { return ptr; }
};

struct StextGuard {
    fz_stext_page* ptr = nullptr;
    explicit StextGuard(fz_stext_page* p = nullptr) noexcept : ptr(p) {}
    ~StextGuard() {
        if (ptr) { try { mupdf::ll_fz_drop_stext_page(ptr); } catch (...) {} }
    }
    StextGuard(const StextGuard&) = delete;
    StextGuard& operator=(const StextGuard&) = delete;
    fz_stext_page* get() const noexcept { return ptr; }
};

struct OutlineGuard {
    fz_outline* ptr = nullptr;
    explicit OutlineGuard(fz_outline* p = nullptr) noexcept : ptr(p) {}
    ~OutlineGuard() {
        if (ptr) { try { mupdf::ll_fz_drop_outline(ptr); } catch (...) {} }
    }
    OutlineGuard(const OutlineGuard&) = delete;
    OutlineGuard& operator=(const OutlineGuard&) = delete;
    fz_outline* get() const noexcept { return ptr; }
};

struct GraftMapGuard {
    pdf_graft_map* ptr = nullptr;
    explicit GraftMapGuard(pdf_graft_map* p = nullptr) noexcept : ptr(p) {}
    ~GraftMapGuard() {
        if (ptr) { try { mupdf::ll_pdf_drop_graft_map(ptr); } catch (...) {} }
    }
    GraftMapGuard(const GraftMapGuard&) = delete;
    GraftMapGuard& operator=(const GraftMapGuard&) = delete;
    pdf_graft_map* get() const noexcept { return ptr; }
};

struct TempFileGuard {
    QString path;
    bool keep = false;
    explicit TempFileGuard(const QString& p = {}) : path(p) {}
    ~TempFileGuard() {
        if (!keep && !path.isEmpty()) {
            QFile::remove(path);
        }
    }
};

// --- Small helpers ----------------------------------------------------------

[[noreturn]] void fail(const QString& msg) {
    throw std::runtime_error(msg.toUtf8().constData());
}

std::string toUtf8(const QString& s) {
    const QByteArray b = s.toUtf8();
    return std::string(b.constData(), static_cast<size_t>(b.size()));
}

QString normalizeAbsPath(const QString& p) {
    const QFileInfo fi(p);
    const QString canon = fi.canonicalFilePath();
    if (!canon.isEmpty()) return QDir::cleanPath(canon);
    return QDir::cleanPath(fi.absoluteFilePath());
}

bool pathsEqual(const QString& a, const QString& b) {
    return normalizeAbsPath(a).compare(normalizeAbsPath(b), Qt::CaseInsensitive) == 0;
}

QString makeTempSibling(const QString& destPath, const QString& suffix) {
    const QFileInfo fi(destPath);
    const QString dir = fi.absolutePath();
    QDir().mkpath(dir);
    const QString token = QUuid::createUuid().toString(QUuid::Id128);
    return QDir(dir).filePath(QStringLiteral(".%1.%2.%3").arg(fi.fileName(), token, suffix));
}

void atomicReplaceFile(const QString& tmpPath, const QString& destPath) {
    const std::wstring wTmp = QDir::toNativeSeparators(tmpPath).toStdWString();
    const std::wstring wDest = QDir::toNativeSeparators(destPath).toStdWString();
    if (!MoveFileExW(wTmp.c_str(), wDest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        fail(trKo("파일 교체에 실패했습니다 (Win32 error %1).").arg(err));
    }
}

void writeBytesAtomic(const QByteArray& bytes, const QString& destPath) {
    const QString tmp = makeTempSibling(destPath, QStringLiteral("tmp"));
    TempFileGuard guard(tmp);
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fail(trKo("임시 파일을 열 수 없습니다: %1").arg(f.errorString()));
    }
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        fail(trKo("파일 쓰기에 실패했습니다: %1").arg(f.errorString()));
    }
    f.close();
    atomicReplaceFile(tmp, destPath);
    guard.keep = true;
}

void savePdfAtomic(pdf_document* doc, const QString& destPath, const pdf_write_options& opts) {
    const QString tmp = makeTempSibling(destPath, QStringLiteral("tmp"));
    TempFileGuard guard(tmp);
    const std::string utf8Tmp = toUtf8(tmp);
    mupdf::ll_pdf_save_document(doc, utf8Tmp.c_str(), &opts);
    atomicReplaceFile(tmp, destPath);
    guard.keep = true;
}

pdf_write_options defaultWriteOpts(int garbage = 1, bool deflate = true) {
    pdf_write_options opts{};
    opts.do_garbage = garbage;
    opts.do_compress = deflate ? 1 : 0;
    opts.do_compress_images = deflate ? 1 : 0;
    opts.do_compress_fonts = deflate ? 1 : 0;
    opts.do_encrypt = PDF_ENCRYPT_KEEP;
    return opts;
}

bool isDocEncrypted(pdf_document* doc) {
    if (!doc) return false;
    if (mupdf::ll_pdf_needs_password(doc)) return true;
    pdf_obj* trailer = mupdf::ll_pdf_trailer(doc);
    pdf_obj* encrypt = mupdf::ll_pdf_dict_gets(trailer, "Encrypt");
    return encrypt != nullptr;
}

bool authenticateIfProvided(pdf_document* doc, const QJsonObject& req) {
    if (!doc) return false;
    if (!mupdf::ll_pdf_needs_password(doc)) return true;
    const QString pw = req.value(QStringLiteral("password")).toString();
    if (pw.isEmpty()) return false;
    const std::string utf8Pw = toUtf8(pw);
    return mupdf::ll_pdf_authenticate_password(doc, utf8Pw.c_str()) != 0;
}

bool authenticateDocForPath(pdf_document* doc, const QJsonObject& req, const QString& filePath) {
    if (!doc) return false;
    if (!mupdf::ll_pdf_needs_password(doc)) return true;
    const QJsonObject pwMap = req.value(QStringLiteral("passwords")).toObject();
    QString pw;
    if (pwMap.contains(filePath)) {
        pw = pwMap.value(filePath).toString();
    } else if (!pwMap.isEmpty()) {
        for (auto it = pwMap.constBegin(); it != pwMap.constEnd(); ++it) {
            if (pathsEqual(it.key(), filePath)) {
                pw = it.value().toString();
                break;
            }
        }
    }
    if (pw.isEmpty()) {
        pw = req.value(QStringLiteral("password")).toString();
    }
    if (pw.isEmpty()) return false;
    const std::string utf8Pw = toUtf8(pw);
    return mupdf::ll_pdf_authenticate_password(doc, utf8Pw.c_str()) != 0;
}

QString describeEncryptionMethod(pdf_document* doc) {
    if (!doc) return trKo("표준 암호화");
    pdf_obj* trailer = mupdf::ll_pdf_trailer(doc);
    pdf_obj* enc = trailer ? mupdf::ll_pdf_dict_gets(trailer, "Encrypt") : nullptr;
    if (!enc || !mupdf::ll_pdf_is_dict(enc)) return trKo("표준 암호화");

    pdf_obj* vObj = mupdf::ll_pdf_dict_gets(enc, "V");
    const int v = vObj ? mupdf::ll_pdf_to_int(vObj) : 0;
    pdf_obj* lenObj = mupdf::ll_pdf_dict_gets(enc, "Length");
    int bits = lenObj ? mupdf::ll_pdf_to_int(lenObj) : 0;
    if (bits <= 0) {
        if (v == 1) bits = 40;
        else if (v >= 5) bits = 256;
        else bits = 128;
    }

    QString algo;
    if (pdf_obj* cf = mupdf::ll_pdf_dict_gets(enc, "CF"); cf && mupdf::ll_pdf_is_dict(cf)) {
        if (pdf_obj* stdCf = mupdf::ll_pdf_dict_gets(cf, "StdCF"); stdCf && mupdf::ll_pdf_is_dict(stdCf)) {
            if (pdf_obj* cfm = mupdf::ll_pdf_dict_gets(stdCf, "CFM"); cfm && mupdf::ll_pdf_is_name(cfm)) {
                const QString n = QString::fromUtf8(mupdf::ll_pdf_to_name(cfm));
                if (n.startsWith(QLatin1String("AES"), Qt::CaseInsensitive)) algo = QStringLiteral("AES");
                else if (n == QLatin1String("V2")) algo = QStringLiteral("RC4");
            }
        }
    }
    if (algo.isEmpty()) {
        if (v >= 5) algo = QStringLiteral("AES");
        else if (v >= 1 && v <= 3) algo = QStringLiteral("RC4");
    }
    if (!algo.isEmpty()) {
        return QStringLiteral("%1-bit %2").arg(bits).arg(algo);
    }
    return trKo("%1-bit 표준 암호화").arg(bits);
}

QString describeEditRestriction(pdf_document* doc, bool unlocked = false) {
    if (!doc) return trKo("유효하지 않은 PDF 문서입니다.");
    if (!unlocked && mupdf::ll_pdf_needs_password(doc)) {
        return trKo("열람 암호가 설정된 문서는 편집할 수 없습니다.\n\n"
            "원인: 열람 암호 인증이 완료되지 않았습니다.");
    }
    if (!mupdf::ll_pdf_has_permission(doc, FZ_PERMISSION_EDIT)) {
        struct PermItem { fz_permission flag; const char* label; };
        static constexpr PermItem kPerms[] = {
            {FZ_PERMISSION_PRINT, QT_TRANSLATE_NOOP("LeafletKorean", "인쇄")},
            {FZ_PERMISSION_EDIT, QT_TRANSLATE_NOOP("LeafletKorean", "문서 수정")},
            {FZ_PERMISSION_ANNOTATE, QT_TRANSLATE_NOOP("LeafletKorean", "주석")},
            {FZ_PERMISSION_COPY, QT_TRANSLATE_NOOP("LeafletKorean", "복사")},
            {FZ_PERMISSION_FORM, QT_TRANSLATE_NOOP("LeafletKorean", "양식 입력")},
        };
        QStringList allowed;
        QStringList denied;
        for (const auto& item : kPerms) {
            if (mupdf::ll_pdf_has_permission(doc, item.flag)) {
                allowed.append(trKo(item.label));
            } else {
                denied.append(trKo(item.label));
            }
        }
        return trKo("이 PDF는 문서 수정 권한이 제한되어 편집할 수 없습니다.\n\n"
                   "원인: 소유자 암호(권한 제한)가 설정된 문서입니다 (%1).\n"
                   "• 허용된 권한: %2\n"
                   "• 제한된 권한: %3")
            .arg(describeEncryptionMethod(doc),
                 allowed.isEmpty() ? trKo("없음") : allowed.join(QStringLiteral(", ")),
                 denied.isEmpty() ? trKo("문서 수정") : denied.join(QStringLiteral(", ")));
    }
    return {};
}

void ensureEditable(pdf_document* doc, bool unlocked = false) {
    const QString reason = describeEditRestriction(doc, unlocked);
    if (!reason.isEmpty()) fail(reason);
}

bool isAsciiOnly(const QString& text) {
    for (const QChar ch : text) {
        if (ch.unicode() > 0x7F) return false;
    }
    return true;
}

QByteArray formatDouble(double v) {
    if (!std::isfinite(v)) v = 0.0;
    QByteArray out = QByteArray::number(v, 'f', 4);
    while (out.contains('.') && out.endsWith('0')) out.chop(1);
    if (out.endsWith('.')) out.chop(1);
    if (out == "-0") out = "0";
    return out;
}

QByteArray escapePdfLiteral(const QString& text) {
    QByteArray out;
    out.append('(');
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        if (u == '\\' || u == '(' || u == ')') {
            out.append('\\');
            out.append(static_cast<char>(u));
        } else if (u == '\n') {
            out.append("\\n");
        } else if (u == '\r') {
            out.append("\\r");
        } else if (u == '\t') {
            out.append("\\t");
        } else if (u < 0x80) {
            out.append(static_cast<char>(u));
        } else {
            out.append('?');
        }
    }
    out.append(')');
    return out;
}

QByteArray encodeUtf16BeHex(const QString& text) {
    static const char kHex[] = "0123456789abcdef";
    QByteArray out;
    out.reserve(text.size() * 4 + 2);
    out.append('<');
    for (int i = 0; i < text.size(); ++i) {
        const ushort u = text[i].unicode();
        out.append(kHex[(u >> 12) & 0xF]);
        out.append(kHex[(u >> 8) & 0xF]);
        out.append(kHex[(u >> 4) & 0xF]);
        out.append(kHex[u & 0xF]);
    }
    out.append('>');
    return out;
}

QByteArray encodeTextForFont(const QString& text, bool useCjk) {
    return useCjk ? encodeUtf16BeHex(text) : escapePdfLiteral(text);
}

// Returns PDF resource name (without leading '/') for the requested font on a page.
QByteArray ensurePageFont(pdf_document* doc, pdf_obj* pageObj, bool useCjk) {
    pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
    if (!res || !mupdf::ll_pdf_is_dict(res)) {
        res = mupdf::ll_pdf_dict_puts_dict(pageObj, "Resources", 4);
    }
    pdf_obj* fonts = mupdf::ll_pdf_dict_gets(res, "Font");
    if (!fonts || !mupdf::ll_pdf_is_dict(fonts)) {
        fonts = mupdf::ll_pdf_dict_puts_dict(res, "Font", 4);
    }
    const char* name = useCjk ? "LflKor" : "LflHelv";
    if (mupdf::ll_pdf_dict_gets(fonts, name)) {
        return QByteArray(name);
    }
    ObjGuard fontObj;
    if (useCjk) {
        FontGuard f(mupdf::ll_fz_new_cjk_font(FZ_ADOBE_KOREA));
        fontObj.reset(mupdf::ll_pdf_add_cjk_font(doc, f.get(), FZ_ADOBE_KOREA, 0, 0));
    } else {
        FontGuard f(mupdf::ll_fz_new_base14_font("Helvetica"));
        fontObj.reset(mupdf::ll_pdf_add_simple_font(doc, f.get(), PDF_SIMPLE_ENCODING_LATIN));
    }
    mupdf::ll_pdf_dict_puts(fonts, name, fontObj.get());
    return QByteArray(name);
}

QByteArray ensureExtGStateOpacity(pdf_document* doc, pdf_obj* pageObj, double opacity) {
    pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
    if (!res || !mupdf::ll_pdf_is_dict(res)) {
        res = mupdf::ll_pdf_dict_puts_dict(pageObj, "Resources", 4);
    }
    pdf_obj* gsDict = mupdf::ll_pdf_dict_gets(res, "ExtGState");
    if (!gsDict || !mupdf::ll_pdf_is_dict(gsDict)) {
        gsDict = mupdf::ll_pdf_dict_puts_dict(res, "ExtGState", 2);
    }
    const int pct = qBound(1, static_cast<int>(std::lround(opacity * 100.0)), 100);
    const QByteArray name = "LflGS" + QByteArray::number(pct);
    if (!mupdf::ll_pdf_dict_gets(gsDict, name.constData())) {
        ObjGuard gs(mupdf::ll_pdf_new_dict(doc, 3));
        mupdf::ll_pdf_dict_puts_drop(gs.get(), "Type", mupdf::ll_pdf_new_name("ExtGState"));
        mupdf::ll_pdf_dict_puts_drop(gs.get(), "ca", mupdf::ll_pdf_new_real(static_cast<float>(opacity)));
        mupdf::ll_pdf_dict_puts_drop(gs.get(), "CA", mupdf::ll_pdf_new_real(static_cast<float>(opacity)));
        ObjGuard gsRef(mupdf::ll_pdf_add_object(doc, gs.get()));
        mupdf::ll_pdf_dict_puts(gsDict, name.constData(), gsRef.get());
    }
    return name;
}

double measureTextWidth(const QString& text, double fontSize, bool useCjk) {
    FontGuard font(useCjk
                       ? mupdf::ll_fz_new_cjk_font(FZ_ADOBE_KOREA)
                       : mupdf::ll_fz_new_base14_font("Helvetica"));
    double total = 0.0;
    const auto ucs4 = text.toUcs4();
    for (const uint uc : ucs4) {
        const int gid = mupdf::ll_fz_encode_character(font.get(), static_cast<int>(uc));
        if (gid >= 0) {
            total += static_cast<double>(mupdf::ll_fz_advance_glyph(font.get(), gid, 0));
        } else {
            total += (uc > 0x7F) ? 1.0 : 0.5;
        }
    }
    return total * fontSize;
}

void wrapContentsBoundary(pdf_document* doc, pdf_obj* pageObj, const QByteArray& prefix, const QByteArray& suffix) {
    pdf_obj* contents = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
    if (!contents) return;

    auto makeStreamRef = [&](const QByteArray& bytes) {
        BufGuard buf(mupdf::ll_fz_new_buffer(static_cast<size_t>(bytes.size()) + 1));
        if (!bytes.isEmpty()) {
            mupdf::ll_fz_append_data(buf.get(), bytes.constData(), static_cast<size_t>(bytes.size()));
        }
        ObjGuard dict(mupdf::ll_pdf_new_dict(doc, 1));
        return ObjGuard(mupdf::ll_pdf_add_stream(doc, buf.get(), dict.get(), 0));
    };

    ObjGuard preRef = makeStreamRef(prefix);
    ObjGuard sufRef = makeStreamRef(suffix);

    if (mupdf::ll_pdf_is_array(contents)) {
        const int n = mupdf::ll_pdf_array_len(contents);
        ObjGuard arr(mupdf::ll_pdf_new_array(doc, n + 2));
        mupdf::ll_pdf_array_push(arr.get(), preRef.get());
        for (int i = 0; i < n; ++i) {
            if (pdf_obj* item = mupdf::ll_pdf_array_get(contents, i)) {
                mupdf::ll_pdf_array_push(arr.get(), item);
            }
        }
        mupdf::ll_pdf_array_push(arr.get(), sufRef.get());
        mupdf::ll_pdf_dict_puts(pageObj, "Contents", arr.get());
    } else {
        ObjGuard arr(mupdf::ll_pdf_new_array(doc, 3));
        mupdf::ll_pdf_array_push(arr.get(), preRef.get());
        mupdf::ll_pdf_array_push(arr.get(), contents);
        mupdf::ll_pdf_array_push(arr.get(), sufRef.get());
        mupdf::ll_pdf_dict_puts(pageObj, "Contents", arr.get());
    }
}

void ensureExistingContentsIsolated(pdf_document* doc, pdf_obj* pageObj) {
    pdf_obj* contents = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
    if (!contents) return;

    if (mupdf::ll_pdf_is_array(contents) && mupdf::ll_pdf_array_len(contents) >= 2) {
        pdf_obj* first = mupdf::ll_pdf_array_get(contents, 0);
        if (first && mupdf::ll_pdf_is_indirect(first)) {
            try {
                BufGuard buf(mupdf::ll_pdf_load_stream(first));
                unsigned char* raw = nullptr;
                const size_t len = mupdf::ll_fz_buffer_storage(buf.get(), &raw);
                static constexpr char kMarker[] = "%leaflet-iso\n";
                constexpr size_t kMarkerLen = sizeof(kMarker) - 1;
                if (raw && len >= kMarkerLen && std::memcmp(raw, kMarker, kMarkerLen) == 0) {
                    return;
                }
            } catch (...) {}
        }
    }
    wrapContentsBoundary(doc, pageObj, "%leaflet-iso\nq\n", "\nQ\n");
}

void appendOverlayStream(pdf_document* doc, pdf_obj* pageObj, const QByteArray& data) {
    // Isolate existing page streams once at the array boundary so overlays stay O(1) and balanced.
    BufGuard buf(mupdf::ll_fz_new_buffer(static_cast<size_t>(data.size()) + 16));
    const QByteArray wrapped = "q\n" + data + "\nQ\n";
    mupdf::ll_fz_append_data(buf.get(), wrapped.constData(), static_cast<size_t>(wrapped.size()));

    ObjGuard dict(mupdf::ll_pdf_new_dict(doc, 1));
    ObjGuard streamRef(mupdf::ll_pdf_add_stream(doc, buf.get(), dict.get(), 0));

    pdf_obj* contents = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
    if (!contents) {
        mupdf::ll_pdf_dict_puts(pageObj, "Contents", streamRef.get());
    } else {
        ensureExistingContentsIsolated(doc, pageObj);
        pdf_obj* isolated = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
        if (isolated && mupdf::ll_pdf_is_array(isolated)) {
            mupdf::ll_pdf_array_push(isolated, streamRef.get());
        } else {
            ObjGuard arr(mupdf::ll_pdf_new_array(doc, 2));
            if (isolated) mupdf::ll_pdf_array_push(arr.get(), isolated);
            mupdf::ll_pdf_array_push(arr.get(), streamRef.get());
            mupdf::ll_pdf_dict_puts(pageObj, "Contents", arr.get());
        }
    }
}

void setPageBox(pdf_obj* pageObj, const char* key, fz_rect r) {
    ObjGuard keyObj(mupdf::ll_pdf_new_name(key));
    mupdf::ll_pdf_dict_put_rect(pageObj, keyObj.get(), r);
}

fz_matrix displayToPdfMatrix(pdf_page* page, fz_rect* displayRectOut = nullptr) {
    fz_rect box{};
    fz_matrix ctm{};
    mupdf::ll_pdf_page_transform(page, &box, &ctm);
    if (displayRectOut) *displayRectOut = box;
    return mupdf::ll_fz_invert_matrix(ctm);
}

fz_point xformPt(fz_point p, fz_matrix m) {
    return mupdf::ll_fz_transform_point(p, m);
}

fz_rect xformRect(fz_rect r, fz_matrix m) {
    return mupdf::ll_fz_transform_rect(r, m);
}

void validatePageIndex(pdf_document* doc, int page) {
    const int n = mupdf::ll_pdf_count_pages(doc);
    if (page < 0 || page >= n) {
        fail(trKo("페이지 범위를 확인하세요."));
    }
}

std::vector<int> parsePageArray(const QJsonValue& val, int pageCount) {
    std::vector<int> pages;
    for (const auto& item : val.toArray()) {
        const int p = item.toInt(-1);
        if (p < 0 || p >= pageCount) {
            fail(trKo("페이지 범위를 확인하세요."));
        }
        pages.push_back(p);
    }
    return pages;
}

// --- Bookmarks (TOC / PDF Outlines) -----------------------------------------

struct TocEntry {
    int level = 1;
    QString title;
    int page1 = 1; // 1-based page number
};

void collectOutline(fz_outline* node, int level, std::vector<TocEntry>& out) {
    for (fz_outline* cur = node; cur; cur = cur->next) {
        TocEntry e;
        e.level = level;
        e.title = cur->title ? QString::fromUtf8(cur->title) : QString();
        e.page1 = (cur->page.page >= 0) ? (cur->page.page + 1) : 1;
        out.push_back(e);
        if (cur->down) {
            collectOutline(cur->down, level + 1, out);
        }
    }
}

std::vector<TocEntry> loadToc(pdf_document* doc) {
    std::vector<TocEntry> toc;
    try {
        OutlineGuard root(mupdf::ll_pdf_load_outline(doc));
        collectOutline(root.get(), 1, toc);
    } catch (...) {
        // Damaged outline must not block viewing or editing.
    }
    return toc;
}

void saveToc(pdf_document* doc, const std::vector<TocEntry>& toc) {
    pdf_obj* root = mupdf::ll_pdf_dict_gets(mupdf::ll_pdf_trailer(doc), "Root");
    if (!root) fail(trKo("PDF 카탈로그(Root)를 찾을 수 없습니다."));

    if (toc.empty()) {
        mupdf::ll_pdf_dict_dels(root, "Outlines");
        return;
    }

    const int pageCount = mupdf::ll_pdf_count_pages(doc);

    struct OutlineNode {
        TocEntry entry;
        ObjGuard dict;
        ObjGuard ref;
        int parent = -1;
        int prev = -1;
        int next = -1;
        std::vector<int> children;
    };

    std::vector<OutlineNode> nodes;
    nodes.reserve(toc.size());
    for (const auto& e : toc) {
        OutlineNode n;
        n.entry = e;
        n.dict.reset(mupdf::ll_pdf_new_dict(doc, 6));
        n.ref.reset(mupdf::ll_pdf_add_object(doc, n.dict.get()));
        nodes.push_back(std::move(n));
    }

    ObjGuard outlinesDict(mupdf::ll_pdf_new_dict(doc, 4));
    ObjGuard outlinesRef(mupdf::ll_pdf_add_object(doc, outlinesDict.get()));

    // Build parent/child links using a level stack (index into nodes).
    std::vector<int> stack;
    std::vector<int> topChildren;
    for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
        const int lvl = std::max(1, nodes[i].entry.level);
        while (static_cast<int>(stack.size()) >= lvl) {
            stack.pop_back();
        }
        auto& siblings = stack.empty() ? topChildren : nodes[stack.back()].children;
        nodes[i].parent = stack.empty() ? -1 : stack.back();
        if (!siblings.empty()) {
            const int prevIdx = siblings.back();
            nodes[prevIdx].next = i;
            nodes[i].prev = prevIdx;
        }
        siblings.push_back(i);
        stack.push_back(i);
    }

    std::function<int(int)> fillSubtreeCount = [&](int idx) -> int {
        int count = 0;
        for (const int ch : nodes[idx].children) {
            count += 1 + fillSubtreeCount(ch);
        }
        pdf_obj* d = nodes[idx].dict.get();
        const std::string titleUtf8 = toUtf8(nodes[idx].entry.title);
        mupdf::ll_pdf_dict_puts_drop(d, "Title", mupdf::ll_pdf_new_text_string(titleUtf8.c_str()));
        mupdf::ll_pdf_dict_puts(d, "Parent", nodes[idx].parent >= 0 ? nodes[nodes[idx].parent].ref.get() : outlinesRef.get());
        if (nodes[idx].prev >= 0) mupdf::ll_pdf_dict_puts(d, "Prev", nodes[nodes[idx].prev].ref.get());
        if (nodes[idx].next >= 0) mupdf::ll_pdf_dict_puts(d, "Next", nodes[nodes[idx].next].ref.get());
        if (!nodes[idx].children.empty()) {
            mupdf::ll_pdf_dict_puts(d, "First", nodes[nodes[idx].children.front()].ref.get());
            mupdf::ll_pdf_dict_puts(d, "Last", nodes[nodes[idx].children.back()].ref.get());
            mupdf::ll_pdf_dict_puts_drop(d, "Count", mupdf::ll_pdf_new_int(count));
        }
        const int p0 = qBound(0, nodes[idx].entry.page1 - 1, std::max(0, pageCount - 1));
        if (pageCount > 0) {
            pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, p0);
            ObjGuard dest(mupdf::ll_pdf_new_array(doc, 5));
            mupdf::ll_pdf_array_push(dest.get(), pageObj);
            mupdf::ll_pdf_array_push_drop(dest.get(), mupdf::ll_pdf_new_name("XYZ"));
            mupdf::ll_pdf_array_push(dest.get(), PDF_NULL);
            mupdf::ll_pdf_array_push(dest.get(), PDF_NULL);
            mupdf::ll_pdf_array_push(dest.get(), PDF_NULL);
            mupdf::ll_pdf_dict_puts(d, "Dest", dest.get());
        }
        return count;
    };

    int totalCount = 0;
    for (const int idx : topChildren) {
        totalCount += 1 + fillSubtreeCount(idx);
    }
    mupdf::ll_pdf_dict_puts_drop(outlinesDict.get(), "Type", mupdf::ll_pdf_new_name("Outlines"));
    if (!topChildren.empty()) {
        mupdf::ll_pdf_dict_puts(outlinesDict.get(), "First", nodes[topChildren.front()].ref.get());
        mupdf::ll_pdf_dict_puts(outlinesDict.get(), "Last", nodes[topChildren.back()].ref.get());
        mupdf::ll_pdf_dict_puts_drop(outlinesDict.get(), "Count", mupdf::ll_pdf_new_int(totalCount));
    }
    mupdf::ll_pdf_dict_puts(root, "Outlines", outlinesRef.get());
}

// --- Span extraction (matching core.py:spans) -------------------------------

struct SpanInfo {
    QString text;
    fz_rect bbox{};
    fz_point origin{};
    double size = 12.0;
    double r = 0.0, g = 0.0, b = 0.0;
    bool isScanned = false;
};

bool rectsIntersect(fz_rect a, fz_rect b) noexcept {
    return !(a.x1 <= b.x0 || a.x0 >= b.x1 || a.y1 <= b.y0 || a.y0 >= b.y1);
}

std::vector<SpanInfo> extractSpans(pdf_document* doc, int pageIndex) {
    validatePageIndex(doc, pageIndex);
    fz_stext_options opts{};
    opts.flags = FZ_STEXT_PRESERVE_WHITESPACE | FZ_STEXT_PRESERVE_IMAGES;
    StextGuard stext(mupdf::ll_fz_new_stext_page_from_page_number(
        reinterpret_cast<fz_document*>(doc), pageIndex, &opts));
    std::vector<fz_rect> imageBoxes;
    for (fz_stext_block* blk = stext.get()->first_block; blk; blk = blk->next) {
        if (blk->type == FZ_STEXT_BLOCK_IMAGE) {
            imageBoxes.push_back(blk->bbox);
        }
    }
    std::vector<SpanInfo> spans;
    for (fz_stext_block* blk = stext.get()->first_block; blk; blk = blk->next) {
        if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
        for (fz_stext_line* line = blk->u.t.first_line; line; line = line->next) {
            bool hasCur = false;
            SpanInfo cur{};
            fz_font* curFont = nullptr;
            uint32_t curArgb = 0;
            float curSize = 0.0f;

            auto flush = [&]() {
                if (hasCur && !cur.text.trimmed().isEmpty()) {
                    for (const fz_rect& ib : imageBoxes) {
                        if (rectsIntersect(cur.bbox, ib)) {
                            cur.isScanned = true;
                            break;
                        }
                    }
                    spans.push_back(cur);
                }
                hasCur = false;
                cur = SpanInfo{};
            };

            for (fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                const bool sameRun = hasCur && ch->font == curFont && ch->argb == curArgb &&
                                     std::fabs(ch->size - curSize) < 0.05f;
                const fz_rect cr = mupdf::ll_fz_rect_from_quad(ch->quad);
                if (!sameRun) {
                    flush();
                    hasCur = true;
                    curFont = ch->font;
                    curArgb = ch->argb;
                    curSize = ch->size;
                    cur.origin = ch->origin;
                    cur.bbox = cr;
                    cur.size = static_cast<double>(ch->size);
                    cur.r = ((ch->argb >> 16) & 0xFF) / 255.0;
                    cur.g = ((ch->argb >> 8) & 0xFF) / 255.0;
                    cur.b = (ch->argb & 0xFF) / 255.0;
                } else {
                    cur.bbox = mupdf::ll_fz_union_rect(cur.bbox, cr);
                }
                cur.text.append(QString::fromUcs4(reinterpret_cast<const char32_t*>(&ch->c), 1));
            }
            flush();
        }
    }
    return spans;
}

void drawFilledRectOverlay(pdf_document* doc, int pageIndex, fz_rect dispRect, double r, double g, double b) {
    validatePageIndex(doc, pageIndex);
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_matrix inv = displayToPdfMatrix(page.get());
    page.reset();

    fz_rect pdfRect = xformRect(dispRect, inv);
    if (pdfRect.x0 > pdfRect.x1) std::swap(pdfRect.x0, pdfRect.x1);
    if (pdfRect.y0 > pdfRect.y1) std::swap(pdfRect.y0, pdfRect.y1);
    const double w = static_cast<double>(pdfRect.x1 - pdfRect.x0);
    const double h = static_cast<double>(pdfRect.y1 - pdfRect.y0);
    if (w <= 0.0 || h <= 0.0) return;

    const QByteArray stream = formatDouble(r) + " " + formatDouble(g) + " " + formatDouble(b) + " rg\n" +
                              formatDouble(pdfRect.x0) + " " + formatDouble(pdfRect.y0) + " " +
                              formatDouble(w) + " " + formatDouble(h) + " re f\n";
    appendOverlayStream(doc, mupdf::ll_pdf_lookup_page_obj(doc, pageIndex), stream);
}

void sampleBgFg(pdf_document* doc, int pageIndex, fz_rect bbox, double bg[3], double fg[3]) {
    bg[0] = bg[1] = bg[2] = 1.0;
    fg[0] = fg[1] = fg[2] = 0.0;
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_rect bounds = mupdf::ll_pdf_bound_page(page.get(), FZ_CROP_BOX);
    const float pad = 4.0f;
    const fz_rect padded{bbox.x0 - pad, bbox.y0 - pad, bbox.x1 + pad, bbox.y1 + pad};
    const fz_rect outer = mupdf::ll_fz_intersect_rect(padded, bounds);
    if (outer.x1 <= outer.x0 || outer.y1 <= outer.y0) return;

    const fz_matrix ctm = mupdf::ll_fz_scale(2.0f, 2.0f);
    const fz_irect ibox = mupdf::ll_fz_round_rect(mupdf::ll_fz_transform_rect(outer, ctm));
    if (ibox.x1 <= ibox.x0 || ibox.y1 <= ibox.y0) return;
    if (static_cast<int64_t>(ibox.x1 - ibox.x0) * static_cast<int64_t>(ibox.y1 - ibox.y0) > 4000000) return;

    PixGuard pix(mupdf::ll_fz_new_pixmap_with_bbox(mupdf::ll_fz_device_rgb(), ibox, nullptr, 0));
    mupdf::ll_fz_clear_pixmap_with_value(pix.get(), 0xFF);
    fz_device* dev = mupdf::ll_fz_new_draw_device(ctm, pix.get());
    try {
        mupdf::ll_pdf_run_page(page.get(), dev, ctm, nullptr);
        mupdf::ll_fz_close_device(dev);
    } catch (...) {
        try { mupdf::ll_fz_drop_device(dev); } catch (...) {}
        return;
    }
    mupdf::ll_fz_drop_device(dev);

    const int w = pix.get()->w;
    const int h = pix.get()->h;
    const int stride = pix.get()->stride;
    const unsigned char* samples = pix.get()->samples;
    if (!samples || w <= 0 || h <= 0) return;

    float lo = 255.0f, hi = 0.0f;
    for (int y = 0; y < h; ++y) {
        const unsigned char* row = samples + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            const float lum = (row[x * 3 + 0] + row[x * 3 + 1] + row[x * 3 + 2]) / 3.0f;
            if (lum < lo) lo = lum;
            if (lum > hi) hi = lum;
        }
    }
    const float thresh = (lo + hi) * 0.5f;
    std::vector<uint8_t> br, bgc, bb, fr, fgc, fb;
    for (int y = 0; y < h; ++y) {
        const unsigned char* row = samples + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            const float lum = (row[x * 3 + 0] + row[x * 3 + 1] + row[x * 3 + 2]) / 3.0f;
            if (lum >= thresh) {
                br.push_back(row[x * 3 + 0]);
                bgc.push_back(row[x * 3 + 1]);
                bb.push_back(row[x * 3 + 2]);
            } else {
                fr.push_back(row[x * 3 + 0]);
                fgc.push_back(row[x * 3 + 1]);
                fb.push_back(row[x * 3 + 2]);
            }
        }
    }
    auto medianNorm = [](std::vector<uint8_t>& v, double fallback) -> double {
        if (v.empty()) return fallback;
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return static_cast<double>(v[v.size() / 2]) / 255.0;
    };
    if (!br.empty()) {
        bg[0] = medianNorm(br, 1.0);
        bg[1] = medianNorm(bgc, 1.0);
        bg[2] = medianNorm(bb, 1.0);
    }
    if (!fr.empty()) {
        fg[0] = medianNorm(fr, 0.0);
        fg[1] = medianNorm(fgc, 0.0);
        fg[2] = medianNorm(fb, 0.0);
        if ((fg[0] + fg[1] + fg[2]) / 3.0 > 0.55) {
            fg[0] = fg[1] = fg[2] = 0.0;
        }
    }
}

// --- Save option cleanup (matching save_options_core.py) --------------------

bool hasIllustratorData(pdf_document* doc) {
    auto checkOwner = [](pdf_obj* owner) -> bool {
        if (!owner) return false;
        pdf_obj* pi = mupdf::ll_pdf_dict_gets(owner, "PieceInfo");
        if (!pi || !mupdf::ll_pdf_is_dict(pi)) return false;
        return mupdf::ll_pdf_dict_gets(pi, "Illustrator") != nullptr;
    };
    pdf_obj* root = mupdf::ll_pdf_dict_gets(mupdf::ll_pdf_trailer(doc), "Root");
    if (checkOwner(root)) return true;
    const int n = mupdf::ll_pdf_count_pages(doc);
    for (int i = 0; i < n; ++i) {
        if (checkOwner(mupdf::ll_pdf_lookup_page_obj(doc, i))) return true;
    }
    return false;
}

void stripIllustratorData(pdf_document* doc) {
    auto stripOwner = [](pdf_obj* owner) {
        if (!owner) return;
        pdf_obj* pi = mupdf::ll_pdf_dict_gets(owner, "PieceInfo");
        if (pi && mupdf::ll_pdf_is_dict(pi)) {
            mupdf::ll_pdf_dict_dels(pi, "Illustrator");
        }
    };
    pdf_obj* root = mupdf::ll_pdf_dict_gets(mupdf::ll_pdf_trailer(doc), "Root");
    stripOwner(root);
    const int n = mupdf::ll_pdf_count_pages(doc);
    for (int i = 0; i < n; ++i) {
        stripOwner(mupdf::ll_pdf_lookup_page_obj(doc, i));
    }
}

void stripSaveInformation(pdf_document* doc, bool removeMetadata, bool removeEditingData, bool removeIllustrator) {
    if (removeMetadata) {
        pdf_obj* trailer = mupdf::ll_pdf_trailer(doc);
        mupdf::ll_pdf_dict_dels(trailer, "Info");
        pdf_obj* root = mupdf::ll_pdf_dict_gets(trailer, "Root");
        if (root) mupdf::ll_pdf_dict_dels(root, "Metadata");
    }
    if (removeEditingData) {
        const int n = mupdf::ll_pdf_count_pages(doc);
        for (int i = 0; i < n; ++i) {
            pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, i);
            mupdf::ll_pdf_dict_dels(pageObj, "SPDFObjects");
        }
    }
    if (removeIllustrator) {
        stripIllustratorData(doc);
    }
}

// --- PDF/A detection & PDF/A-2b export --------------------------------------

QString detectPdfAConformance(pdf_document* doc) {
    if (!doc) return {};
    pdf_obj* trailer = mupdf::ll_pdf_trailer(doc);
    pdf_obj* root = trailer ? mupdf::ll_pdf_dict_gets(trailer, "Root") : nullptr;
    if (!root) return {};

    // 1. Check XMP /Metadata stream for pdfaid:part and pdfaid:conformance.
    pdf_obj* meta = mupdf::ll_pdf_dict_gets(root, "Metadata");
    if (meta && mupdf::ll_pdf_is_stream(meta)) {
        try {
            BufGuard buf(mupdf::ll_pdf_load_stream(meta));
            unsigned char* raw = nullptr;
            const size_t len = mupdf::ll_fz_buffer_storage(buf.get(), &raw);
            if (raw && len > 0) {
                const QString xmp = QString::fromUtf8(
                    reinterpret_cast<const char*>(raw),
                    static_cast<int>(std::min<size_t>(len, 4 * 1024 * 1024)));
                static const QRegularExpression partTagRe(
                    QStringLiteral(R"(<(?:[A-Za-z0-9_.-]+:)?part[^>]*>\s*([1-4])\s*</(?:[A-Za-z0-9_.-]+:)?part>)"),
                    QRegularExpression::CaseInsensitiveOption);
                static const QRegularExpression partAttrRe(
                    QStringLiteral(R"(\b(?:[A-Za-z0-9_.-]+:)?part\s*=\s*["']\s*([1-4])\s*["'])"),
                    QRegularExpression::CaseInsensitiveOption);
                static const QRegularExpression confTagRe(
                    QStringLiteral(R"(<(?:[A-Za-z0-9_.-]+:)?conformance[^>]*>\s*([ABUEF])\s*</(?:[A-Za-z0-9_.-]+:)?conformance>)"),
                    QRegularExpression::CaseInsensitiveOption);
                static const QRegularExpression confAttrRe(
                    QStringLiteral(R"(\b(?:[A-Za-z0-9_.-]+:)?conformance\s*=\s*["']\s*([ABUEF])\s*["'])"),
                    QRegularExpression::CaseInsensitiveOption);
                if (xmp.contains(QStringLiteral("pdfa/ns/id"), Qt::CaseInsensitive) ||
                    xmp.contains(QStringLiteral("pdfaid:"), Qt::CaseInsensitive)) {
                    QString part;
                    if (auto m = partTagRe.match(xmp); m.hasMatch()) part = m.captured(1);
                    else if (auto m2 = partAttrRe.match(xmp); m2.hasMatch()) part = m2.captured(1);
                    if (!part.isEmpty()) {
                        QString conf;
                        if (auto cm = confTagRe.match(xmp); cm.hasMatch()) conf = cm.captured(1).toLower();
                        else if (auto cm2 = confAttrRe.match(xmp); cm2.hasMatch()) conf = cm2.captured(1).toLower();
                        return QStringLiteral("PDF/A-%1%2").arg(part, conf);
                    }
                }
            }
        } catch (...) {
            // Fall through to OutputIntents check if metadata stream is malformed.
        }
    }

    // 2. Fallback: check Catalog /OutputIntents for /S /GTS_PDFA1.
    pdf_obj* intents = mupdf::ll_pdf_dict_gets(root, "OutputIntents");
    if (intents && mupdf::ll_pdf_is_array(intents)) {
        const int n = mupdf::ll_pdf_array_len(intents);
        for (int i = 0; i < n; ++i) {
            pdf_obj* entry = mupdf::ll_pdf_array_get(intents, i);
            if (!entry || !mupdf::ll_pdf_is_dict(entry)) continue;
            pdf_obj* sub = mupdf::ll_pdf_dict_gets(entry, "S");
            if (sub && mupdf::ll_pdf_is_name(sub)) {
                const char* subName = mupdf::ll_pdf_to_name(sub);
                if (subName && std::strcmp(subName, "GTS_PDFA1") == 0) {
                    return QStringLiteral("PDF/A");
                }
            }
        }
    }

    return {};
}

QByteArray loadSystemSrgbIccProfile() {
    wchar_t sysDir[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    QString path;
    if (n > 0 && n < MAX_PATH) {
        path = QString::fromWCharArray(sysDir, static_cast<int>(n))
               + QStringLiteral("\\spool\\drivers\\color\\sRGB Color Space Profile.icm");
    } else {
        path = QStringLiteral("C:\\Windows\\System32\\spool\\drivers\\color\\sRGB Color Space Profile.icm");
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        fail(trKo("시스템 sRGB ICC 프로파일을 읽을 수 없어 PDF/A-2b로 저장할 수 없습니다: %1").arg(path));
    }
    const QByteArray bytes = f.readAll();
    if (bytes.size() < 128 || bytes.mid(36, 4) != QByteArray("acsp")) {
        fail(trKo("시스템 sRGB ICC 프로파일 형식이 올바르지 않습니다: %1").arg(path));
    }
    return bytes;
}

QByteArray xmlEscapeUtf8(const QString& s) {
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar ch : s) {
        switch (ch.unicode()) {
        case '&': out += QStringLiteral("&amp;"); break;
        case '<': out += QStringLiteral("&lt;"); break;
        case '>': out += QStringLiteral("&gt;"); break;
        case '"': out += QStringLiteral("&quot;"); break;
        case '\'': out += QStringLiteral("&apos;"); break;
        default:
            if (ch.unicode() >= 0x20 || ch == QLatin1Char('\t') ||
                ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
                out += ch;
            }
            break;
        }
    }
    return out.toUtf8();
}

QStringList findUnembeddedFonts(pdf_document* doc) {
    QStringList missing;
    if (!doc) return missing;
    QSet<QString> seenNames;
    QSet<int> visitedForms;

    std::function<void(pdf_obj*)> scanResources = [&](pdf_obj* res) {
        if (!res || !mupdf::ll_pdf_is_dict(res)) return;
        pdf_obj* fonts = mupdf::ll_pdf_dict_gets(res, "Font");
        if (fonts && mupdf::ll_pdf_is_dict(fonts)) {
            const int fc = mupdf::ll_pdf_dict_len(fonts);
            for (int i = 0; i < fc; ++i) {
                pdf_obj* font = mupdf::ll_pdf_dict_get_val(fonts, i);
                if (!font || !mupdf::ll_pdf_is_dict(font)) continue;
                pdf_obj* subObj = mupdf::ll_pdf_dict_gets(font, "Subtype");
                const char* sub = subObj ? mupdf::ll_pdf_to_name(subObj) : "";
                if (sub && std::strcmp(sub, "Type3") == 0) continue;

                pdf_obj* desc = nullptr;
                if (sub && std::strcmp(sub, "Type0") == 0) {
                    pdf_obj* kids = mupdf::ll_pdf_dict_gets(font, "DescendantFonts");
                    if (kids && mupdf::ll_pdf_is_array(kids) && mupdf::ll_pdf_array_len(kids) > 0) {
                        pdf_obj* cid = mupdf::ll_pdf_array_get(kids, 0);
                        if (cid && mupdf::ll_pdf_is_dict(cid)) {
                            desc = mupdf::ll_pdf_dict_gets(cid, "FontDescriptor");
                        }
                    }
                } else {
                    desc = mupdf::ll_pdf_dict_gets(font, "FontDescriptor");
                }
                const bool embedded = desc && mupdf::ll_pdf_is_dict(desc) &&
                                      (mupdf::ll_pdf_dict_gets(desc, "FontFile") != nullptr ||
                                       mupdf::ll_pdf_dict_gets(desc, "FontFile2") != nullptr ||
                                       mupdf::ll_pdf_dict_gets(desc, "FontFile3") != nullptr);
                if (!embedded) {
                    pdf_obj* bfObj = mupdf::ll_pdf_dict_gets(font, "BaseFont");
                    const QString bf = bfObj ? QString::fromUtf8(mupdf::ll_pdf_to_name(bfObj))
                                             : QStringLiteral("(unnamed)");
                    if (!seenNames.contains(bf)) {
                        seenNames.insert(bf);
                        missing.append(bf);
                    }
                }
            }
        }
        pdf_obj* xobjs = mupdf::ll_pdf_dict_gets(res, "XObject");
        if (xobjs && mupdf::ll_pdf_is_dict(xobjs)) {
            const int xc = mupdf::ll_pdf_dict_len(xobjs);
            for (int i = 0; i < xc; ++i) {
                pdf_obj* xobj = mupdf::ll_pdf_dict_get_val(xobjs, i);
                if (!xobj || !mupdf::ll_pdf_is_dict(xobj)) continue;
                pdf_obj* subObj = mupdf::ll_pdf_dict_gets(xobj, "Subtype");
                const char* sub = subObj ? mupdf::ll_pdf_to_name(subObj) : "";
                if (sub && std::strcmp(sub, "Form") == 0) {
                    const int xref = mupdf::ll_pdf_to_num(xobj);
                    if (xref > 0 && visitedForms.contains(xref)) continue;
                    if (xref > 0) visitedForms.insert(xref);
                    scanResources(mupdf::ll_pdf_dict_gets(xobj, "Resources"));
                }
            }
        }
    };

    const int n = mupdf::ll_pdf_count_pages(doc);
    for (int p = 0; p < n; ++p) {
        pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, p);
        if (pageObj) scanResources(mupdf::ll_pdf_dict_gets(pageObj, "Resources"));
    }
    return missing;
}

QString resolveWindowsStdFontFile(const QString& baseFont, bool* isSerif, bool* isMono, bool* isItalic) {
    QString name = baseFont;
    const int plus = name.indexOf(QLatin1Char('+'));
    if (plus >= 0) name = name.mid(plus + 1);
    const QString lower = name.toLower();
    const bool bold = lower.contains(QLatin1String("bold")) || lower.contains(QLatin1String("-bd")) ||
                      lower.contains(QLatin1String("black"));
    const bool italic = lower.contains(QLatin1String("italic")) || lower.contains(QLatin1String("oblique"));
    if (isItalic) *isItalic = italic;
    if (isSerif) *isSerif = false;
    if (isMono) *isMono = false;

    const char* file = nullptr;
    if (lower.startsWith(QLatin1String("helvetica")) || lower.startsWith(QLatin1String("arial"))) {
        file = (bold && italic) ? "arialbi.ttf" : (bold ? "arialbd.ttf" : (italic ? "ariali.ttf" : "arial.ttf"));
    } else if (lower.startsWith(QLatin1String("times"))) {
        if (isSerif) *isSerif = true;
        file = (bold && italic) ? "timesbi.ttf" : (bold ? "timesbd.ttf" : (italic ? "timesi.ttf" : "times.ttf"));
    } else if (lower.startsWith(QLatin1String("courier"))) {
        if (isMono) *isMono = true;
        file = (bold && italic) ? "courbi.ttf" : (bold ? "courbd.ttf" : (italic ? "couri.ttf" : "cour.ttf"));
    }
    if (!file) return {};
    wchar_t winDir[MAX_PATH] = {};
    const DWORD len = GetWindowsDirectoryW(winDir, MAX_PATH);
    const QString dir = (len > 0 && len < MAX_PATH)
                            ? (QString::fromWCharArray(winDir, static_cast<int>(len)) + QStringLiteral("\\Fonts\\"))
                            : QStringLiteral("C:\\Windows\\Fonts\\");
    const QString full = dir + QString::fromLatin1(file);
    return QFileInfo::exists(full) ? full : QString();
}

int embedMissingStandardFonts(pdf_document* doc) {
    if (!doc) return 0;
    int embeddedCount = 0;
    QHash<QString, pdf_obj*> fontStreamCache;
    std::vector<ObjGuard> streamGuards;
    QSet<int> visitedForms;

    auto loadFontStream = [&](const QString& path) -> pdf_obj* {
        if (fontStreamCache.contains(path)) return fontStreamCache.value(path);
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return nullptr;
        const QByteArray bytes = f.readAll();
        if (bytes.size() < 1024) return nullptr;
        BufGuard buf(mupdf::ll_fz_new_buffer_from_copied_data(
            reinterpret_cast<const unsigned char*>(bytes.constData()),
            static_cast<size_t>(bytes.size())));
        ObjGuard sdict(mupdf::ll_pdf_new_dict(doc, 1));
        mupdf::ll_pdf_dict_puts_drop(sdict.get(), "Length1", mupdf::ll_pdf_new_int(static_cast<int>(bytes.size())));
        ObjGuard sref(mupdf::ll_pdf_add_stream(doc, buf.get(), sdict.get(), 0));
        pdf_obj* rawRef = sref.get();
        streamGuards.push_back(std::move(sref));
        fontStreamCache.insert(path, rawRef);
        return rawRef;
    };

    std::function<void(pdf_obj*)> patchResources = [&](pdf_obj* res) {
        if (!res || !mupdf::ll_pdf_is_dict(res)) return;
        pdf_obj* fonts = mupdf::ll_pdf_dict_gets(res, "Font");
        if (fonts && mupdf::ll_pdf_is_dict(fonts)) {
            const int fc = mupdf::ll_pdf_dict_len(fonts);
            for (int i = 0; i < fc; ++i) {
                pdf_obj* font = mupdf::ll_pdf_dict_get_val(fonts, i);
                if (!font || !mupdf::ll_pdf_is_dict(font)) continue;
                pdf_obj* subObj = mupdf::ll_pdf_dict_gets(font, "Subtype");
                const char* sub = subObj ? mupdf::ll_pdf_to_name(subObj) : "";
                if (!sub || (std::strcmp(sub, "Type1") != 0 && std::strcmp(sub, "TrueType") != 0)) continue;

                pdf_obj* existingDesc = mupdf::ll_pdf_dict_gets(font, "FontDescriptor");
                const bool alreadyEmbedded = existingDesc && mupdf::ll_pdf_is_dict(existingDesc) &&
                                             (mupdf::ll_pdf_dict_gets(existingDesc, "FontFile") != nullptr ||
                                              mupdf::ll_pdf_dict_gets(existingDesc, "FontFile2") != nullptr ||
                                              mupdf::ll_pdf_dict_gets(existingDesc, "FontFile3") != nullptr);
                if (alreadyEmbedded) continue;

                pdf_obj* bfObj = mupdf::ll_pdf_dict_gets(font, "BaseFont");
                if (!bfObj) continue;
                const QString bf = QString::fromUtf8(mupdf::ll_pdf_to_name(bfObj));
                bool isSerif = false, isMono = false, isItalic = false;
                const QString ttfPath = resolveWindowsStdFontFile(bf, &isSerif, &isMono, &isItalic);
                if (ttfPath.isEmpty()) continue;

                pdf_obj* ffRef = loadFontStream(ttfPath);
                if (!ffRef) continue;

                ObjGuard desc(mupdf::ll_pdf_new_dict(doc, 10));
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "Type", mupdf::ll_pdf_new_name("FontDescriptor"));
                const std::string bfUtf8 = toUtf8(bf);
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "FontName", mupdf::ll_pdf_new_name(bfUtf8.c_str()));
                int flags = 32; // Nonsymbolic
                if (isMono) flags |= 1;
                if (isSerif) flags |= 2;
                if (isItalic) flags |= 64;
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "Flags", mupdf::ll_pdf_new_int(flags));
                ObjGuard bbox(mupdf::ll_pdf_new_array(doc, 4));
                mupdf::ll_pdf_array_push_drop(bbox.get(), mupdf::ll_pdf_new_int(-665));
                mupdf::ll_pdf_array_push_drop(bbox.get(), mupdf::ll_pdf_new_int(-325));
                mupdf::ll_pdf_array_push_drop(bbox.get(), mupdf::ll_pdf_new_int(2000));
                mupdf::ll_pdf_array_push_drop(bbox.get(), mupdf::ll_pdf_new_int(1006));
                mupdf::ll_pdf_dict_puts(desc.get(), "FontBBox", bbox.get());
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "ItalicAngle", mupdf::ll_pdf_new_int(isItalic ? -12 : 0));
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "Ascent", mupdf::ll_pdf_new_int(905));
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "Descent", mupdf::ll_pdf_new_int(-212));
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "CapHeight", mupdf::ll_pdf_new_int(716));
                mupdf::ll_pdf_dict_puts_drop(desc.get(), "StemV", mupdf::ll_pdf_new_int(80));
                mupdf::ll_pdf_dict_puts(desc.get(), "FontFile2", ffRef);
                ObjGuard descRef(mupdf::ll_pdf_add_object(doc, desc.get()));
                mupdf::ll_pdf_dict_puts(font, "FontDescriptor", descRef.get());
                mupdf::ll_pdf_dict_puts_drop(font, "Subtype", mupdf::ll_pdf_new_name("TrueType"));
                ++embeddedCount;
            }
        }
        pdf_obj* xobjs = mupdf::ll_pdf_dict_gets(res, "XObject");
        if (xobjs && mupdf::ll_pdf_is_dict(xobjs)) {
            const int xc = mupdf::ll_pdf_dict_len(xobjs);
            for (int i = 0; i < xc; ++i) {
                pdf_obj* xobj = mupdf::ll_pdf_dict_get_val(xobjs, i);
                if (!xobj || !mupdf::ll_pdf_is_dict(xobj)) continue;
                pdf_obj* subObj = mupdf::ll_pdf_dict_gets(xobj, "Subtype");
                const char* sub = subObj ? mupdf::ll_pdf_to_name(subObj) : "";
                if (sub && std::strcmp(sub, "Form") == 0) {
                    const int xref = mupdf::ll_pdf_to_num(xobj);
                    if (xref > 0 && visitedForms.contains(xref)) continue;
                    if (xref > 0) visitedForms.insert(xref);
                    patchResources(mupdf::ll_pdf_dict_gets(xobj, "Resources"));
                }
            }
        }
    };

    const int n = mupdf::ll_pdf_count_pages(doc);
    for (int p = 0; p < n; ++p) {
        pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, p);
        if (pageObj) patchResources(mupdf::ll_pdf_dict_gets(pageObj, "Resources"));
    }
    return embeddedCount;
}

void applyPdfA2bCompliance(pdf_document* doc, const QString& titleHint) {
    if (!doc) fail(trKo("유효하지 않은 PDF 문서입니다."));
    if (isDocEncrypted(doc)) {
        fail(trKo("암호로 보호된 PDF는 PDF/A 규격상 암호화가 금지되어 저장할 수 없습니다."));
    }

    embedMissingStandardFonts(doc);

    const QByteArray iccBytes = loadSystemSrgbIccProfile();

    pdf_obj* trailer = mupdf::ll_pdf_trailer(doc);
    mupdf::ll_pdf_dict_dels(trailer, "Encrypt");

    pdf_obj* root = mupdf::ll_pdf_dict_gets(trailer, "Root");
    if (!root || !mupdf::ll_pdf_is_dict(root)) {
        fail(trKo("PDF 카탈로그(Root)를 찾을 수 없습니다."));
    }

    // Strip forbidden/non-archival entries.
    mupdf::ll_pdf_dict_dels(root, "JavaScript");
    mupdf::ll_pdf_dict_dels(root, "AA");
    mupdf::ll_pdf_dict_dels(root, "Collection");
    mupdf::ll_pdf_dict_dels(root, "NeedsRendering");
    pdf_obj* names = mupdf::ll_pdf_dict_gets(root, "Names");
    if (names && mupdf::ll_pdf_is_dict(names)) {
        mupdf::ll_pdf_dict_dels(names, "JavaScript");
        mupdf::ll_pdf_dict_dels(names, "EmbeddedFiles");
    }
    stripSaveInformation(doc, false, true, true);

    // Attach sRGB ICC OutputIntent required for PDF/A-2b.
    BufGuard iccBuf(mupdf::ll_fz_new_buffer_from_copied_data(
        reinterpret_cast<const unsigned char*>(iccBytes.constData()),
        static_cast<size_t>(iccBytes.size())));
    ObjGuard iccDict(mupdf::ll_pdf_new_dict(doc, 3));
    mupdf::ll_pdf_dict_puts_drop(iccDict.get(), "N", mupdf::ll_pdf_new_int(3));
    mupdf::ll_pdf_dict_puts_drop(iccDict.get(), "Alternate", mupdf::ll_pdf_new_name("DeviceRGB"));
    ObjGuard iccRef(mupdf::ll_pdf_add_stream(doc, iccBuf.get(), iccDict.get(), 0));

    ObjGuard oiDict(mupdf::ll_pdf_new_dict(doc, 6));
    mupdf::ll_pdf_dict_puts_drop(oiDict.get(), "Type", mupdf::ll_pdf_new_name("OutputIntent"));
    mupdf::ll_pdf_dict_puts_drop(oiDict.get(), "S", mupdf::ll_pdf_new_name("GTS_PDFA1"));
    mupdf::ll_pdf_dict_puts_drop(oiDict.get(), "OutputConditionIdentifier", mupdf::ll_pdf_new_text_string("sRGB IEC61966-2.1"));
    mupdf::ll_pdf_dict_puts_drop(oiDict.get(), "RegistryName", mupdf::ll_pdf_new_text_string("http://www.color.org"));
    mupdf::ll_pdf_dict_puts_drop(oiDict.get(), "Info", mupdf::ll_pdf_new_text_string("sRGB IEC61966-2.1"));
    mupdf::ll_pdf_dict_puts(oiDict.get(), "DestOutputProfile", iccRef.get());
    ObjGuard oiRef(mupdf::ll_pdf_add_object(doc, oiDict.get()));

    ObjGuard intentsArr(mupdf::ll_pdf_new_array(doc, 1));
    mupdf::ll_pdf_array_push(intentsArr.get(), oiRef.get());
    mupdf::ll_pdf_dict_puts(root, "OutputIntents", intentsArr.get());

    // Sync /Info dictionary & embed uncompressed XMP /Metadata stream.
    QString title;
    pdf_obj* info = mupdf::ll_pdf_dict_gets(trailer, "Info");
    if (info && mupdf::ll_pdf_is_dict(info)) {
        pdf_obj* titleObj = mupdf::ll_pdf_dict_gets(info, "Title");
        if (titleObj) {
            const char* tStr = mupdf::ll_pdf_to_text_string(titleObj);
            if (tStr) title = QString::fromUtf8(tStr).trimmed();
        }
    }
    if (title.isEmpty()) title = titleHint.trimmed();

    const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
    const QString isoNow = nowUtc.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ"));
    const QString pdfNow = QStringLiteral("D:") + nowUtc.toString(QStringLiteral("yyyyMMddHHmmss")) + QStringLiteral("Z");

    ObjGuard newInfo(mupdf::ll_pdf_new_dict(doc, 6));
    if (!title.isEmpty()) {
        const std::string tUtf8 = toUtf8(title);
        mupdf::ll_pdf_dict_puts_drop(newInfo.get(), "Title", mupdf::ll_pdf_new_text_string(tUtf8.c_str()));
    }
    mupdf::ll_pdf_dict_puts_drop(newInfo.get(), "Creator", mupdf::ll_pdf_new_text_string("Leaflet"));
    mupdf::ll_pdf_dict_puts_drop(newInfo.get(), "Producer", mupdf::ll_pdf_new_text_string("Leaflet"));
    const std::string pdfNowUtf8 = toUtf8(pdfNow);
    mupdf::ll_pdf_dict_puts_drop(newInfo.get(), "CreationDate", mupdf::ll_pdf_new_text_string(pdfNowUtf8.c_str()));
    mupdf::ll_pdf_dict_puts_drop(newInfo.get(), "ModDate", mupdf::ll_pdf_new_text_string(pdfNowUtf8.c_str()));
    ObjGuard infoRef(mupdf::ll_pdf_add_object(doc, newInfo.get()));
    mupdf::ll_pdf_dict_puts(trailer, "Info", infoRef.get());

    const QByteArray escapedTitle = xmlEscapeUtf8(title);
    const QByteArray escapedIso = xmlEscapeUtf8(isoNow);
    QByteArray xmp;
    xmp.append("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n");
    xmp.append("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n");
    xmp.append("  <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n");
    xmp.append("    <rdf:Description rdf:about=\"\"\n");
    xmp.append("      xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\"\n");
    xmp.append("      xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n");
    xmp.append("      xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\"\n");
    xmp.append("      xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\">\n");
    xmp.append("      <pdfaid:part>2</pdfaid:part>\n");
    xmp.append("      <pdfaid:conformance>B</pdfaid:conformance>\n");
    xmp.append("      <dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">");
    xmp.append(escapedTitle);
    xmp.append("</rdf:li></rdf:Alt></dc:title>\n");
    xmp.append("      <pdf:Producer>Leaflet</pdf:Producer>\n");
    xmp.append("      <xmp:CreatorTool>Leaflet</xmp:CreatorTool>\n");
    xmp.append("      <xmp:CreateDate>");
    xmp.append(escapedIso);
    xmp.append("</xmp:CreateDate>\n");
    xmp.append("      <xmp:ModifyDate>");
    xmp.append(escapedIso);
    xmp.append("</xmp:ModifyDate>\n");
    xmp.append("    </rdf:Description>\n");
    xmp.append("  </rdf:RDF>\n");
    xmp.append("</x:xmpmeta>\n");
    xmp.append("<?xpacket end=\"w\"?>\n");

    BufGuard xmpBuf(mupdf::ll_fz_new_buffer_from_copied_data(
        reinterpret_cast<const unsigned char*>(xmp.constData()),
        static_cast<size_t>(xmp.size())));
    ObjGuard metaDict(mupdf::ll_pdf_new_dict(doc, 3));
    mupdf::ll_pdf_dict_puts_drop(metaDict.get(), "Type", mupdf::ll_pdf_new_name("Metadata"));
    mupdf::ll_pdf_dict_puts_drop(metaDict.get(), "Subtype", mupdf::ll_pdf_new_name("XML"));
    // Per ISO 19005-2 §6.6.2.1, XMP Metadata stream must be uncompressed.
    ObjGuard metaRef(mupdf::ll_pdf_add_stream(doc, xmpBuf.get(), metaDict.get(), 0));
    mupdf::ll_pdf_dict_puts(root, "Metadata", metaRef.get());
}

// --- Helper: add image page to a pdf_document -------------------------------

void addImagePage(pdf_document* dst, fz_image* image, double pageW, double pageH) {
    ObjGuard res(mupdf::ll_pdf_new_dict(dst, 2));
    ObjGuard xobjDict(mupdf::ll_pdf_new_dict(dst, 1));
    ObjGuard imgRef(mupdf::ll_pdf_add_image(dst, image));
    mupdf::ll_pdf_dict_puts(xobjDict.get(), "Im0", imgRef.get());
    mupdf::ll_pdf_dict_puts(res.get(), "XObject", xobjDict.get());

    const QByteArray streamData = "q " + formatDouble(pageW) + " 0 0 " + formatDouble(pageH) + " 0 0 cm /Im0 Do Q\n";
    BufGuard buf(mupdf::ll_fz_new_buffer(static_cast<size_t>(streamData.size())));
    mupdf::ll_fz_append_data(buf.get(), streamData.constData(), static_cast<size_t>(streamData.size()));

    const fz_rect mb{0.0f, 0.0f, static_cast<float>(pageW), static_cast<float>(pageH)};
    ObjGuard pageObj(mupdf::ll_pdf_add_page(dst, mb, 0, res.get(), buf.get()));
    mupdf::ll_pdf_insert_page(dst, -1, pageObj.get());
}

double detectPageOriginalDpi(pdf_document* doc, int pageIndex, double pageW, double pageH);

void applySecurityWriteOptions(pdf_write_options& wopts, const QString& action, const QJsonObject& req) {
    if (action == QLatin1String("decrypt")) {
        wopts.do_encrypt = PDF_ENCRYPT_NONE;
        return;
    }
    if (action == QLatin1String("encrypt")) {
        const QString userPw = req.value(QStringLiteral("user_password")).toString();
        QString ownerPw = req.value(QStringLiteral("owner_password")).toString();
        if (userPw.isEmpty() && ownerPw.isEmpty()) {
            fail(trKo("열람 암호 또는 권한 암호를 입력하세요."));
        }
        if (ownerPw.isEmpty()) ownerPw = userPw;
        const std::string uUtf8 = toUtf8(userPw);
        const std::string oUtf8 = toUtf8(ownerPw);
        if (uUtf8.size() >= sizeof(wopts.upwd_utf8) || oUtf8.size() >= sizeof(wopts.opwd_utf8)) {
            fail(trKo("암호가 너무 깁니다 (최대 127바이트)."));
        }
        wopts.do_encrypt = PDF_ENCRYPT_AES_256;
        std::memset(wopts.upwd_utf8, 0, sizeof(wopts.upwd_utf8));
        std::memset(wopts.opwd_utf8, 0, sizeof(wopts.opwd_utf8));
        std::memcpy(wopts.upwd_utf8, uUtf8.data(), uUtf8.size());
        std::memcpy(wopts.opwd_utf8, oUtf8.data(), oUtf8.size());
        int perms = PDF_PERM_ACCESSIBILITY;
        if (req.value(QStringLiteral("allow_print")).toBool(true)) {
            perms |= PDF_PERM_PRINT | PDF_PERM_PRINT_HQ;
        }
        if (req.value(QStringLiteral("allow_copy")).toBool(true)) {
            perms |= PDF_PERM_COPY;
        }
        if (req.value(QStringLiteral("allow_modify")).toBool(true)) {
            perms |= PDF_PERM_MODIFY | PDF_PERM_ASSEMBLE;
        }
        if (req.value(QStringLiteral("allow_annotate")).toBool(true)) {
            perms |= PDF_PERM_ANNOTATE | PDF_PERM_FORM;
        }
        wopts.permissions = perms;
        return;
    }
    fail(trKo("지원하지 않는 보안 작업입니다."));
}

void exportRasterizedPdf(pdf_document* src, const QString& destPath, int dpi, bool removeMetadata,
                         bool savePdfA = false, const QString& titleHint = QString(),
                         const pdf_write_options* securityOpts = nullptr,
                         bool allowEncryptedSource = false) {
    if (!allowEncryptedSource && isDocEncrypted(src)) {
        fail(trKo("암호로 보호된 PDF는 보안 설정을 유지해야 하므로 이미지 PDF로 저장할 수 없습니다."));
    }
    if (dpi != 0 && (dpi < 72 || dpi > 600)) {
        fail(trKo("이미지 해상도는 72~600 DPI 사이여야 합니다."));
    }
    const int pageCount = mupdf::ll_pdf_count_pages(src);
    if (pageCount < 1) {
        fail(trKo("빈 PDF는 이미지 PDF로 저장할 수 없습니다."));
    }

    DocGuard out(mupdf::ll_pdf_create_document());
    for (int i = 0; i < pageCount; ++i) {
        PageGuard page(mupdf::ll_pdf_load_page(src, i));
        const fz_rect rect = mupdf::ll_pdf_bound_page(page.get(), FZ_CROP_BOX);
        const double w = std::max(1.0, static_cast<double>(rect.x1 - rect.x0));
        const double h = std::max(1.0, static_cast<double>(rect.y1 - rect.y0));
        const double effectiveDpi = (dpi == 0)
                                        ? detectPageOriginalDpi(src, i, w, h)
                                        : static_cast<double>(dpi);
        double scale = std::min({
            effectiveDpi / 72.0,
            static_cast<double>(kMaxRasterizeDimension) / std::max(w, h),
            std::sqrt(kMaxRasterizePixels / (w * h)),
        });
        scale = std::max(scale, 1.0 / std::max(w, h));
        const fz_matrix ctm = mupdf::ll_fz_scale(static_cast<float>(scale), static_cast<float>(scale));
        PixGuard pix(mupdf::ll_fz_new_pixmap_from_page(
            reinterpret_cast<fz_page*>(page.get()), ctm, mupdf::ll_fz_device_rgb(), 0));
        // Encode pixmap to PNG in memory to keep file size compact and avoid raw uncompressed blobs.
        fz_color_params cp{};
        cp.ri = FZ_RI_RELATIVE_COLORIMETRIC;
        BufGuard pngBuf(mupdf::ll_fz_new_buffer_from_pixmap_as_png(pix.get(), cp));
        unsigned char* raw = nullptr;
        const size_t rawLen = mupdf::ll_fz_buffer_storage(pngBuf.get(), &raw);
        BufGuard copyBuf(mupdf::ll_fz_new_buffer_from_copied_data(raw, rawLen));
        ImageGuard img(mupdf::ll_fz_new_image_from_buffer(copyBuf.get()));
        addImagePage(out.get(), img.get(), w, h);
    }

    const auto toc = loadToc(src);
    if (!toc.empty()) {
        std::vector<TocEntry> valid;
        for (const auto& e : toc) {
            if (e.page1 >= 1 && e.page1 <= pageCount) valid.push_back(e);
        }
        if (!valid.empty()) saveToc(out.get(), valid);
    }

    if (removeMetadata) {
        stripSaveInformation(out.get(), true, false, false);
    } else {
        pdf_obj* srcInfo = mupdf::ll_pdf_dict_gets(mupdf::ll_pdf_trailer(src), "Info");
        if (srcInfo && mupdf::ll_pdf_is_dict(srcInfo)) {
            ObjGuard dstInfo(mupdf::ll_pdf_new_dict(out.get(), 8));
            for (const char* k : {"Title", "Author", "Subject", "Keywords", "Creator", "Producer", "CreationDate", "ModDate"}) {
                pdf_obj* v = mupdf::ll_pdf_dict_gets(srcInfo, k);
                if (v) {
                    ObjGuard copied(mupdf::ll_pdf_graft_object(out.get(), v));
                    mupdf::ll_pdf_dict_puts(dstInfo.get(), k, copied.get());
                }
            }
            ObjGuard infoRef(mupdf::ll_pdf_add_object(out.get(), dstInfo.get()));
            mupdf::ll_pdf_dict_puts(mupdf::ll_pdf_trailer(out.get()), "Info", infoRef.get());
        }
    }

    if (savePdfA) {
        applyPdfA2bCompliance(out.get(), removeMetadata ? QString() : titleHint);
    }

    pdf_write_options wopts = defaultWriteOpts(3, true);
    if (savePdfA) {
        wopts.do_encrypt = PDF_ENCRYPT_NONE;
    } else if (securityOpts) {
        wopts.do_encrypt = securityOpts->do_encrypt;
        wopts.permissions = securityOpts->permissions;
        std::memcpy(wopts.upwd_utf8, securityOpts->upwd_utf8, sizeof(wopts.upwd_utf8));
        std::memcpy(wopts.opwd_utf8, securityOpts->opwd_utf8, sizeof(wopts.opwd_utf8));
    }
    savePdfAtomic(out.get(), destPath, wopts);
}

// --- Page range parsing (exact port of pdfeditor/page_ranges.py) ------------

std::vector<std::vector<int>> parsePageGroups(const QString& text, int pageCount) {
    if (pageCount < 1) fail(trKo("분리할 페이지가 없습니다."));
    const QString value = text.trimmed();
    if (value == QStringLiteral("*")) {
        std::vector<std::vector<int>> all;
        all.reserve(pageCount);
        for (int i = 0; i < pageCount; ++i) all.push_back({i});
        return all;
    }
    if (value.isEmpty()) fail(trKo("페이지 범위를 입력하세요."));

    const QRegularExpression re(QStringLiteral(R"(^(\d+)(?:\s*-\s*(\d+))?$)"));
    const QStringList groupTexts = value.split(QLatin1Char(';'));
    std::vector<std::vector<int>> groups;
    for (int g = 0; g < groupTexts.size(); ++g) {
        const QString gt = groupTexts[g].trimmed();
        if (gt.isEmpty()) {
            fail(trKo("%1번째 출력 범위가 비어 있습니다.").arg(g + 1));
        }
        std::vector<int> pages;
        QSet<int> seen;
        for (const QString& rawTok : gt.split(QLatin1Char(','))) {
            const QString tok = rawTok.trimmed();
            const auto m = re.match(tok);
            if (!m.hasMatch()) {
                fail(trKo("올바르지 않은 페이지 범위: %1").arg(tok.isEmpty() ? trKo("(빈 값)") : tok));
            }
            const int start = m.captured(1).toInt();
            const int end = m.captured(2).isEmpty() ? start : m.captured(2).toInt();
            if (start > end) {
                fail(trKo("페이지 범위의 시작이 끝보다 큽니다: %1").arg(tok));
            }
            if (start < 1 || end > pageCount) {
                fail(trKo("페이지 범위는 1-%1 사이여야 합니다: %2").arg(pageCount).arg(tok));
            }
            for (int pno = start; pno <= end; ++pno) {
                const int idx = pno - 1;
                if (!seen.contains(idx)) {
                    seen.insert(idx);
                    pages.push_back(idx);
                }
            }
        }
        groups.push_back(std::move(pages));
    }
    return groups;
}

QString pageGroupLabel(const std::vector<int>& indices) {
    if (indices.empty()) fail(trKo("페이지 그룹이 비어 있습니다."));
    QStringList parts;
    int runStart = indices[0] + 1;
    int runEnd = runStart;
    auto pushRun = [&](int s, int e) {
        parts << (s == e ? QString::number(s) : QStringLiteral("%1-%2").arg(s).arg(e));
    };
    for (size_t i = 1; i < indices.size(); ++i) {
        const int num = indices[i] + 1;
        if (num == runEnd + 1) {
            runEnd = num;
        } else {
            pushRun(runStart, runEnd);
            runStart = runEnd = num;
        }
    }
    pushRun(runStart, runEnd);
    return QStringLiteral("p") + parts.join(QLatin1Char('_'));
}

void extractPagesAtomic(pdf_document* src, const std::vector<int>& pages, const QString& destPath) {
    if (pages.empty()) fail(trKo("추출할 페이지가 없습니다."));
    const int total = mupdf::ll_pdf_count_pages(src);
    DocGuard out(mupdf::ll_pdf_create_document());
    GraftMapGuard gmap(mupdf::ll_pdf_new_graft_map(out.get()));
    for (const int idx : pages) {
        if (idx < 0 || idx >= total) fail(trKo("페이지 범위를 확인하세요."));
        mupdf::ll_pdf_graft_mapped_page(gmap.get(), -1, src, idx);
    }
    savePdfAtomic(out.get(), destPath, defaultWriteOpts(3, true));
}

// --- Edit operations (matching native_editor_worker.py:apply) ---------------

void reorderPages(pdf_document* doc, const std::vector<int>& order) {
    const int n = mupdf::ll_pdf_count_pages(doc);
    std::vector<int> sorted = order;
    std::sort(sorted.begin(), sorted.end());
    std::vector<int> expected(static_cast<size_t>(n));
    std::iota(expected.begin(), expected.end(), 0);
    if (sorted != expected) {
        fail(trKo("페이지 순서는 모든 페이지를 정확히 한 번 포함해야 합니다."));
    }
    mupdf::ll_pdf_rearrange_pages(doc, n, order.data(), PDF_CLEAN_STRUCTURE_KEEP);
}

void deletePages(pdf_document* doc, std::vector<int> pages) {
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    std::reverse(pages.begin(), pages.end());
    const int n = mupdf::ll_pdf_count_pages(doc);
    if (n - static_cast<int>(pages.size()) < 1) {
        fail(trKo("문서에는 최소 한 페이지가 남아 있어야 합니다."));
    }
    for (const int p : pages) {
        if (p < 0 || p >= n) fail(trKo("페이지 범위를 확인하세요."));
        mupdf::ll_pdf_delete_page(doc, p);
    }
}

void rotatePage(pdf_document* doc, int pageIndex, int degrees) {
    validatePageIndex(doc, pageIndex);
    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    const int cur = mupdf::ll_pdf_to_int(mupdf::ll_pdf_dict_gets(pageObj, "Rotate"));
    int next = (cur + degrees) % 360;
    if (next < 0) next += 360;
    mupdf::ll_pdf_dict_puts_drop(pageObj, "Rotate", mupdf::ll_pdf_new_int(next));
}

bool getUnrotatedPageBoxAndRotation(pdf_obj* pageObj, fz_rect& unrotOut, int& rotOut) {
    ObjGuard kCrop(mupdf::ll_pdf_new_name("CropBox"));
    ObjGuard kMedia(mupdf::ll_pdf_new_name("MediaBox"));
    ObjGuard kRot(mupdf::ll_pdf_new_name("Rotate"));
    fz_rect unrot = mupdf::ll_pdf_dict_get_inheritable_rect(pageObj, kCrop.get());
    if (unrot.x1 <= unrot.x0 || unrot.y1 <= unrot.y0) {
        unrot = mupdf::ll_pdf_dict_get_inheritable_rect(pageObj, kMedia.get());
    }
    if (unrot.x0 > unrot.x1) std::swap(unrot.x0, unrot.x1);
    if (unrot.y0 > unrot.y1) std::swap(unrot.y0, unrot.y1);
    unrotOut = unrot;
    rotOut = ((mupdf::ll_pdf_dict_get_inheritable_int(pageObj, kRot.get()) % 360) + 360) % 360;
    return (unrot.x1 - unrot.x0) >= 1.0f && (unrot.y1 - unrot.y0) >= 1.0f;
}

void cropPages(pdf_document* doc, const std::vector<int>& pages, double f0, double f1, double f2, double f3) {
    if (!(0.0 <= f0 && f0 < f2 && f2 <= 1.0 && 0.0 <= f1 && f1 < f3 && f3 <= 1.0)) {
        fail(trKo("올바르지 않은 자르기 영역입니다."));
    }
    const int n = mupdf::ll_pdf_count_pages(doc);
    std::set<int> uniq(pages.begin(), pages.end());
    if (uniq.empty() || *uniq.begin() < 0 || *uniq.rbegin() >= n) {
        fail(trKo("올바르지 않은 페이지 선택입니다."));
    }
    for (const int idx : uniq) {
        pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, idx);
        fz_rect unrot{};
        int rot = 0;
        if (!getUnrotatedPageBoxAndRotation(pageObj, unrot, rot)) {
            fail(trKo("올바르지 않은 페이지 영역입니다."));
        }
        double u0 = f0, u1 = f1, u2 = f2, u3 = f3;
        if (rot == 90) {
            u0 = f1; u1 = 1.0 - f2; u2 = f3; u3 = 1.0 - f0;
        } else if (rot == 180) {
            u0 = 1.0 - f2; u1 = 1.0 - f3; u2 = 1.0 - f0; u3 = 1.0 - f1;
        } else if (rot == 270) {
            u0 = 1.0 - f3; u1 = f0; u2 = 1.0 - f1; u3 = f2;
        }
        const float uw = unrot.x1 - unrot.x0;
        const float uh = unrot.y1 - unrot.y0;
        const fz_rect cropPdf{
            unrot.x0 + static_cast<float>(u0) * uw,
            unrot.y0 + static_cast<float>(1.0 - u3) * uh,
            unrot.x0 + static_cast<float>(u2) * uw,
            unrot.y0 + static_cast<float>(1.0 - u1) * uh,
        };
        if ((cropPdf.x1 - cropPdf.x0) < 1.0f || (cropPdf.y1 - cropPdf.y0) < 1.0f) {
            fail(trKo("자를 영역이 너무 작습니다."));
        }
        setPageBox(pageObj, "CropBox", cropPdf);
    }
}

void setPageBleed(pdf_document* doc, int pageIndex, double left, double top, double right, double bottom) {
    validatePageIndex(doc, pageIndex);
    if (left < 0 || top < 0 || right < 0 || bottom < 0) fail(trKo("도련 여백 값이 올바르지 않습니다."));
    if (left > 720 || top > 720 || right > 720 || bottom > 720) fail(trKo("도련 여백이 너무 큽니다."));

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    fz_rect unrot{};
    int rot = 0;
    if (!getUnrotatedPageBoxAndRotation(pageObj, unrot, rot)) {
        fail(trKo("올바르지 않은 페이지 크기입니다."));
    }
    double pdfL = left, pdfT = top, pdfR = right, pdfB = bottom;
    if (rot == 90) {
        pdfL = top; pdfT = right; pdfR = bottom; pdfB = left;
    } else if (rot == 180) {
        pdfL = right; pdfT = bottom; pdfR = left; pdfB = top;
    } else if (rot == 270) {
        pdfL = bottom; pdfT = left; pdfR = top; pdfB = right;
    }
    const fz_rect trim = unrot;
    const fz_rect media{
        unrot.x0 - static_cast<float>(pdfL),
        unrot.y0 - static_cast<float>(pdfB),
        unrot.x1 + static_cast<float>(pdfR),
        unrot.y1 + static_cast<float>(pdfT),
    };
    setPageBox(pageObj, "MediaBox", media);
    setPageBox(pageObj, "CropBox", trim);
    setPageBox(pageObj, "TrimBox", trim);
    setPageBox(pageObj, "BleedBox", media);
}

void addBindingGuides(pdf_document* doc, const QJsonObject& op) {
    const int n = mupdf::ll_pdf_count_pages(doc);
    std::vector<int> pages = parsePageArray(op.value(QStringLiteral("pages")), n);
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    if (pages.empty()) fail(trKo("올바르지 않은 페이지 범위입니다."));

    QString edgeBase = op.value(QStringLiteral("edge")).toString(QStringLiteral("left"));
    const double offset = op.value(QStringLiteral("offset")).toDouble(42.52);
    const double inset = op.value(QStringLiteral("inset")).toDouble(14.17);
    const double lineWidth = op.value(QStringLiteral("width")).toDouble(0.5);
    const bool dashed = op.value(QStringLiteral("dashed")).toBool(true);
    const double gray = op.value(QStringLiteral("gray")).toDouble(0.45);
    const bool mirror = op.value(QStringLiteral("mirror")).toBool(false);

    if (edgeBase != QLatin1String("left") && edgeBase != QLatin1String("right") &&
        edgeBase != QLatin1String("top") && edgeBase != QLatin1String("bottom") &&
        edgeBase != QLatin1String("vertical-center") && edgeBase != QLatin1String("horizontal-center")) {
        fail(trKo("알 수 없는 안내선 위치입니다."));
    }
    if (!std::isfinite(offset) || offset < 0 || !std::isfinite(inset) || inset < 0) {
        fail(trKo("올바르지 않은 안내선 거리입니다."));
    }
    if (!std::isfinite(lineWidth) || lineWidth < 0.1 || lineWidth > 10.0 ||
        !std::isfinite(gray) || gray < 0.0 || gray > 1.0) {
        fail(trKo("올바르지 않은 안내선 스타일입니다."));
    }

    for (const int idx : pages) {
        PageGuard page(mupdf::ll_pdf_load_page(doc, idx));
        fz_rect disp{};
        const fz_matrix inv = displayToPdfMatrix(page.get(), &disp);
        const double w = disp.x1 - disp.x0;
        const double h = disp.y1 - disp.y0;
        QString edge = edgeBase;
        if (mirror && (idx % 2 == 1) && (edge == QLatin1String("left") || edge == QLatin1String("right"))) {
            edge = (edge == QLatin1String("left")) ? QStringLiteral("right") : QStringLiteral("left");
        }
        fz_point d0{}, d1{};
        bool valid = false;
        if (edge == QLatin1String("left") || edge == QLatin1String("right") || edge == QLatin1String("vertical-center")) {
            const double x = (edge == QLatin1String("left")) ? offset :
                             (edge == QLatin1String("right")) ? (w - offset) : (w * 0.5);
            d0 = {static_cast<float>(disp.x0 + x), static_cast<float>(disp.y0 + inset)};
            d1 = {static_cast<float>(disp.x0 + x), static_cast<float>(disp.y0 + h - inset)};
            valid = (x > 0.0 && x < w && inset * 2.0 < h);
        } else {
            const double y = (edge == QLatin1String("top")) ? offset :
                             (edge == QLatin1String("bottom")) ? (h - offset) : (h * 0.5);
            d0 = {static_cast<float>(disp.x0 + inset), static_cast<float>(disp.y0 + y)};
            d1 = {static_cast<float>(disp.x0 + w - inset), static_cast<float>(disp.y0 + y)};
            valid = (y > 0.0 && y < h && inset * 2.0 < w);
        }
        if (!valid) {
            fail(trKo("안내선이 페이지 안에 들어오도록 위치와 끝 여백을 조절하세요."));
        }
        const fz_point p0 = xformPt(d0, inv);
        const fz_point p1 = xformPt(d1, inv);
        QByteArray stream = formatDouble(gray) + " G " + formatDouble(lineWidth) + " w ";
        if (dashed) stream += "[3 3] 0 d ";
        stream += formatDouble(p0.x) + " " + formatDouble(p0.y) + " m " +
                  formatDouble(p1.x) + " " + formatDouble(p1.y) + " l S\n";
        appendOverlayStream(doc, mupdf::ll_pdf_lookup_page_obj(doc, idx), stream);
    }
}

void addWatermark(pdf_document* doc, const std::vector<int>& pages, const QString& rawText,
                  double fontSize, double opacity, double angleDeg) {
    const QString text = rawText.trimmed();
    if (text.isEmpty() || pages.empty()) fail(trKo("워터마크 설정이 올바르지 않습니다."));
    if (fontSize < 4.0 || fontSize > 240.0 || opacity < 0.01 || opacity > 1.0) {
        fail(trKo("워터마크 모양 설정이 올바르지 않습니다."));
    }
    const bool useCjk = !isAsciiOnly(text);
    const double textW = measureTextWidth(text, fontSize, useCjk);
    constexpr double kPi = 3.14159265358979323846;
    const double rad = angleDeg * kPi / 180.0;
    const double c = std::cos(rad);
    const double s = std::sin(rad);

    for (const int idx : pages) {
        validatePageIndex(doc, idx);
        PageGuard page(mupdf::ll_pdf_load_page(doc, idx));
        fz_rect disp{};
        const fz_matrix inv = displayToPdfMatrix(page.get(), &disp);
        page.reset();

        pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, idx);
        const QByteArray fontRes = ensurePageFont(doc, pageObj, useCjk);
        const QByteArray gsRes = ensureExtGStateOpacity(doc, pageObj, opacity);

        const fz_point center = xformPt({(disp.x0 + disp.x1) * 0.5f, (disp.y0 + disp.y1) * 0.5f}, inv);
        // Translate local (-textW/2, -fontSize*0.35), rotate by angleDeg, translate to center.
        const double lx = -textW * 0.5;
        const double ly = -fontSize * 0.35;
        const double tx = center.x + (lx * c - ly * s);
        const double ty = center.y + (lx * s + ly * c);

        QByteArray stream;
        stream += "/" + gsRes + " gs 0.45 0.45 0.45 rg\nBT\n/" + fontRes + " " + formatDouble(fontSize) + " Tf\n";
        stream += formatDouble(c) + " " + formatDouble(s) + " " + formatDouble(-s) + " " + formatDouble(c) + " " +
                  formatDouble(tx) + " " + formatDouble(ty) + " Tm\n";
        stream += encodeTextForFont(text, useCjk) + " Tj\nET\n";
        appendOverlayStream(doc, pageObj, stream);
    }
}

// --- Custom fonts for inline text editing -----------------------------------

QByteArray ensurePageFontEx(pdf_document* doc, pdf_obj* pageObj, const QString& fontKey,
                            const QString& fontFile, const QString& text, bool* outUseHex) {
    if (outUseHex) *outUseHex = false;
    if (!fontFile.isEmpty() && QFileInfo::exists(fontFile)) {
        const QByteArray hash = QCryptographicHash::hash(fontFile.toLower().toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
        const QByteArray name = "LflU" + hash;
        pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
        if (!res || !mupdf::ll_pdf_is_dict(res)) res = mupdf::ll_pdf_dict_puts_dict(pageObj, "Resources", 4);
        pdf_obj* fonts = mupdf::ll_pdf_dict_gets(res, "Font");
        if (!fonts || !mupdf::ll_pdf_is_dict(fonts)) fonts = mupdf::ll_pdf_dict_puts_dict(res, "Font", 4);
        if (!mupdf::ll_pdf_dict_gets(fonts, name.constData())) {
            const std::string utf8 = toUtf8(fontFile);
            FontGuard f(mupdf::ll_fz_new_font_from_file(nullptr, utf8.c_str(), 0, 0));
            ObjGuard fontObj(mupdf::ll_pdf_add_cid_font(doc, f.get()));
            mupdf::ll_pdf_dict_puts(fonts, name.constData(), fontObj.get());
        }
        if (outUseHex) *outUseHex = true;
        return name;
    }

    const bool useCjk = !isAsciiOnly(text);
    if (useCjk || fontKey.isEmpty() || fontKey == QLatin1String("korea")) {
        if (outUseHex) *outUseHex = useCjk;
        return ensurePageFont(doc, pageObj, useCjk);
    }

    const char* base14 = "Helvetica";
    const char* resName = "LflHelv";
    if (fontKey == QLatin1String("tiro")) {
        base14 = "Times-Roman";
        resName = "LflTiro";
    } else if (fontKey == QLatin1String("cour")) {
        base14 = "Courier";
        resName = "LflCour";
    }
    pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
    if (!res || !mupdf::ll_pdf_is_dict(res)) res = mupdf::ll_pdf_dict_puts_dict(pageObj, "Resources", 4);
    pdf_obj* fonts = mupdf::ll_pdf_dict_gets(res, "Font");
    if (!fonts || !mupdf::ll_pdf_is_dict(fonts)) fonts = mupdf::ll_pdf_dict_puts_dict(res, "Font", 4);
    if (!mupdf::ll_pdf_dict_gets(fonts, resName)) {
        FontGuard f(mupdf::ll_fz_new_base14_font(base14));
        ObjGuard fontObj(mupdf::ll_pdf_add_simple_font(doc, f.get(), PDF_SIMPLE_ENCODING_LATIN));
        mupdf::ll_pdf_dict_puts(fonts, resName, fontObj.get());
    }
    return QByteArray(resName);
}

void drawTextOverlay(pdf_document* doc, int pageIndex, fz_point dispOrigin, const QString& text,
                     double fontSize, double r, double g, double b, double horizScale = 1.0,
                     bool invisible = false, const QString& fontKey = QString(),
                     const QString& fontFile = QString()) {
    if (text.isEmpty()) return;
    validatePageIndex(doc, pageIndex);
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_matrix inv = displayToPdfMatrix(page.get());
    page.reset();

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    bool useHex = false;
    const QByteArray fontRes = ensurePageFontEx(doc, pageObj, fontKey, fontFile, text, &useHex);

    // Map baseline unit vectors so rotated pages orient text properly.
    const fz_point p0 = xformPt(dispOrigin, inv);
    const fz_point px = xformPt({dispOrigin.x + 1.0f, dispOrigin.y}, inv);
    const fz_point py = xformPt({dispOrigin.x, dispOrigin.y - 1.0f}, inv);

    const double a = (px.x - p0.x) * horizScale;
    const double bb = (px.y - p0.y) * horizScale;
    const double cc = py.x - p0.x;
    const double d = py.y - p0.y;

    QByteArray stream;
    stream += formatDouble(r) + " " + formatDouble(g) + " " + formatDouble(b) + " rg\nBT\n";
    if (invisible) stream += "3 Tr\n";
    stream += "/" + fontRes + " " + formatDouble(fontSize) + " Tf\n";
    stream += formatDouble(a) + " " + formatDouble(bb) + " " + formatDouble(cc) + " " + formatDouble(d) + " " +
              formatDouble(p0.x) + " " + formatDouble(p0.y) + " Tm\n";
    stream += encodeTextForFont(text, useHex) + " Tj\nET\n";
    appendOverlayStream(doc, pageObj, stream);
}

void insertOcrText(pdf_document* doc, int pageIndex, const QJsonArray& items) {
    validatePageIndex(doc, pageIndex);
    if (items.isEmpty()) return;
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_matrix inv = displayToPdfMatrix(page.get());
    page.reset();

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    QByteArray stream;
    for (const auto& v : items) {
        const QJsonArray arr = v.toArray();
        if (arr.size() < 5) continue;
        const double x0 = arr[0].toDouble();
        const double y0 = arr[1].toDouble();
        const double x1 = arr[2].toDouble();
        const double y1 = arr[3].toDouble();
        const QString text = arr[4].toString();
        if (text.trimmed().isEmpty()) continue;
        const double h = y1 - y0;
        const double boxW = x1 - x0;
        const double fontSize = std::max(4.0, h * 0.85);
        const double baseline = y1 - h * 0.18;
        const bool useCjk = !isAsciiOnly(text);
        const double actualW = measureTextWidth(text, fontSize, useCjk);
        double scale = 1.0;
        if (actualW > 1.0 && boxW > 1.0) {
            scale = qBound(0.5, boxW / actualW, 2.5);
        }
        bool useHex = false;
        const QByteArray fontRes = ensurePageFontEx(doc, pageObj, QString(), QString(), text, &useHex);
        const fz_point dispOrigin{static_cast<float>(x0), static_cast<float>(baseline)};
        const fz_point p0 = xformPt(dispOrigin, inv);
        const fz_point px = xformPt({dispOrigin.x + 1.0f, dispOrigin.y}, inv);
        const fz_point py = xformPt({dispOrigin.x, dispOrigin.y - 1.0f}, inv);
        const double a = (px.x - p0.x) * scale;
        const double bb = (px.y - p0.y) * scale;
        const double cc = py.x - p0.x;
        const double d = py.y - p0.y;
        stream += "0 0 0 rg\nBT\n3 Tr\n/" + fontRes + " " + formatDouble(fontSize) + " Tf\n";
        stream += formatDouble(a) + " " + formatDouble(bb) + " " + formatDouble(cc) + " " + formatDouble(d) + " " +
                  formatDouble(p0.x) + " " + formatDouble(p0.y) + " Tm\n";
        stream += encodeTextForFont(text, useHex) + " Tj\nET\n";
    }
    if (!stream.isEmpty()) {
        appendOverlayStream(doc, pageObj, stream);
    }
}

// --- AcroForm widget inspection & editing -----------------------------------

QString widgetTypeToString(enum pdf_widget_type t) {
    switch (t) {
    case PDF_WIDGET_TYPE_TEXT: return QStringLiteral("text");
    case PDF_WIDGET_TYPE_CHECKBOX: return QStringLiteral("checkbox");
    case PDF_WIDGET_TYPE_RADIOBUTTON: return QStringLiteral("radio");
    case PDF_WIDGET_TYPE_COMBOBOX: return QStringLiteral("combobox");
    case PDF_WIDGET_TYPE_LISTBOX: return QStringLiteral("listbox");
    case PDF_WIDGET_TYPE_BUTTON: return QStringLiteral("button");
    case PDF_WIDGET_TYPE_SIGNATURE: return QStringLiteral("signature");
    default: return QStringLiteral("unknown");
    }
}

QString widgetOnStateName(pdf_obj* wObj) {
    if (!wObj) return QStringLiteral("Yes");
    try {
        pdf_obj* onObj = mupdf::ll_pdf_button_field_on_state(wObj);
        if (onObj) {
            const char* n = mupdf::ll_pdf_to_name(onObj);
            if (n && n[0] != '\0' && std::strcmp(n, "Off") != 0) {
                return QString::fromUtf8(n);
            }
        }
    } catch (...) {}
    pdf_obj* ap = mupdf::ll_pdf_dict_gets(wObj, "AP");
    pdf_obj* apN = ap ? mupdf::ll_pdf_dict_gets(ap, "N") : nullptr;
    if (apN && mupdf::ll_pdf_is_dict(apN)) {
        const int len = mupdf::ll_pdf_dict_len(apN);
        for (int i = 0; i < len; ++i) {
            pdf_obj* k = mupdf::ll_pdf_dict_get_key(apN, i);
            const char* kn = k ? mupdf::ll_pdf_to_name(k) : nullptr;
            if (kn && kn[0] != '\0' && std::strcmp(kn, "Off") != 0) {
                return QString::fromUtf8(kn);
            }
        }
    }
    return QStringLiteral("Yes");
}

bool isButtonWidgetChecked(pdf_obj* wObj, const QString& onState, const QString& value) {
    if (wObj) {
        pdf_obj* asObj = mupdf::ll_pdf_dict_gets(wObj, "AS");
        if (asObj) {
            const char* asName = mupdf::ll_pdf_to_name(asObj);
            if (asName && asName[0] != '\0') {
                return std::strcmp(asName, "Off") != 0;
            }
        }
    }
    return !value.isEmpty() && value != QLatin1String("Off") && value == onState;
}

void ensureAcroFormCjkFont(pdf_document* doc, pdf_obj* wObj) {
    pdf_obj* root = mupdf::ll_pdf_dict_gets(mupdf::ll_pdf_trailer(doc), "Root");
    if (!root) return;
    pdf_obj* acro = mupdf::ll_pdf_dict_gets(root, "AcroForm");
    if (!acro || !mupdf::ll_pdf_is_dict(acro)) {
        acro = mupdf::ll_pdf_dict_puts_dict(root, "AcroForm", 4);
    }
    pdf_obj* dr = mupdf::ll_pdf_dict_gets(acro, "DR");
    if (!dr || !mupdf::ll_pdf_is_dict(dr)) {
        dr = mupdf::ll_pdf_dict_puts_dict(acro, "DR", 2);
    }
    pdf_obj* fonts = mupdf::ll_pdf_dict_gets(dr, "Font");
    if (!fonts || !mupdf::ll_pdf_is_dict(fonts)) {
        fonts = mupdf::ll_pdf_dict_puts_dict(dr, "Font", 4);
    }
    if (!mupdf::ll_pdf_dict_gets(fonts, "LflKor")) {
        FontGuard f(mupdf::ll_fz_new_cjk_font(FZ_ADOBE_KOREA));
        ObjGuard fontObj(mupdf::ll_pdf_add_cjk_font(doc, f.get(), FZ_ADOBE_KOREA, 0, 0));
        mupdf::ll_pdf_dict_puts(fonts, "LflKor", fontObj.get());
    }

    QString existingDa;
    try {
        ObjGuard daKey(mupdf::ll_pdf_new_name("DA"));
        pdf_obj* daObj = mupdf::ll_pdf_dict_get_inheritable(wObj, daKey.get());
        if (daObj && mupdf::ll_pdf_is_string(daObj)) {
            const char* raw = mupdf::ll_pdf_to_str_buf(daObj);
            if (raw) existingDa = QString::fromLatin1(raw);
        }
    } catch (...) {}

    QString sizeStr = QStringLiteral("0");
    QString colorStr = QStringLiteral("0 g");
    if (!existingDa.isEmpty()) {
        if (existingDa.contains(QStringLiteral("/LflKor"))) {
            return;
        }
        const QRegularExpression tfRe(QStringLiteral(R"((.*?)/[^\s]+\s+([0-9]+(?:\.[0-9]+)?)\s+Tf\s*(.*))"));
        const auto m = tfRe.match(existingDa);
        if (m.hasMatch()) {
            sizeStr = m.captured(2);
            const QString pre = m.captured(1).trimmed();
            const QString post = m.captured(3).trimmed();
            const QString combined = (pre + QLatin1Char(' ') + post).trimmed();
            if (!combined.isEmpty()) colorStr = combined;
        }
    }
    const QByteArray newDa = QStringLiteral("/LflKor %1 Tf %2").arg(sizeStr, colorStr).toLatin1();
    mupdf::ll_pdf_dict_puts_drop(wObj, "DA", mupdf::ll_pdf_new_string(newDa.constData(), static_cast<size_t>(newDa.size())));
}

void applyFormField(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const int targetXref = op.value(QStringLiteral("xref")).toInt(0);
    const QString targetName = op.value(QStringLiteral("name")).toString();

    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
    pdf_annot* target = nullptr;
    if (targetXref > 0) {
        for (pdf_annot* w = mupdf::ll_pdf_first_widget(page.get()); w; w = mupdf::ll_pdf_next_widget(w)) {
            pdf_obj* wObj = mupdf::ll_pdf_annot_obj(w);
            const int xref = wObj ? mupdf::ll_pdf_to_num(wObj) : 0;
            if (xref == targetXref) {
                target = w;
                break;
            }
        }
    }
    if (!target && !targetName.isEmpty()) {
        for (pdf_annot* w = mupdf::ll_pdf_first_widget(page.get()); w; w = mupdf::ll_pdf_next_widget(w)) {
            pdf_obj* wObj = mupdf::ll_pdf_annot_obj(w);
            if (!wObj) continue;
            const QString wName = QString::fromStdString(mupdf::ll_pdf_load_field_name2(wObj));
            if (wName == targetName) {
                target = w;
                break;
            }
        }
    }
    if (!target) {
        fail(trKo("양식 필드를 찾을 수 없습니다."));
    }
    const int flags = mupdf::ll_pdf_annot_field_flags(target);
    if (mupdf::ll_pdf_widget_is_readonly(target) || (flags & PDF_FIELD_IS_READ_ONLY)) {
        fail(trKo("읽기 전용 양식 필드는 수정할 수 없습니다."));
    }

    pdf_obj* wObj = mupdf::ll_pdf_annot_obj(target);
    const enum pdf_widget_type wtype = mupdf::ll_pdf_widget_type(target);
    if (wtype == PDF_WIDGET_TYPE_TEXT) {
        const QString value = op.value(QStringLiteral("value")).toString();
        if (!isAsciiOnly(value) && wObj) {
            ensureAcroFormCjkFont(doc, wObj);
        }
        const std::string utf8 = toUtf8(value);
        mupdf::ll_pdf_set_annot_field_value(doc, target, utf8.c_str(), 1);
    } else if (wtype == PDF_WIDGET_TYPE_CHECKBOX) {
        if (op.value(QStringLiteral("toggle")).toBool(false)) {
            mupdf::ll_pdf_toggle_widget(target);
        } else if (op.contains(QStringLiteral("checked"))) {
            const bool checked = op.value(QStringLiteral("checked")).toBool(false);
            const QString state = checked ? widgetOnStateName(wObj) : QStringLiteral("Off");
            const std::string utf8 = toUtf8(state);
            mupdf::ll_pdf_set_annot_field_value(doc, target, utf8.c_str(), 1);
        } else {
            const std::string utf8 = toUtf8(op.value(QStringLiteral("value")).toString());
            mupdf::ll_pdf_set_annot_field_value(doc, target, utf8.c_str(), 1);
        }
    } else if (wtype == PDF_WIDGET_TYPE_RADIOBUTTON) {
        const QString onState = widgetOnStateName(wObj);
        const char* curValRaw = mupdf::ll_pdf_annot_field_value(target);
        const QString curVal = curValRaw ? QString::fromUtf8(curValRaw) : QString();
        const bool isChecked = isButtonWidgetChecked(wObj, onState, curVal);
        if (op.value(QStringLiteral("toggle")).toBool(false) ||
            (op.value(QStringLiteral("checked")).toBool(true) && !isChecked)) {
            mupdf::ll_pdf_toggle_widget(target);
        }
    } else if (wtype == PDF_WIDGET_TYPE_COMBOBOX || wtype == PDF_WIDGET_TYPE_LISTBOX) {
        if (op.contains(QStringLiteral("values")) && op.value(QStringLiteral("values")).isArray()) {
            std::vector<std::string> utf8Values;
            std::vector<const char*> ptrs;
            bool needCjk = false;
            for (const auto& vv : op.value(QStringLiteral("values")).toArray()) {
                const QString s = vv.toString();
                if (!isAsciiOnly(s)) needCjk = true;
                utf8Values.push_back(toUtf8(s));
            }
            if (needCjk && wObj) {
                ensureAcroFormCjkFont(doc, wObj);
            }
            if (utf8Values.empty()) {
                mupdf::ll_pdf_set_annot_field_value(doc, target, "", 1);
            } else {
                ptrs.reserve(utf8Values.size());
                for (const auto& sv : utf8Values) ptrs.push_back(sv.c_str());
                mupdf::ll_pdf_choice_widget_set_value(target, static_cast<int>(ptrs.size()), ptrs.data());
            }
        } else {
            const QString value = op.value(QStringLiteral("value")).toString();
            if (!isAsciiOnly(value) && wObj) {
                ensureAcroFormCjkFont(doc, wObj);
            }
            if (value.isEmpty()) {
                mupdf::ll_pdf_set_annot_field_value(doc, target, "", 1);
            } else {
                const std::string utf8 = toUtf8(value);
                const char* arr[1] = {utf8.c_str()};
                mupdf::ll_pdf_choice_widget_set_value(target, 1, arr);
            }
        }
    } else {
        fail(trKo("이 양식 필드 유형은 직접 입력을 지원하지 않습니다."));
    }

    mupdf::ll_pdf_update_widget(target);
    mupdf::ll_pdf_update_page(page.get());
    try {
        mupdf::ll_pdf_calculate_form(doc);
    } catch (...) {}
}

// --- Signature / Stamp image overlay ----------------------------------------

void removeWhiteBackgroundInPlace(QImage& img, int threshold) {
    if (img.isNull()) return;
    if (img.format() != QImage::Format_RGBA8888) {
        img = img.convertToFormat(QImage::Format_RGBA8888);
    }
    const int thresh = qBound(150, threshold, 252);
    const int feather = 28;
    const int w = img.width();
    const int h = img.height();
    for (int y = 0; y < h; ++y) {
        uchar* row = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            uchar* px = row + x * 4;
            const int r = px[0];
            const int g = px[1];
            const int b = px[2];
            const int a = px[3];
            if (a == 0) continue;
            const double lum = 0.299 * r + 0.587 * g + 0.114 * b;
            const int sat = std::max({r, g, b}) - std::min({r, g, b});
            if (lum >= thresh && sat <= 32) {
                px[3] = 0;
            } else if (lum >= thresh - feather && sat <= 42) {
                const double t = qBound(0.0, (static_cast<double>(thresh) - lum) / static_cast<double>(feather), 1.0);
                px[3] = static_cast<uchar>(std::lround(a * t));
            }
        }
    }
}

QByteArray allocateUniqueXObjectName(pdf_obj* xobjDict, const char* prefix) {
    for (int i = 0; i < 10000; ++i) {
        const QByteArray name = QByteArray(prefix) + QByteArray::number(i);
        if (!mupdf::ll_pdf_dict_gets(xobjDict, name.constData())) {
            return name;
        }
    }
    fail(trKo("이미지 리소스 이름을 할당할 수 없습니다."));
}

void stampImageOverlay(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const QJsonArray rectArr = op.value(QStringLiteral("rect")).toArray();
    if (rectArr.size() < 4) {
        fail(trKo("서명/도장 배치 영역이 올바르지 않습니다."));
    }
    const double x0 = rectArr[0].toDouble();
    const double y0 = rectArr[1].toDouble();
    const double x1 = rectArr[2].toDouble();
    const double y1 = rectArr[3].toDouble();
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1) ||
        x1 <= x0 + 1.0 || y1 <= y0 + 1.0) {
        fail(trKo("서명/도장 배치 영역이 너무 작거나 올바르지 않습니다."));
    }
    const double opacity = qBound(0.05, op.value(QStringLiteral("opacity")).toDouble(1.0), 1.0);

    QImage img;
    const QString b64 = op.value(QStringLiteral("image_base64")).toString();
    if (!b64.isEmpty()) {
        const QByteArray raw = QByteArray::fromBase64(b64.toLatin1());
        if (!img.loadFromData(raw)) {
            fail(trKo("서명/도장 이미지 데이터를 읽을 수 없습니다."));
        }
    } else {
        const QString imgPath = op.value(QStringLiteral("image_path")).toString();
        if (imgPath.isEmpty() || !img.load(imgPath)) {
            fail(trKo("서명/도장 이미지 파일을 열 수 없습니다."));
        }
    }
    if (img.isNull() || img.width() < 1 || img.height() < 1) {
        fail(trKo("서명/도장 이미지가 비어 있습니다."));
    }
    img = img.convertToFormat(QImage::Format_RGBA8888);
    if (op.value(QStringLiteral("remove_white_bg")).toBool(false)) {
        removeWhiteBackgroundInPlace(img, op.value(QStringLiteral("bg_threshold")).toInt(232));
    }

    QByteArray pngBytes;
    {
        QBuffer qbuf(&pngBytes);
        qbuf.open(QIODevice::WriteOnly);
        if (!img.save(&qbuf, "PNG")) {
            fail(trKo("서명/도장 이미지를 PNG로 변환할 수 없습니다."));
        }
    }

    BufGuard buf(mupdf::ll_fz_new_buffer_from_copied_data(
        reinterpret_cast<const unsigned char*>(pngBytes.constData()),
        static_cast<size_t>(pngBytes.size())));
    ImageGuard fzImg(mupdf::ll_fz_new_image_from_buffer(buf.get()));
    ObjGuard imgRef(mupdf::ll_pdf_add_image(doc, fzImg.get()));

    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
    const fz_matrix inv = displayToPdfMatrix(page.get());
    page.reset();

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIdx);
    pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
    if (!res || !mupdf::ll_pdf_is_dict(res)) {
        res = mupdf::ll_pdf_dict_puts_dict(pageObj, "Resources", 4);
    }
    pdf_obj* xobjDict = mupdf::ll_pdf_dict_gets(res, "XObject");
    if (!xobjDict || !mupdf::ll_pdf_is_dict(xobjDict)) {
        xobjDict = mupdf::ll_pdf_dict_puts_dict(res, "XObject", 4);
    }
    const QByteArray imRes = allocateUniqueXObjectName(xobjDict, "LflSig");
    mupdf::ll_pdf_dict_puts(xobjDict, imRes.constData(), imgRef.get());

    const fz_point pLL = xformPt({static_cast<float>(x0), static_cast<float>(y1)}, inv);
    const fz_point pLR = xformPt({static_cast<float>(x1), static_cast<float>(y1)}, inv);
    const fz_point pUL = xformPt({static_cast<float>(x0), static_cast<float>(y0)}, inv);
    const double a = pLR.x - pLL.x;
    const double b = pLR.y - pLL.y;
    const double c = pUL.x - pLL.x;
    const double d = pUL.y - pLL.y;
    const double e = pLL.x;
    const double f = pLL.y;

    QByteArray stream;
    if (opacity < 0.999) {
        const QByteArray gsRes = ensureExtGStateOpacity(doc, pageObj, opacity);
        stream += "/" + gsRes + " gs\n";
    }
    stream += formatDouble(a) + " " + formatDouble(b) + " " +
              formatDouble(c) + " " + formatDouble(d) + " " +
              formatDouble(e) + " " + formatDouble(f) + " cm\n";
    stream += "/" + imRes + " Do\n";
    appendOverlayStream(doc, pageObj, stream);
}

// --- Existing direct PDF images & Leaflet SPDFObjects ---------------------

struct PdfToken {
    QByteArray bytes;
    int start = 0;
    int end = 0;
};

bool tokenizeContentStream(const QByteArray& data, std::vector<PdfToken>& out, int& totalTokens) {
    int i = 0;
    const int n = data.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c == 0 || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ') {
            ++i;
            continue;
        }
        if (c == '%') {
            while (i < n && data[i] != '\r' && data[i] != '\n') ++i;
            continue;
        }
        const int start = i;
        if (c == '(') {
            int depth = 1;
            ++i;
            while (i < n && depth > 0) {
                if (data[i] == '\\') { i += 2; continue; }
                if (data[i] == '(') ++depth;
                else if (data[i] == ')') --depth;
                ++i;
            }
            if (depth != 0) return false;
        } else if (c == '<' && (i + 1 >= n || data[i + 1] != '<')) {
            const int end = data.indexOf('>', i + 1);
            if (end < 0) return false;
            i = end + 1;
        } else if (i + 1 < n && ((c == '<' && data[i + 1] == '<') || (c == '>' && data[i + 1] == '>'))) {
            i += 2;
        } else if (c == '[' || c == ']' || c == '{' || c == '}') {
            ++i;
        } else {
            ++i;
            while (i < n) {
                const unsigned char ch = static_cast<unsigned char>(data[i]);
                if (ch == 0 || ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r' || ch == ' ' ||
                    ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']' ||
                    ch == '{' || ch == '}' || ch == '/' || ch == '%') break;
                ++i;
            }
        }
        if (++totalTokens > 500000) return false;
        out.push_back({data.mid(start, i - start), start, i});
    }
    return true;
}

bool isPdfNumberToken(const QByteArray& tok, double* outVal = nullptr) {
    if (tok.isEmpty()) return false;
    bool ok = false;
    const double v = tok.toDouble(&ok);
    if (!ok || !std::isfinite(v)) return false;
    const char first = tok[0];
    if (!((first >= '0' && first <= '9') || first == '+' || first == '-' || first == '.')) return false;
    if (outVal) *outVal = v;
    return true;
}

QSet<QByteArray> directImageXObjectNames(pdf_obj* pageObj) {
    QSet<QByteArray> names;
    pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
    pdf_obj* xobj = res ? mupdf::ll_pdf_dict_gets(res, "XObject") : nullptr;
    if (!xobj || !mupdf::ll_pdf_is_dict(xobj)) return names;
    const int len = mupdf::ll_pdf_dict_len(xobj);
    for (int i = 0; i < len; ++i) {
        pdf_obj* k = mupdf::ll_pdf_dict_get_key(xobj, i);
        pdf_obj* v = mupdf::ll_pdf_dict_get_val(xobj, i);
        if (!k || !v) continue;
        pdf_obj* sub = mupdf::ll_pdf_dict_gets(v, "Subtype");
        const char* subName = sub ? mupdf::ll_pdf_to_name(sub) : nullptr;
        if (subName && std::strcmp(subName, "Image") == 0) {
            const char* kn = mupdf::ll_pdf_to_name(k);
            if (kn && kn[0] != '\0') names.insert(QByteArray(kn));
        }
    }
    return names;
}

QByteArray decodePdfNameToken(const QByteArray& tok) {
    QByteArray raw = tok.startsWith('/') ? tok.mid(1) : tok;
    QByteArray out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        if (raw[i] == '#' && i + 2 < raw.size()) {
            bool ok = false;
            const int val = raw.mid(i + 1, 2).toInt(&ok, 16);
            if (ok) {
                out.append(static_cast<char>(val));
                i += 2;
                continue;
            }
        }
        out.append(raw[i]);
    }
    return out;
}

QJsonArray loadSpdfObjects(pdf_obj* pageObj) {
    pdf_obj* o = mupdf::ll_pdf_dict_gets(pageObj, "SPDFObjects");
    if (!o || !mupdf::ll_pdf_is_string(o)) return {};
    const char* s = mupdf::ll_pdf_to_str_buf(o);
    if (!s) return {};
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray(s));
    return d.isArray() ? d.array() : QJsonArray{};
}

void saveSpdfObjects(pdf_obj* pageObj, const QJsonArray& arr) {
    if (arr.isEmpty()) {
        mupdf::ll_pdf_dict_dels(pageObj, "SPDFObjects");
        return;
    }
    const QByteArray bytes = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    mupdf::ll_pdf_dict_puts_drop(
        pageObj, "SPDFObjects",
        mupdf::ll_pdf_new_string(bytes.constData(), static_cast<size_t>(bytes.size())));
}

QSet<int> spdfObjectStreamXrefs(const QJsonArray& objs) {
    QSet<int> out;
    for (const auto& v : objs) {
        const int sr = v.toObject().value(QStringLiteral("stream_ref")).toInt(0);
        if (sr > 0) out.insert(sr);
    }
    return out;
}

struct ExistingImageHit {
    int contentXref = 0;
    int ordinal = 0;
    int spanStart = 0;
    int spanEnd = 0;
    QByteArray nameToken;
    fz_matrix ctm{};
    fz_rect displayRect{};
};

std::vector<ExistingImageHit> scanExistingImagesOnPage(pdf_document* doc, int pageIndex) {
    std::vector<ExistingImageHit> hits;
    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    const QSet<QByteArray> imgNames = directImageXObjectNames(pageObj);
    if (imgNames.isEmpty()) return hits;

    const QSet<int> excluded = spdfObjectStreamXrefs(loadSpdfObjects(pageObj));
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    fz_rect dispBox{};
    fz_matrix pageMatrix{};
    mupdf::ll_pdf_page_transform(page.get(), &dispBox, &pageMatrix);
    page.reset();

    pdf_obj* contents = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
    if (!contents) return hits;
    std::vector<pdf_obj*> contentRefs;
    QHash<int, int> counts;
    if (mupdf::ll_pdf_is_array(contents)) {
        const int len = mupdf::ll_pdf_array_len(contents);
        for (int i = 0; i < len; ++i) {
            pdf_obj* item = mupdf::ll_pdf_array_get(contents, i);
            if (item && mupdf::ll_pdf_is_indirect(item)) {
                contentRefs.push_back(item);
                counts[mupdf::ll_pdf_to_num(item)] += 1;
            }
        }
    } else if (mupdf::ll_pdf_is_indirect(contents)) {
        contentRefs.push_back(contents);
        counts[mupdf::ll_pdf_to_num(contents)] += 1;
    }

    int totalBytes = 0;
    int totalTokens = 0;
    for (pdf_obj* ref : contentRefs) {
        const int xref = mupdf::ll_pdf_to_num(ref);
        BufGuard buf(mupdf::ll_pdf_load_stream(ref));
        unsigned char* raw = nullptr;
        const size_t len = mupdf::ll_fz_buffer_storage(buf.get(), &raw);
        totalBytes += static_cast<int>(len);
        if (totalBytes > 16 * 1024 * 1024) return hits;
        const QByteArray data(reinterpret_cast<const char*>(raw), static_cast<int>(len));
        std::vector<PdfToken> tokens;
        if (!tokenizeContentStream(data, tokens, totalTokens)) return hits;

        fz_matrix matrix = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
        bool clipped = false;
        std::vector<std::pair<fz_matrix, bool>> stack;
        std::vector<PdfToken> operands;
        int compound = 0;
        int ordinal = 0;
        for (const auto& tok : tokens) {
            if (tok.bytes == "BI") return hits;
            if (tok.bytes == "[" || tok.bytes == "<<") { ++compound; operands.clear(); continue; }
            if (tok.bytes == "]" || tok.bytes == ">>") {
                if (--compound < 0) return hits;
                operands.clear();
                continue;
            }
            if (compound > 0) continue;
            if (tok.bytes.startsWith('/') || tok.bytes.startsWith('(') || tok.bytes.startsWith('<') ||
                isPdfNumberToken(tok.bytes)) {
                operands.push_back(tok);
                if (operands.size() > 6) operands.erase(operands.begin());
                continue;
            }
            if (tok.bytes == "q") {
                stack.push_back({matrix, clipped});
            } else if (tok.bytes == "Q") {
                if (stack.empty()) return hits;
                matrix = stack.back().first;
                clipped = stack.back().second;
                stack.pop_back();
            } else if (tok.bytes == "cm") {
                if (operands.size() != 6) return hits;
                double v[6] = {};
                for (int k = 0; k < 6; ++k) if (!isPdfNumberToken(operands[k].bytes, &v[k])) return hits;
                const fz_matrix m{static_cast<float>(v[0]), static_cast<float>(v[1]),
                                  static_cast<float>(v[2]), static_cast<float>(v[3]),
                                  static_cast<float>(v[4]), static_cast<float>(v[5])};
                matrix = mupdf::ll_fz_concat(m, matrix);
            } else if (tok.bytes == "W" || tok.bytes == "W*" || tok.bytes == "gs") {
                clipped = true;
            } else if (tok.bytes == "Tr" && !operands.empty()) {
                double mode = 0.0;
                if (isPdfNumberToken(operands.back().bytes, &mode) && mode >= 4.0) clipped = true;
            } else if (tok.bytes == "Do") {
                if (operands.size() == 1 && operands[0].bytes.startsWith('/')) {
                    const QByteArray name = decodePdfNameToken(operands[0].bytes);
                    const double det = static_cast<double>(matrix.a) * matrix.d - static_cast<double>(matrix.b) * matrix.c;
                    if (!excluded.contains(xref) && counts.value(xref) == 1 &&
                        imgNames.contains(name) && !clipped && std::fabs(det) > 1e-10) {
                        const fz_matrix full = mupdf::ll_fz_concat(matrix, pageMatrix);
                        const fz_rect unit{0.0f, 0.0f, 1.0f, 1.0f};
                        const fz_rect r = xformRect(unit, full);
                        if (std::isfinite(r.x0) && std::isfinite(r.y0) && std::isfinite(r.x1) && std::isfinite(r.y1) &&
                            (r.x1 - r.x0) > 0.1f && (r.y1 - r.y0) > 0.1f) {
                            hits.push_back({xref, ordinal, operands[0].start, tok.end, operands[0].bytes, matrix, r});
                        }
                    }
                    ++ordinal;
                }
            }
            operands.clear();
        }
    }
    return hits;
}

double detectPageOriginalDpi(pdf_document* doc, int pageIndex, double pageW, double pageH) {
    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    pdf_obj* res = pageObj ? mupdf::ll_pdf_dict_gets(pageObj, "Resources") : nullptr;
    pdf_obj* xobj = res ? mupdf::ll_pdf_dict_gets(res, "XObject") : nullptr;
    if (!xobj || !mupdf::ll_pdf_is_dict(xobj)) {
        return 300.0;
    }

    QHash<QByteArray, std::pair<int, int>> imgDims;
    const int len = mupdf::ll_pdf_dict_len(xobj);
    for (int i = 0; i < len; ++i) {
        pdf_obj* k = mupdf::ll_pdf_dict_get_key(xobj, i);
        pdf_obj* v = mupdf::ll_pdf_dict_get_val(xobj, i);
        if (!k || !v) continue;
        pdf_obj* sub = mupdf::ll_pdf_dict_gets(v, "Subtype");
        const char* subName = sub ? mupdf::ll_pdf_to_name(sub) : nullptr;
        if (!subName || std::strcmp(subName, "Image") != 0) continue;
        const char* kn = mupdf::ll_pdf_to_name(k);
        if (!kn || kn[0] == '\0') continue;
        pdf_obj* wObj = mupdf::ll_pdf_dict_gets(v, "Width");
        pdf_obj* hObj = mupdf::ll_pdf_dict_gets(v, "Height");
        const int iw = wObj ? mupdf::ll_pdf_to_int(wObj) : 0;
        const int ih = hObj ? mupdf::ll_pdf_to_int(hObj) : 0;
        if (iw >= 16 && ih >= 16) {
            imgDims.insert(QByteArray(kn), {iw, ih});
        }
    }
    if (imgDims.isEmpty()) {
        return 300.0;
    }

    double maxDpi = 0.0;
    QSet<QByteArray> matched;
    const auto hits = scanExistingImagesOnPage(doc, pageIndex);
    for (const auto& hit : hits) {
        const QByteArray name = decodePdfNameToken(hit.nameToken);
        const auto it = imgDims.constFind(name);
        if (it == imgDims.cend()) continue;
        matched.insert(name);
        const double dw = static_cast<double>(hit.displayRect.x1 - hit.displayRect.x0);
        const double dh = static_cast<double>(hit.displayRect.y1 - hit.displayRect.y0);
        if (dw > 0.5 && dh > 0.5) {
            const double dpiX = static_cast<double>(it.value().first) * 72.0 / dw;
            const double dpiY = static_cast<double>(it.value().second) * 72.0 / dh;
            maxDpi = std::max(maxDpi, std::max(dpiX, dpiY));
        }
    }

    if (pageW > 0.5 && pageH > 0.5) {
        for (auto it = imgDims.cbegin(); it != imgDims.cend(); ++it) {
            if (matched.contains(it.key())) continue;
            const double dpiX = static_cast<double>(it.value().first) * 72.0 / pageW;
            const double dpiY = static_cast<double>(it.value().second) * 72.0 / pageH;
            maxDpi = std::max(maxDpi, std::max(dpiX, dpiY));
        }
    }

    if (maxDpi <= 0.0) {
        return 300.0;
    }
    return std::clamp(maxDpi, 72.0, 600.0);
}

QByteArray buildRectStream(pdf_document* doc, int pageIndex, const QRectF& dispRect,
                           const double stroke[3], bool hasFill, const double fill[3], double lineWidth) {
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_matrix inv = displayToPdfMatrix(page.get());
    page.reset();
    const fz_point p0 = xformPt({static_cast<float>(dispRect.left()), static_cast<float>(dispRect.top())}, inv);
    const fz_point p1 = xformPt({static_cast<float>(dispRect.right()), static_cast<float>(dispRect.top())}, inv);
    const fz_point p2 = xformPt({static_cast<float>(dispRect.right()), static_cast<float>(dispRect.bottom())}, inv);
    const fz_point p3 = xformPt({static_cast<float>(dispRect.left()), static_cast<float>(dispRect.bottom())}, inv);
    QByteArray s = "q\n";
    s += formatDouble(lineWidth) + " w ";
    s += formatDouble(stroke[0]) + " " + formatDouble(stroke[1]) + " " + formatDouble(stroke[2]) + " RG ";
    if (hasFill) {
        s += formatDouble(fill[0]) + " " + formatDouble(fill[1]) + " " + formatDouble(fill[2]) + " rg ";
    }
    s += formatDouble(p0.x) + " " + formatDouble(p0.y) + " m " +
         formatDouble(p1.x) + " " + formatDouble(p1.y) + " l " +
         formatDouble(p2.x) + " " + formatDouble(p2.y) + " l " +
         formatDouble(p3.x) + " " + formatDouble(p3.y) + " l h ";
    s += hasFill ? "B\nQ\n" : "S\nQ\n";
    return s;
}

QByteArray buildImageObjectStream(pdf_document* doc, int pageIndex, const QRectF& dispRect, const QByteArray& resName) {
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_matrix inv = displayToPdfMatrix(page.get());
    page.reset();
    const fz_point pLL = xformPt({static_cast<float>(dispRect.left()), static_cast<float>(dispRect.bottom())}, inv);
    const fz_point pLR = xformPt({static_cast<float>(dispRect.right()), static_cast<float>(dispRect.bottom())}, inv);
    const fz_point pUL = xformPt({static_cast<float>(dispRect.left()), static_cast<float>(dispRect.top())}, inv);
    return "q\n" + formatDouble(pLR.x - pLL.x) + " " + formatDouble(pLR.y - pLL.y) + " " +
           formatDouble(pUL.x - pLL.x) + " " + formatDouble(pUL.y - pLL.y) + " " +
           formatDouble(pLL.x) + " " + formatDouble(pLL.y) + " cm\n/" + resName + " Do\nQ\n";
}

pdf_obj* appendDedicatedStreamRef(pdf_document* doc, pdf_obj* pageObj, const QByteArray& data) {
    BufGuard buf(mupdf::ll_fz_new_buffer(static_cast<size_t>(data.size()) + 4));
    mupdf::ll_fz_append_data(buf.get(), data.constData(), static_cast<size_t>(data.size()));
    ObjGuard dict(mupdf::ll_pdf_new_dict(doc, 1));
    pdf_obj* streamRef = mupdf::ll_pdf_add_stream(doc, buf.get(), dict.get(), 0);
    pdf_obj* contents = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
    if (!contents) {
        mupdf::ll_pdf_dict_puts(pageObj, "Contents", streamRef);
    } else {
        ensureExistingContentsIsolated(doc, pageObj);
        pdf_obj* isolated = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
        if (isolated && mupdf::ll_pdf_is_array(isolated)) {
            mupdf::ll_pdf_array_push(isolated, streamRef);
        } else {
            ObjGuard arr(mupdf::ll_pdf_new_array(doc, 2));
            if (isolated) mupdf::ll_pdf_array_push(arr.get(), isolated);
            mupdf::ll_pdf_array_push(arr.get(), streamRef);
            mupdf::ll_pdf_dict_puts(pageObj, "Contents", arr.get());
        }
    }
    return streamRef;
}

void updateStreamBytesByXref(pdf_document* doc, int xref, const QByteArray& data) {
    ObjGuard ref(mupdf::ll_pdf_new_indirect(doc, xref, 0));
    BufGuard buf(mupdf::ll_fz_new_buffer(static_cast<size_t>(data.size()) + 1));
    if (!data.isEmpty()) {
        mupdf::ll_fz_append_data(buf.get(), data.constData(), static_cast<size_t>(data.size()));
    }
    mupdf::ll_pdf_update_stream(doc, ref.get(), buf.get(), 0);
}

void applyAddRectObject(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const auto rArr = op.value(QStringLiteral("rect")).toArray();
    if (rArr.size() < 4) fail(trKo("올바르지 않은 사각형 영역입니다."));
    const QRectF rect = QRectF(QPointF(rArr[0].toDouble(), rArr[1].toDouble()),
                               QPointF(rArr[2].toDouble(), rArr[3].toDouble())).normalized();
    const QString id = op.value(QStringLiteral("id")).toString(
        QStringLiteral("rect-%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
    double stroke[3] = {0.15, 0.39, 0.92};
    if (op.value(QStringLiteral("stroke")).isArray()) {
        const auto a = op.value(QStringLiteral("stroke")).toArray();
        if (a.size() >= 3) { stroke[0] = a[0].toDouble(); stroke[1] = a[1].toDouble(); stroke[2] = a[2].toDouble(); }
    }
    bool hasFill = false;
    double fill[3] = {1.0, 1.0, 1.0};
    if (op.value(QStringLiteral("fill")).isArray()) {
        const auto a = op.value(QStringLiteral("fill")).toArray();
        if (a.size() >= 3) { hasFill = true; fill[0] = a[0].toDouble(); fill[1] = a[1].toDouble(); fill[2] = a[2].toDouble(); }
    }
    const double lw = op.value(QStringLiteral("line_width")).toDouble(1.5);
    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIdx);
    const QByteArray streamData = buildRectStream(doc, pageIdx, rect, stroke, hasFill, fill, lw);
    ObjGuard streamRef(appendDedicatedStreamRef(doc, pageObj, streamData));
    QJsonArray objs = loadSpdfObjects(pageObj);
    QJsonObject meta{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), QStringLiteral("rectangle")},
        {QStringLiteral("rect"), QJsonArray{rect.left(), rect.top(), rect.right(), rect.bottom()}},
        {QStringLiteral("stream_ref"), mupdf::ll_pdf_to_num(streamRef.get())},
        {QStringLiteral("stroke"), QJsonArray{stroke[0], stroke[1], stroke[2]}},
        {QStringLiteral("line_width"), lw},
    };
    if (hasFill) meta.insert(QStringLiteral("fill"), QJsonArray{fill[0], fill[1], fill[2]});
    objs.append(meta);
    saveSpdfObjects(pageObj, objs);
}

void applyAddImageObject(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const auto rArr = op.value(QStringLiteral("rect")).toArray();
    if (rArr.size() < 4) fail(trKo("올바르지 않은 이미지 영역입니다."));
    const QRectF rect = QRectF(QPointF(rArr[0].toDouble(), rArr[1].toDouble()),
                               QPointF(rArr[2].toDouble(), rArr[3].toDouble())).normalized();
    QImage img;
    const QString b64 = op.value(QStringLiteral("image_base64")).toString();
    if (!b64.isEmpty()) {
        if (!img.loadFromData(QByteArray::fromBase64(b64.toLatin1()))) {
            fail(trKo("이미지 데이터를 읽을 수 없습니다."));
        }
    } else if (!img.load(op.value(QStringLiteral("image_path")).toString())) {
        fail(trKo("이미지 파일을 열 수 없습니다."));
    }
    QByteArray pngBytes;
    QBuffer qbuf(&pngBytes);
    qbuf.open(QIODevice::WriteOnly);
    img.convertToFormat(QImage::Format_RGBA8888).save(&qbuf, "PNG");
    BufGuard buf(mupdf::ll_fz_new_buffer_from_copied_data(
        reinterpret_cast<const unsigned char*>(pngBytes.constData()),
        static_cast<size_t>(pngBytes.size())));
    ImageGuard fzImg(mupdf::ll_fz_new_image_from_buffer(buf.get()));
    ObjGuard imgRef(mupdf::ll_pdf_add_image(doc, fzImg.get()));

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIdx);
    pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
    if (!res || !mupdf::ll_pdf_is_dict(res)) res = mupdf::ll_pdf_dict_puts_dict(pageObj, "Resources", 4);
    pdf_obj* xobj = mupdf::ll_pdf_dict_gets(res, "XObject");
    if (!xobj || !mupdf::ll_pdf_is_dict(xobj)) xobj = mupdf::ll_pdf_dict_puts_dict(res, "XObject", 4);
    const QByteArray resName = allocateUniqueXObjectName(xobj, "LflObj");
    mupdf::ll_pdf_dict_puts(xobj, resName.constData(), imgRef.get());

    const QByteArray streamData = buildImageObjectStream(doc, pageIdx, rect, resName);
    ObjGuard streamRef(appendDedicatedStreamRef(doc, pageObj, streamData));
    const QString id = op.value(QStringLiteral("id")).toString(
        QStringLiteral("img-%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
    QJsonArray objs = loadSpdfObjects(pageObj);
    objs.append(QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), QStringLiteral("image")},
        {QStringLiteral("rect"), QJsonArray{rect.left(), rect.top(), rect.right(), rect.bottom()}},
        {QStringLiteral("stream_ref"), mupdf::ll_pdf_to_num(streamRef.get())},
        {QStringLiteral("res_name"), QString::fromLatin1(resName)},
    });
    saveSpdfObjects(pageObj, objs);
}

void applyMoveObject(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const QString id = op.value(QStringLiteral("id")).toString();
    const auto rArr = op.value(QStringLiteral("rect")).toArray();
    if (rArr.size() < 4) fail(trKo("올바르지 않은 대상 영역입니다."));
    const QRectF newRect = QRectF(QPointF(rArr[0].toDouble(), rArr[1].toDouble()),
                                  QPointF(rArr[2].toDouble(), rArr[3].toDouble())).normalized();
    if (newRect.width() < 1.0 || newRect.height() < 1.0) fail(trKo("개체 크기가 너무 작습니다."));

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIdx);
    QJsonArray objs = loadSpdfObjects(pageObj);
    for (int i = 0; i < objs.size(); ++i) {
        QJsonObject meta = objs[i].toObject();
        if (meta.value(QStringLiteral("id")).toString() != id) continue;
        const int sr = meta.value(QStringLiteral("stream_ref")).toInt(0);
        if (sr <= 0) fail(trKo("개체 스트림 참조가 유효하지 않습니다."));
        if (meta.value(QStringLiteral("kind")).toString() == QLatin1String("rectangle")) {
            double stroke[3] = {0.15, 0.39, 0.92};
            const auto sa = meta.value(QStringLiteral("stroke")).toArray();
            if (sa.size() >= 3) { stroke[0] = sa[0].toDouble(); stroke[1] = sa[1].toDouble(); stroke[2] = sa[2].toDouble(); }
            if (op.contains(QStringLiteral("stroke")) && op.value(QStringLiteral("stroke")).isArray()) {
                const auto nsa = op.value(QStringLiteral("stroke")).toArray();
                if (nsa.size() >= 3) {
                    stroke[0] = std::clamp(nsa[0].toDouble(), 0.0, 1.0);
                    stroke[1] = std::clamp(nsa[1].toDouble(), 0.0, 1.0);
                    stroke[2] = std::clamp(nsa[2].toDouble(), 0.0, 1.0);
                    meta.insert(QStringLiteral("stroke"), QJsonArray{stroke[0], stroke[1], stroke[2]});
                }
            }
            bool hasFill = false;
            double fill[3] = {1.0, 1.0, 1.0};
            if (meta.value(QStringLiteral("fill")).isArray()) {
                const auto fa = meta.value(QStringLiteral("fill")).toArray();
                if (fa.size() >= 3) { hasFill = true; fill[0] = fa[0].toDouble(); fill[1] = fa[1].toDouble(); fill[2] = fa[2].toDouble(); }
            }
            if (op.contains(QStringLiteral("fill"))) {
                const QJsonValue fv = op.value(QStringLiteral("fill"));
                if (fv.isArray()) {
                    const auto nfa = fv.toArray();
                    if (nfa.size() >= 3) {
                        hasFill = true;
                        fill[0] = std::clamp(nfa[0].toDouble(), 0.0, 1.0);
                        fill[1] = std::clamp(nfa[1].toDouble(), 0.0, 1.0);
                        fill[2] = std::clamp(nfa[2].toDouble(), 0.0, 1.0);
                        meta.insert(QStringLiteral("fill"), QJsonArray{fill[0], fill[1], fill[2]});
                    } else {
                        hasFill = false;
                        meta.remove(QStringLiteral("fill"));
                    }
                } else if (fv.isNull()) {
                    hasFill = false;
                    meta.remove(QStringLiteral("fill"));
                }
            }
            double lw = meta.value(QStringLiteral("line_width")).toDouble(1.5);
            if (op.contains(QStringLiteral("line_width"))) {
                const double nlw = op.value(QStringLiteral("line_width")).toDouble(-1.0);
                if (nlw > 0.0) {
                    lw = std::clamp(nlw, 0.25, 20.0);
                    meta.insert(QStringLiteral("line_width"), lw);
                }
            }
            updateStreamBytesByXref(doc, sr, buildRectStream(doc, pageIdx, newRect, stroke, hasFill, fill, lw));
        } else {
            const QByteArray resName = meta.value(QStringLiteral("res_name")).toString().toLatin1();
            updateStreamBytesByXref(doc, sr, buildImageObjectStream(doc, pageIdx, newRect, resName));
        }
        meta.insert(QStringLiteral("rect"), QJsonArray{newRect.left(), newRect.top(), newRect.right(), newRect.bottom()});
        objs[i] = meta;
        saveSpdfObjects(pageObj, objs);
        return;
    }

    // Existing direct image placement: rewrite only that single /ImX Do span!
    const auto hits = scanExistingImagesOnPage(doc, pageIdx);
    for (const auto& h : hits) {
        const QString hitId = QStringLiteral("existing-image:%1:%2").arg(h.contentXref).arg(h.ordinal);
        if (hitId != id) continue;
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        const fz_matrix invPage = displayToPdfMatrix(page.get());
        page.reset();

        const fz_rect oldPdf = xformRect(h.displayRect, invPage);
        const fz_rect newPdf = xformRect({static_cast<float>(newRect.left()), static_cast<float>(newRect.top()),
                                          static_cast<float>(newRect.right()), static_cast<float>(newRect.bottom())}, invPage);
        const double ow = std::max(0.01, static_cast<double>(oldPdf.x1 - oldPdf.x0));
        const double oh = std::max(0.01, static_cast<double>(oldPdf.y1 - oldPdf.y0));
        const double sx = static_cast<double>(newPdf.x1 - newPdf.x0) / ow;
        const double sy = static_cast<double>(newPdf.y1 - newPdf.y0) / oh;

        const fz_matrix t1{1.0f, 0.0f, 0.0f, 1.0f, -oldPdf.x0, -oldPdf.y0};
        const fz_matrix sc{static_cast<float>(sx), 0.0f, 0.0f, static_cast<float>(sy), 0.0f, 0.0f};
        const fz_matrix t2{1.0f, 0.0f, 0.0f, 1.0f, newPdf.x0, newPdf.y0};
        const fz_matrix deltaPdf = mupdf::ll_fz_concat(mupdf::ll_fz_concat(t1, sc), t2);
        const fz_matrix invCtm = mupdf::ll_fz_invert_matrix(h.ctm);
        const fz_matrix localDelta = mupdf::ll_fz_concat(mupdf::ll_fz_concat(h.ctm, deltaPdf), invCtm);

        ObjGuard ref(mupdf::ll_pdf_new_indirect(doc, h.contentXref, 0));
        BufGuard buf(mupdf::ll_pdf_load_stream(ref.get()));
        unsigned char* raw = nullptr;
        const size_t len = mupdf::ll_fz_buffer_storage(buf.get(), &raw);
        QByteArray data(reinterpret_cast<const char*>(raw), static_cast<int>(len));
        const QByteArray repl = "q " + formatDouble(localDelta.a) + " " + formatDouble(localDelta.b) + " " +
                                formatDouble(localDelta.c) + " " + formatDouble(localDelta.d) + " " +
                                formatDouble(localDelta.e) + " " + formatDouble(localDelta.f) + " cm " +
                                h.nameToken + " Do Q";
        data.replace(h.spanStart, h.spanEnd - h.spanStart, repl);
        updateStreamBytesByXref(doc, h.contentXref, data);
        return;
    }
    fail(trKo("이동할 개체를 찾을 수 없습니다."));
}

void applyDeleteObject(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const QString id = op.value(QStringLiteral("id")).toString();

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIdx);
    QJsonArray objs = loadSpdfObjects(pageObj);
    for (int i = 0; i < objs.size(); ++i) {
        const QJsonObject meta = objs[i].toObject();
        if (meta.value(QStringLiteral("id")).toString() != id) continue;
        const int sr = meta.value(QStringLiteral("stream_ref")).toInt(0);
        if (sr > 0) updateStreamBytesByXref(doc, sr, QByteArray(" "));
        objs.removeAt(i);
        saveSpdfObjects(pageObj, objs);
        return;
    }

    const auto hits = scanExistingImagesOnPage(doc, pageIdx);
    for (const auto& h : hits) {
        const QString hitId = QStringLiteral("existing-image:%1:%2").arg(h.contentXref).arg(h.ordinal);
        if (hitId != id) continue;
        ObjGuard ref(mupdf::ll_pdf_new_indirect(doc, h.contentXref, 0));
        BufGuard buf(mupdf::ll_pdf_load_stream(ref.get()));
        unsigned char* raw = nullptr;
        const size_t len = mupdf::ll_fz_buffer_storage(buf.get(), &raw);
        QByteArray data(reinterpret_cast<const char*>(raw), static_cast<int>(len));
        data.replace(h.spanStart, h.spanEnd - h.spanStart, QByteArray(" "));
        updateStreamBytesByXref(doc, h.contentXref, data);
        return;
    }
    fail(trKo("삭제할 개체를 찾을 수 없습니다."));
}

void applyReplaceImageObject(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const QString id = op.value(QStringLiteral("id")).toString();
    if (id.isEmpty()) fail(trKo("교체할 이미지를 찾을 수 없습니다."));

    QImage img;
    const QString b64 = op.value(QStringLiteral("image_base64")).toString();
    if (!b64.isEmpty()) {
        if (!img.loadFromData(QByteArray::fromBase64(b64.toLatin1()))) {
            fail(trKo("이미지 데이터를 읽을 수 없습니다."));
        }
    } else if (!img.load(op.value(QStringLiteral("image_path")).toString())) {
        fail(trKo("이미지 파일을 열 수 없습니다."));
    }

    bool hasRectOverride = false;
    QRectF rectOverride;
    if (op.contains(QStringLiteral("rect")) && op.value(QStringLiteral("rect")).isArray()) {
        const auto rArr = op.value(QStringLiteral("rect")).toArray();
        if (rArr.size() < 4) fail(trKo("올바르지 않은 이미지 영역입니다."));
        rectOverride = QRectF(QPointF(rArr[0].toDouble(), rArr[1].toDouble()),
                              QPointF(rArr[2].toDouble(), rArr[3].toDouble())).normalized();
        if (rectOverride.width() < 1.0 || rectOverride.height() < 1.0) {
            fail(trKo("개체 크기가 너무 작습니다."));
        }
        hasRectOverride = true;
    }

    auto createFreshImageXObject = [&](pdf_obj* pageObj) -> QByteArray {
        QByteArray pngBytes;
        QBuffer qbuf(&pngBytes);
        qbuf.open(QIODevice::WriteOnly);
        img.convertToFormat(QImage::Format_RGBA8888).save(&qbuf, "PNG");
        BufGuard buf(mupdf::ll_fz_new_buffer_from_copied_data(
            reinterpret_cast<const unsigned char*>(pngBytes.constData()),
            static_cast<size_t>(pngBytes.size())));
        ImageGuard fzImg(mupdf::ll_fz_new_image_from_buffer(buf.get()));
        ObjGuard imgRef(mupdf::ll_pdf_add_image(doc, fzImg.get()));

        pdf_obj* res = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
        if (!res || !mupdf::ll_pdf_is_dict(res)) res = mupdf::ll_pdf_dict_puts_dict(pageObj, "Resources", 4);
        pdf_obj* xobj = mupdf::ll_pdf_dict_gets(res, "XObject");
        if (!xobj || !mupdf::ll_pdf_is_dict(xobj)) xobj = mupdf::ll_pdf_dict_puts_dict(res, "XObject", 4);
        const QByteArray resName = allocateUniqueXObjectName(xobj, "LflObj");
        mupdf::ll_pdf_dict_puts(xobj, resName.constData(), imgRef.get());
        return resName;
    };

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIdx);
    QJsonArray objs = loadSpdfObjects(pageObj);
    for (int i = 0; i < objs.size(); ++i) {
        QJsonObject meta = objs[i].toObject();
        if (meta.value(QStringLiteral("id")).toString() != id) continue;
        if (meta.value(QStringLiteral("kind")).toString() != QLatin1String("image")) {
            fail(trKo("교체할 이미지를 찾을 수 없습니다."));
        }
        const int sr = meta.value(QStringLiteral("stream_ref")).toInt(0);
        if (sr <= 0) fail(trKo("개체 스트림 참조가 유효하지 않습니다."));

        QRectF targetRect = rectOverride;
        if (!hasRectOverride) {
            const auto ra = meta.value(QStringLiteral("rect")).toArray();
            if (ra.size() < 4) fail(trKo("올바르지 않은 이미지 영역입니다."));
            targetRect = QRectF(QPointF(ra[0].toDouble(), ra[1].toDouble()),
                                QPointF(ra[2].toDouble(), ra[3].toDouble())).normalized();
        }
        const QByteArray newResName = createFreshImageXObject(pageObj);
        updateStreamBytesByXref(doc, sr, buildImageObjectStream(doc, pageIdx, targetRect, newResName));
        meta.insert(QStringLiteral("res_name"), QString::fromLatin1(newResName));
        meta.insert(QStringLiteral("rect"), QJsonArray{
            targetRect.left(), targetRect.top(), targetRect.right(), targetRect.bottom()});
        objs[i] = meta;
        saveSpdfObjects(pageObj, objs);
        return;
    }

    const auto hits = scanExistingImagesOnPage(doc, pageIdx);
    for (const auto& h : hits) {
        const QString hitId = QStringLiteral("existing-image:%1:%2").arg(h.contentXref).arg(h.ordinal);
        if (hitId != id) continue;

        const QByteArray newResName = createFreshImageXObject(pageObj);
        const QRectF oldDisp(QPointF(h.displayRect.x0, h.displayRect.y0),
                             QPointF(h.displayRect.x1, h.displayRect.y1));
        const bool sameRect = !hasRectOverride ||
            (std::abs(rectOverride.left() - oldDisp.left()) <= 0.01 &&
             std::abs(rectOverride.top() - oldDisp.top()) <= 0.01 &&
             std::abs(rectOverride.right() - oldDisp.right()) <= 0.01 &&
             std::abs(rectOverride.bottom() - oldDisp.bottom()) <= 0.01);

        QByteArray repl;
        if (sameRect) {
            repl = "/" + newResName + " Do";
        } else {
            PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
            const fz_matrix invPage = displayToPdfMatrix(page.get());
            page.reset();

            const fz_rect oldPdf = xformRect(h.displayRect, invPage);
            const fz_rect newPdf = xformRect(
                {static_cast<float>(rectOverride.left()), static_cast<float>(rectOverride.top()),
                 static_cast<float>(rectOverride.right()), static_cast<float>(rectOverride.bottom())},
                invPage);
            const double ow = std::max(0.01, static_cast<double>(oldPdf.x1 - oldPdf.x0));
            const double oh = std::max(0.01, static_cast<double>(oldPdf.y1 - oldPdf.y0));
            const double sx = static_cast<double>(newPdf.x1 - newPdf.x0) / ow;
            const double sy = static_cast<double>(newPdf.y1 - newPdf.y0) / oh;

            const fz_matrix t1{1.0f, 0.0f, 0.0f, 1.0f, -oldPdf.x0, -oldPdf.y0};
            const fz_matrix sc{static_cast<float>(sx), 0.0f, 0.0f, static_cast<float>(sy), 0.0f, 0.0f};
            const fz_matrix t2{1.0f, 0.0f, 0.0f, 1.0f, newPdf.x0, newPdf.y0};
            const fz_matrix deltaPdf = mupdf::ll_fz_concat(mupdf::ll_fz_concat(t1, sc), t2);
            const fz_matrix invCtm = mupdf::ll_fz_invert_matrix(h.ctm);
            const fz_matrix localDelta = mupdf::ll_fz_concat(mupdf::ll_fz_concat(h.ctm, deltaPdf), invCtm);
            repl = "q " + formatDouble(localDelta.a) + " " + formatDouble(localDelta.b) + " " +
                   formatDouble(localDelta.c) + " " + formatDouble(localDelta.d) + " " +
                   formatDouble(localDelta.e) + " " + formatDouble(localDelta.f) + " cm /" +
                   newResName + " Do Q";
        }

        ObjGuard ref(mupdf::ll_pdf_new_indirect(doc, h.contentXref, 0));
        BufGuard buf(mupdf::ll_pdf_load_stream(ref.get()));
        unsigned char* raw = nullptr;
        const size_t len = mupdf::ll_fz_buffer_storage(buf.get(), &raw);
        QByteArray data(reinterpret_cast<const char*>(raw), static_cast<int>(len));
        data.replace(h.spanStart, h.spanEnd - h.spanStart, repl);
        updateStreamBytesByXref(doc, h.contentXref, data);
        return;
    }
    fail(trKo("교체할 이미지를 찾을 수 없습니다."));
}

void applyRedactRect(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);

    std::vector<fz_rect> rects;
    auto pushRect = [&](const QJsonArray& a) {
        if (a.size() < 4) return;
        const float x0 = static_cast<float>(std::min(a[0].toDouble(), a[2].toDouble()));
        const float y0 = static_cast<float>(std::min(a[1].toDouble(), a[3].toDouble()));
        const float x1 = static_cast<float>(std::max(a[0].toDouble(), a[2].toDouble()));
        const float y1 = static_cast<float>(std::max(a[1].toDouble(), a[3].toDouble()));
        if (std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1) &&
            (x1 - x0) >= 1.0f && (y1 - y0) >= 1.0f) {
            rects.push_back({x0, y0, x1, y1});
        }
    };
    if (op.contains(QStringLiteral("rects")) && op.value(QStringLiteral("rects")).isArray()) {
        for (const auto& rv : op.value(QStringLiteral("rects")).toArray()) {
            if (rv.isArray()) pushRect(rv.toArray());
        }
    } else if (op.contains(QStringLiteral("rect")) && op.value(QStringLiteral("rect")).isArray()) {
        pushRect(op.value(QStringLiteral("rect")).toArray());
    }
    if (rects.empty()) fail(trKo("올바르지 않은 리댁션 영역입니다."));

    float fill[3] = {0.0f, 0.0f, 0.0f};
    if (op.contains(QStringLiteral("fill")) && op.value(QStringLiteral("fill")).isArray()) {
        const auto fa = op.value(QStringLiteral("fill")).toArray();
        if (fa.size() >= 3) {
            fill[0] = static_cast<float>(std::clamp(fa[0].toDouble(), 0.0, 1.0));
            fill[1] = static_cast<float>(std::clamp(fa[1].toDouble(), 0.0, 1.0));
            fill[2] = static_cast<float>(std::clamp(fa[2].toDouble(), 0.0, 1.0));
        }
    }
    const bool isBlack = (fill[0] < 0.01f && fill[1] < 0.01f && fill[2] < 0.01f);

    int imageMethod = PDF_REDACT_IMAGE_PIXELS;
    if (op.contains(QStringLiteral("image_method"))) {
        const int v = op.value(QStringLiteral("image_method")).toInt(PDF_REDACT_IMAGE_PIXELS);
        if (v >= PDF_REDACT_IMAGE_NONE && v <= PDF_REDACT_IMAGE_REMOVE_UNLESS_INVISIBLE) {
            imageMethod = v;
        }
    }
    int lineArtMethod = PDF_REDACT_LINE_ART_REMOVE_IF_TOUCHED;
    if (op.contains(QStringLiteral("line_art"))) {
        const int v = op.value(QStringLiteral("line_art")).toInt(PDF_REDACT_LINE_ART_REMOVE_IF_TOUCHED);
        if (v >= PDF_REDACT_LINE_ART_NONE && v <= PDF_REDACT_LINE_ART_REMOVE_IF_TOUCHED) {
            lineArtMethod = v;
        }
    }

    {
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        for (const fz_rect& rc : rects) {
            pdf_annot* r = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_REDACT);
            mupdf::ll_pdf_set_annot_rect(r, rc);
            mupdf::ll_pdf_update_annot(r);
        }
        pdf_redact_options opts{};
        opts.black_boxes = isBlack ? 1 : 0;
        opts.image_method = imageMethod;
        opts.line_art = lineArtMethod;
        opts.text = PDF_REDACT_TEXT_REMOVE;
        mupdf::ll_pdf_redact_page(doc, page.get(), &opts);
    }

    if (!isBlack) {
        for (const fz_rect& rc : rects) {
            drawFilledRectOverlay(doc, pageIdx, rc, fill[0], fill[1], fill[2]);
        }
    }

    // ll_pdf_redact_page consolidates/rewrites page /Contents streams, so drop stale object metadata.
    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIdx);
    if (!loadSpdfObjects(pageObj).isEmpty()) {
        saveSpdfObjects(pageObj, QJsonArray{});
    }
}

// --- HWPX native ZIP + XML plain-text & memo editor -------------------------

struct ArchiveGuard {
    fz_archive* ptr = nullptr;
    explicit ArchiveGuard(fz_archive* p = nullptr) noexcept : ptr(p) {}
    ~ArchiveGuard() { reset(); }
    void reset(fz_archive* p = nullptr) noexcept {
        if (ptr) { try { mupdf::ll_fz_drop_archive(ptr); } catch (...) {} ptr = nullptr; }
        ptr = p;
    }
    fz_archive* get() const noexcept { return ptr; }
};

struct ZipWriterGuard {
    fz_zip_writer* ptr = nullptr;
    explicit ZipWriterGuard(fz_zip_writer* p = nullptr) noexcept : ptr(p) {}
    ~ZipWriterGuard() { reset(); }
    void reset(fz_zip_writer* p = nullptr) noexcept {
        if (ptr) { try { mupdf::ll_fz_drop_zip_writer(ptr); } catch (...) {} ptr = nullptr; }
        ptr = p;
    }
    fz_zip_writer* get() const noexcept { return ptr; }
};

constexpr qint64 kHwpxSectionLimit = 32LL * 1024LL * 1024LL;
constexpr qint64 kHwpxPackageLimit = 512LL * 1024LL * 1024LL;

bool isLegacyHwpFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    static const QByteArray kOle2 = QByteArray::fromHex("d0cf11e0a1b11ae1");
    return f.read(8) == kOle2;
}

QString xmlUnescape(const QString& s) {
    QString out;
    out.reserve(s.size());
    const int n = s.size();
    int i = 0;
    while (i < n) {
        if (s[i] == QLatin1Char('&')) {
            const int semi = s.indexOf(QLatin1Char(';'), i + 1);
            if (semi > i + 1 && semi - i <= 16) {
                const QString ent = s.mid(i + 1, semi - i - 1);
                if (ent == QLatin1String("lt")) { out += QLatin1Char('<'); i = semi + 1; continue; }
                if (ent == QLatin1String("gt")) { out += QLatin1Char('>'); i = semi + 1; continue; }
                if (ent == QLatin1String("quot")) { out += QLatin1Char('"'); i = semi + 1; continue; }
                if (ent == QLatin1String("apos")) { out += QLatin1Char('\''); i = semi + 1; continue; }
                if (ent == QLatin1String("amp")) { out += QLatin1Char('&'); i = semi + 1; continue; }
                if (ent.startsWith(QLatin1Char('#'))) {
                    bool ok = false;
                    uint cp = 0;
                    if (ent.size() > 2 && (ent[1] == QLatin1Char('x') || ent[1] == QLatin1Char('X'))) {
                        cp = ent.mid(2).toUInt(&ok, 16);
                    } else {
                        cp = ent.mid(1).toUInt(&ok, 10);
                    }
                    if (ok && cp >= 1 && cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                        const char32_t u32 = static_cast<char32_t>(cp);
                        out += QString::fromUcs4(&u32, 1);
                        i = semi + 1;
                        continue;
                    }
                }
            }
        }
        out += s[i++];
    }
    return out;
}

QByteArray xmlEscapeBytes(const QString& s) {
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar ch : s) {
        if (ch == QLatin1Char('&')) out += QStringLiteral("&amp;");
        else if (ch == QLatin1Char('<')) out += QStringLiteral("&lt;");
        else if (ch == QLatin1Char('>')) out += QStringLiteral("&gt;");
        else if (ch == QLatin1Char('"')) out += QStringLiteral("&quot;");
        else out += ch;
    }
    return out.toUtf8();
}

QByteArray extractXmlAttr(const QByteArray& rawTag, const char* attrName) {
    const QByteArray needle = QByteArray(attrName) + "=\"";
    int idx = rawTag.indexOf(needle);
    while (idx >= 0) {
        if (idx == 0 || rawTag[idx - 1] == ' ' || rawTag[idx - 1] == '\t' || rawTag[idx - 1] == '\r' || rawTag[idx - 1] == '\n') {
            const int vStart = idx + needle.size();
            const int vEnd = rawTag.indexOf('"', vStart);
            if (vEnd >= vStart) {
                return rawTag.mid(vStart, vEnd - vStart);
            }
            return QByteArray();
        }
        idx = rawTag.indexOf(needle, idx + 1);
    }
    return QByteArray();
}

struct HwpxRunParsed {
    int index = 0;
    QString section;
    int paragraph = 0;
    bool cell = false;
    QString text;
    int startByte = 0;
    int endByte = 0;
    int runCloseByte = 0;
    QByteArray nsPrefix;
};

struct HwpxMemoParsed {
    int index = 0;
    QString section;
    QString author;
    QString text;
    QByteArray fieldBeginId;
    QByteArray fieldIdAttr;
    int fieldBeginByte = 0;
    int fieldEndByte = 0;
    int fieldEndCtrlStart = -1;
    int fieldEndCtrlEnd = -1;
    int subListStartByte = 0;
    int subListInnerStart = -1;
    int subListInnerEnd = -1;
    int subListEndByte = 0;
    QByteArray paraOpenTag;
    QByteArray runOpenTag;
    int firstTextStart = -1;
    int firstTextEnd = -1;
    QByteArray nsPrefix;
    QString anchorText;
    bool editable = false;
};

void parseHwpxSectionXml(const QString& sectionName, const QByteArray& xml,
                         std::vector<HwpxRunParsed>& runs, std::vector<HwpxMemoParsed>& memos,
                         quint32& maxFieldId, int& maxMemoNum) {
    if (xml.size() > kHwpxSectionLimit) fail(trKo("HWPX 섹션 크기가 허용 한도를 초과했습니다."));
    int pos = 0;
    const int total = xml.size();
    int cellDepth = 0;
    int paraIndex = -1;
    int memoDepth = 0;
    int activeMemoIdx = -1;
    int subListDepth = 0;
    bool inTextTag = false;
    int textSegmentStart = 0;
    bool emittedInTextTag = false;
    QByteArray curNsPrefix;
    std::vector<int> openRunIndices;

    auto flushTextSegment = [&](int segEnd, bool allowEmpty) {
        if (segEnd < textSegmentStart) return;
        const QByteArray slice = xml.mid(textSegmentStart, segEnd - textSegmentStart);
        if (slice.isEmpty() && !allowEmpty) return;
        const QString content = xmlUnescape(QString::fromUtf8(slice));
        if (activeMemoIdx >= 0 && subListDepth > 0) {
            auto& m = memos[activeMemoIdx];
            if (m.firstTextStart < 0 && allowEmpty) {
                m.firstTextStart = textSegmentStart;
                m.firstTextEnd = segEnd;
            } else if (m.firstTextStart < 0 && !slice.isEmpty()) {
                m.firstTextStart = textSegmentStart;
                m.firstTextEnd = segEnd;
            }
            if (!m.text.isEmpty() && !content.isEmpty()) m.text += QLatin1Char('\n');
            m.text += content;
            emittedInTextTag = true;
        } else if (memoDepth == 0) {
            HwpxRunParsed r;
            r.index = static_cast<int>(runs.size());
            r.section = sectionName;
            r.paragraph = std::max(0, paraIndex);
            r.cell = (cellDepth > 0);
            r.text = content;
            r.startByte = textSegmentStart;
            r.endByte = segEnd;
            r.runCloseByte = segEnd;
            r.nsPrefix = curNsPrefix;
            openRunIndices.push_back(r.index);
            runs.push_back(r);
            emittedInTextTag = true;
        }
    };

    while (pos < total) {
        const int lt = xml.indexOf('<', pos);
        if (lt < 0) break;
        const int gt = xml.indexOf('>', lt + 1);
        if (gt < 0) break;
        const QByteArray rawTag = xml.mid(lt, gt - lt + 1);
        pos = gt + 1;

        if (rawTag.startsWith("<?") || rawTag.startsWith("<!")) continue;
        const bool isClose = rawTag.startsWith("</");
        const bool selfClose = !isClose && rawTag.endsWith("/>");
        int nameStart = isClose ? 2 : 1;
        int nameEnd = nameStart;
        while (nameEnd < rawTag.size()) {
            const char ch = rawTag[nameEnd];
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '/' || ch == '>') break;
            ++nameEnd;
        }
        const QByteArray fullName = rawTag.mid(nameStart, nameEnd - nameStart);
        const int colon = fullName.indexOf(':');
        const QByteArray localName = (colon >= 0) ? fullName.mid(colon + 1) : fullName;
        const QByteArray nsPrefix = (colon >= 0) ? fullName.left(colon + 1) : QByteArray();

        if (inTextTag && !(isClose && localName == "t")) {
            // Preserve inline child XML tags (e.g. <hp:tab/>, <hp:lineBreak/>) untouched.
            if (lt > textSegmentStart) {
                flushTextSegment(lt, false);
            }
            textSegmentStart = pos;
            continue;
        }

        if (!isClose && localName == "tc" && !selfClose) {
            ++cellDepth;
        } else if (isClose && localName == "tc" && cellDepth > 0) {
            --cellDepth;
        } else if (!isClose && localName == "p") {
            if (memoDepth == 0) {
                ++paraIndex;
            } else if (activeMemoIdx >= 0 && subListDepth > 0 && memos[activeMemoIdx].paraOpenTag.isEmpty() && !selfClose) {
                memos[activeMemoIdx].paraOpenTag = rawTag;
            }
        } else if (!isClose && localName == "run") {
            if (memoDepth == 0) {
                openRunIndices.clear();
            } else if (activeMemoIdx >= 0 && subListDepth > 0 && memos[activeMemoIdx].runOpenTag.isEmpty() && !selfClose) {
                memos[activeMemoIdx].runOpenTag = rawTag;
            }
        } else if (!isClose && localName == "fieldBegin") {
            const QByteArray fidAttr = extractXmlAttr(rawTag, "fieldid");
            const QByteArray idAttr = extractXmlAttr(rawTag, "id");
            bool ok = false;
            const quint32 fv = fidAttr.toUInt(&ok);
            if (ok && fv > maxFieldId) maxFieldId = fv;
            ok = false;
            const quint32 iv = idAttr.toUInt(&ok);
            if (ok && iv > maxFieldId) maxFieldId = iv;

            if (rawTag.contains("type=\"MEMO\"")) {
                ++memoDepth;
                HwpxMemoParsed m;
                m.index = static_cast<int>(memos.size());
                m.section = sectionName;
                m.fieldBeginId = idAttr;
                m.fieldIdAttr = fidAttr;
                m.fieldBeginByte = lt;
                m.nsPrefix = nsPrefix;
                // Record nearest preceding body text in this section for live preview jump.
                for (int ri = static_cast<int>(runs.size()) - 1; ri >= 0; --ri) {
                    if (runs[ri].section != sectionName) break;
                    const QString t = runs[ri].text.simplified();
                    if (!t.isEmpty()) {
                        m.anchorText = t.left(80);
                        break;
                    }
                }
                // Walk back to enclosing <ctrl> if immediately adjacent.
                const int prevCtrl = xml.lastIndexOf("<" + nsPrefix + "ctrl", lt);
                if (prevCtrl >= 0 && lt - prevCtrl < 120) {
                    const int prevGt = xml.indexOf('>', prevCtrl);
                    if (prevGt >= 0 && prevGt + 1 == lt) m.fieldBeginByte = prevCtrl;
                }
                activeMemoIdx = static_cast<int>(memos.size());
                memos.push_back(m);
            }
        } else if (isClose && localName == "fieldBegin" && memoDepth > 0) {
            if (activeMemoIdx >= 0) {
                int endByte = pos;
                const QByteArray ctrlClose = "</" + memos[activeMemoIdx].nsPrefix + "ctrl>";
                if (xml.mid(pos, ctrlClose.size()) == ctrlClose) endByte = pos + ctrlClose.size();
                memos[activeMemoIdx].fieldEndByte = endByte;
                memos[activeMemoIdx].editable =
                    (memos[activeMemoIdx].subListInnerStart >= 0 &&
                     memos[activeMemoIdx].subListInnerEnd >= memos[activeMemoIdx].subListInnerStart) ||
                    (memos[activeMemoIdx].firstTextStart >= 0);
                // Extract author and memo number parameters inside fieldBegin..fieldEnd.
                const QByteArray fieldXml = xml.mid(memos[activeMemoIdx].fieldBeginByte,
                                                    endByte - memos[activeMemoIdx].fieldBeginByte);
                static const QRegularExpression authorRe(
                    QStringLiteral(R"(name="Author">([^<]*)</)"));
                const auto am = authorRe.match(QString::fromUtf8(fieldXml));
                if (am.hasMatch()) memos[activeMemoIdx].author = xmlUnescape(am.captured(1));
                static const QRegularExpression numRe(
                    QStringLiteral(R"(name="Number">([0-9]+)</)"));
                const auto nm = numRe.match(QString::fromUtf8(fieldXml));
                if (nm.hasMatch()) {
                    const int mv = nm.captured(1).toInt();
                    if (mv > maxMemoNum) maxMemoNum = mv;
                }
                activeMemoIdx = -1;
            }
            --memoDepth;
        } else if (!isClose && localName == "fieldEnd") {
            const QByteArray beginRef = extractXmlAttr(rawTag, "beginIDRef");
            const QByteArray fidRef = extractXmlAttr(rawTag, "fieldid");
            if (!fidRef.isEmpty()) {
                bool ok = false;
                const quint32 fv = fidRef.toUInt(&ok);
                if (ok && fv > maxFieldId) maxFieldId = fv;
            }
            int ctrlStart = lt;
            const int prevCtrl = xml.lastIndexOf("<" + nsPrefix + "ctrl", lt);
            if (prevCtrl >= 0 && lt - prevCtrl < 120) {
                const int prevGt = xml.indexOf('>', prevCtrl);
                if (prevGt >= 0 && prevGt + 1 == lt) ctrlStart = prevCtrl;
            }
            int endAfterTag = pos;
            if (!selfClose) {
                const QByteArray closeEnd = "</" + nsPrefix + "fieldEnd>";
                const int cIdx = xml.indexOf(closeEnd, pos);
                if (cIdx >= 0) endAfterTag = cIdx + closeEnd.size();
            }
            int ctrlEnd = endAfterTag;
            const QByteArray ctrlClose = "</" + nsPrefix + "ctrl>";
            if (xml.mid(endAfterTag, ctrlClose.size()) == ctrlClose) ctrlEnd = endAfterTag + ctrlClose.size();
            for (int mi = static_cast<int>(memos.size()) - 1; mi >= 0; --mi) {
                auto& m = memos[mi];
                if (m.section != sectionName || m.fieldEndCtrlEnd > m.fieldEndCtrlStart) continue;
                const bool matchBegin = !beginRef.isEmpty() && !m.fieldBeginId.isEmpty() && m.fieldBeginId == beginRef;
                const bool matchField = !fidRef.isEmpty() && !m.fieldIdAttr.isEmpty() && m.fieldIdAttr == fidRef;
                if (matchBegin || matchField) {
                    m.fieldEndCtrlStart = ctrlStart;
                    m.fieldEndCtrlEnd = ctrlEnd;
                    break;
                }
            }
        } else if (!isClose && localName == "subList" && activeMemoIdx >= 0 && !selfClose) {
            if (subListDepth == 0) {
                memos[activeMemoIdx].subListStartByte = lt;
                memos[activeMemoIdx].subListInnerStart = pos;
            }
            ++subListDepth;
        } else if (isClose && localName == "subList" && activeMemoIdx >= 0 && subListDepth > 0) {
            --subListDepth;
            if (subListDepth == 0) {
                memos[activeMemoIdx].subListInnerEnd = lt;
                memos[activeMemoIdx].subListEndByte = pos;
            }
        } else if (!isClose && localName == "t" && !selfClose) {
            inTextTag = true;
            textSegmentStart = pos;
            emittedInTextTag = false;
            curNsPrefix = nsPrefix;
        } else if (isClose && localName == "t" && inTextTag) {
            inTextTag = false;
            flushTextSegment(lt, !emittedInTextTag);
        } else if (isClose && localName == "run" && memoDepth == 0 && !openRunIndices.empty()) {
            for (const int ri : openRunIndices) {
                runs[ri].runCloseByte = lt;
            }
            openRunIndices.clear();
        }
    }
}

QStringList listHwpxSections(fz_archive* arch) {
    static const QRegularExpression secRe(QStringLiteral(R"(^Contents/section([0-9]+)\.xml$)"));
    QVector<QPair<int, QString>> found;
    const int n = mupdf::ll_fz_count_archive_entries(arch);
    for (int i = 0; i < n; ++i) {
        const char* ename = mupdf::ll_fz_list_archive_entry(arch, i);
        if (!ename) continue;
        const QString name = QString::fromUtf8(ename);
        const auto m = secRe.match(name);
        if (m.hasMatch()) found.append({m.captured(1).toInt(), name});
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    QStringList out;
    for (const auto& p : found) out.append(p.second);
    return out;
}

QByteArray readArchiveEntryBytes(fz_archive* arch, const QString& name) {
    const std::string u = toUtf8(name);
    BufGuard buf(mupdf::ll_fz_read_archive_entry(arch, u.c_str()));
    unsigned char* raw = nullptr;
    const size_t len = mupdf::ll_fz_buffer_storage(buf.get(), &raw);
    return QByteArray(reinterpret_cast<const char*>(raw), static_cast<int>(len));
}

QByteArray buildHwpxSubListParagraphs(const QByteArray& nsPrefix, const QString& text,
                                      const QByteArray& paraOpenTag = QByteArray(),
                                      const QByteArray& runOpenTag = QByteArray()) {
    const QString ns = QString::fromLatin1(nsPrefix);
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    const QByteArray pOpen = !paraOpenTag.isEmpty() ? paraOpenTag : ("<" + nsPrefix + "p>");
    const QByteArray rOpen = !runOpenTag.isEmpty() ? runOpenTag : ("<" + nsPrefix + "run>");
    QByteArray out;
    for (const QString& line : lines) {
        out += pOpen + rOpen + "<" + ns.toLatin1() + "t>" + xmlEscapeBytes(line) +
               "</" + ns.toLatin1() + "t></" + ns.toLatin1() + "run></" + ns.toLatin1() + "p>";
    }
    return out;
}

QByteArray buildNewHwpxMemoXml(const QByteArray& nsPrefix, int number, quint32 fieldId,
                               const QString& author, const QString& text) {
    const QString ns = QString::fromLatin1(nsPrefix);
    const QString nsAttr = ns.isEmpty() ? QString() : (QLatin1Char(':') + ns.left(ns.size() - 1));
    const QString created = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ"));
    const QString escapedAuthor = QString::fromUtf8(xmlEscapeBytes(author));
    const QString paragraphs = QString::fromUtf8(buildHwpxSubListParagraphs(nsPrefix, text));
    const QString cmd = QStringLiteral("MEMO/65535/%1/0/0/%2/\\;;").arg(number).arg(escapedAuthor);
    return QStringLiteral(
        "<%1ctrl xmlns%2=\"http://www.hancom.co.kr/hwpml/2011/paragraph\">"
        "<%1fieldBegin id=\"%3\" type=\"MEMO\" name=\"\" editable=\"1\" dirty=\"0\" zorder=\"-1\" fieldid=\"%3\" metaTag=\"\">"
        "<%1parameters cnt=\"7\" name=\"\">"
        "<%1integerParam name=\"Prop\">0</%1integerParam>"
        "<%1stringParam name=\"Command\">%4</%1stringParam>"
        "<%1stringParam name=\"ID\">memo%5</%1stringParam>"
        "<%1integerParam name=\"Number\">%5</%1integerParam>"
        "<%1stringParam name=\"Author\">%6</%1stringParam>"
        "<%1integerParam name=\"MemoShapeIDRef\">65535</%1integerParam>"
        "<%1stringParam name=\"CreateDateTime\">%7</%1stringParam>"
        "</%1parameters>"
        "<%1subList id=\"\" textDirection=\"HORIZONTAL\" lineWrap=\"BREAK\" vertAlign=\"TOP\" "
        "linkListIDRef=\"0\" linkListNextIDRef=\"0\" textWidth=\"0\" textHeight=\"0\" hasTextRef=\"0\" hasNumRef=\"0\">"
        "%8"
        "</%1subList></%1fieldBegin></%1ctrl>"
        "<%1ctrl xmlns%2=\"http://www.hancom.co.kr/hwpml/2011/paragraph\">"
        "<%1fieldEnd beginIDRef=\"%3\" fieldid=\"%3\"/></%1ctrl>")
        .arg(ns, nsAttr, QString::number(fieldId), cmd, QString::number(number), escapedAuthor, created, paragraphs)
        .toUtf8();
}

static void setAnnotNameFromOp(pdf_annot* annot, const QJsonObject& op) {
    QString nmStr = op.value(QStringLiteral("nm")).toString().trimmed();
    if (nmStr.isEmpty()) {
        nmStr = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    const std::string nm = toUtf8(nmStr);
    mupdf::ll_pdf_set_annot_name(annot, nm.c_str());
}

void applyOperation(pdf_document* doc, const QJsonObject& op) {
    const QString action = op.value(QStringLiteral("action")).toString();
    if (action == QLatin1String("batch")) {
        for (const auto& sub : op.value(QStringLiteral("operations")).toArray()) {
            applyOperation(doc, sub.toObject());
        }
        return;
    }
    const int pageCount = mupdf::ll_pdf_count_pages(doc);

    if (action == QLatin1String("rename_bookmark")) {
        auto toc = loadToc(doc);
        const int idx = op.value(QStringLiteral("index")).toInt(-1);
        const QString title = op.value(QStringLiteral("title")).toString().trimmed();
        if (idx < 0 || idx >= static_cast<int>(toc.size())) fail(trKo("올바르지 않은 책갈피입니다."));
        if (title.isEmpty()) fail(trKo("책갈피 제목을 입력하세요."));
        toc[idx].title = title;
        saveToc(doc, toc);
        return;
    }
    if (action == QLatin1String("delete_bookmark")) {
        auto toc = loadToc(doc);
        const int idx = op.value(QStringLiteral("index")).toInt(-1);
        if (idx < 0 || idx >= static_cast<int>(toc.size())) fail(trKo("올바르지 않은 책갈피입니다."));
        const int lvl = toc[idx].level;
        int end = idx + 1;
        while (end < static_cast<int>(toc.size()) && toc[end].level > lvl) ++end;
        toc.erase(toc.begin() + idx, toc.begin() + end);
        saveToc(doc, toc);
        return;
    }
    if (action == QLatin1String("reorder_bookmarks")) {
        const auto existing = loadToc(doc);
        const QJsonArray raw = op.value(QStringLiteral("order")).toArray();
        std::vector<std::pair<int, int>> pairs;
        pairs.reserve(raw.size());
        if (!raw.isEmpty() && raw[0].isArray()) {
            for (const auto& item : raw) {
                const auto a = item.toArray();
                pairs.emplace_back(a[0].toInt(), a[1].toInt());
            }
        } else {
            for (const auto& item : raw) {
                const int oldIdx = item.toInt(-1);
                if (oldIdx < 0 || oldIdx >= static_cast<int>(existing.size())) {
                    fail(trKo("올바르지 않은 책갈피 순서입니다."));
                }
                pairs.emplace_back(existing[oldIdx].level, oldIdx);
            }
        }
        std::vector<int> indices;
        for (const auto& p : pairs) indices.push_back(p.second);
        std::sort(indices.begin(), indices.end());
        std::vector<int> expected(existing.size());
        std::iota(expected.begin(), expected.end(), 0);
        if (indices != expected) fail(trKo("올바르지 않은 책갈피 순서입니다."));
        std::vector<TocEntry> next;
        int prevLvl = 0;
        for (const auto& p : pairs) {
            if (p.first < 1 || p.first > prevLvl + 1) fail(trKo("올바르지 않은 책갈피 계층입니다."));
            TocEntry e = existing[p.second];
            e.level = p.first;
            next.push_back(std::move(e));
            prevLvl = p.first;
        }
        saveToc(doc, next);
        return;
    }
    if (action == QLatin1String("replace_bookmarks")) {
        const QJsonArray raw = op.value(QStringLiteral("entries")).toArray();
        std::vector<TocEntry> next;
        int prevLvl = 0;
        for (const auto& item : raw) {
            const auto a = item.toArray();
            if (a.size() < 3) fail(trKo("올바르지 않은 책갈피 목록입니다."));
            const int lvl = a[0].toInt();
            const QString title = a[1].toString().trimmed();
            const int pno = a[2].toInt();
            if (title.isEmpty() || pno < 1 || pno > pageCount || lvl < 1 || lvl > prevLvl + 1) {
                fail(trKo("올바르지 않은 책갈피 목록입니다."));
            }
            next.push_back({lvl, title, pno});
            prevLvl = lvl;
        }
        if (next.empty()) fail(trKo("책갈피 목록이 비어 있습니다."));
        saveToc(doc, next);
        return;
    }
    if (action == QLatin1String("reorder_pages")) {
        std::vector<int> order;
        for (const auto& v : op.value(QStringLiteral("order")).toArray()) order.push_back(v.toInt());
        reorderPages(doc, order);
        return;
    }
    if (action == QLatin1String("delete_pages")) {
        deletePages(doc, parsePageArray(op.value(QStringLiteral("pages")), pageCount));
        return;
    }
    if (action == QLatin1String("rotate_pages")) {
        const int deg = op.value(QStringLiteral("degrees")).toInt();
        for (const int p : parsePageArray(op.value(QStringLiteral("pages")), pageCount)) {
            rotatePage(doc, p, deg);
        }
        return;
    }
    if (action == QLatin1String("insert_blank")) {
        const int at = qBound(0, op.value(QStringLiteral("at")).toInt(pageCount), pageCount);
        const float w = static_cast<float>(op.value(QStringLiteral("width")).toDouble(595.0));
        const float h = static_cast<float>(op.value(QStringLiteral("height")).toDouble(842.0));
        ObjGuard res(mupdf::ll_pdf_new_dict(doc, 1));
        BufGuard empty(mupdf::ll_fz_new_buffer(0));
        ObjGuard pageObj(mupdf::ll_pdf_add_page(doc, {0.0f, 0.0f, w, h}, 0, res.get(), empty.get()));
        mupdf::ll_pdf_insert_page(doc, at, pageObj.get());
        return;
    }
    if (action == QLatin1String("insert_pdf")) {
        const int at = qBound(0, op.value(QStringLiteral("at")).toInt(pageCount), pageCount);
        const QString filePath = op.value(QStringLiteral("file")).toString();
        const std::string utf8 = toUtf8(filePath);
        DocGuard other(mupdf::ll_pdf_open_document(utf8.c_str()));
        const QString otherPw = op.value(QStringLiteral("password")).toString();
        bool unlocked = !mupdf::ll_pdf_needs_password(other.get());
        if (!unlocked && !otherPw.isEmpty()) {
            const std::string utf8Pw = toUtf8(otherPw);
            unlocked = (mupdf::ll_pdf_authenticate_password(other.get(), utf8Pw.c_str()) != 0);
        }
        if (!unlocked) fail(trKo("암호화된 문서는 삽입할 수 없습니다."));
        const int otherCount = mupdf::ll_pdf_count_pages(other.get());
        GraftMapGuard gmap(mupdf::ll_pdf_new_graft_map(doc));
        for (int i = 0; i < otherCount; ++i) {
            mupdf::ll_pdf_graft_mapped_page(gmap.get(), at + i, other.get(), i);
        }
        return;
    }
    if (action == QLatin1String("duplicate_pages")) {
        std::vector<int> dup = parsePageArray(op.value(QStringLiteral("pages")), pageCount);
        std::sort(dup.begin(), dup.end());
        dup.erase(std::unique(dup.begin(), dup.end()), dup.end());
        std::vector<int> order;
        order.reserve(static_cast<size_t>(pageCount) + dup.size());
        for (int i = 0; i < pageCount; ++i) {
            order.push_back(i);
            if (std::binary_search(dup.begin(), dup.end(), i)) {
                order.push_back(i);
            }
        }
        mupdf::ll_pdf_rearrange_pages(doc, static_cast<int>(order.size()), order.data(), PDF_CLEAN_STRUCTURE_KEEP);
        return;
    }
    if (action == QLatin1String("crop_pages")) {
        const auto pages = parsePageArray(op.value(QStringLiteral("pages")), pageCount);
        const auto fr = op.value(QStringLiteral("fractions")).toArray();
        if (fr.size() < 4) fail(trKo("올바르지 않은 자르기 영역입니다."));
        cropPages(doc, pages, fr[0].toDouble(), fr[1].toDouble(), fr[2].toDouble(), fr[3].toDouble());
        return;
    }
    if (action == QLatin1String("canvas_size")) {
        const double w = op.value(QStringLiteral("width")).toDouble();
        const double h = op.value(QStringLiteral("height")).toDouble();
        if (w < 1.0 || h < 1.0) fail(trKo("올바르지 않은 캔버스 크기입니다."));
        if (w > 20000.0 || h > 20000.0) fail(trKo("캔버스 크기가 너무 큽니다."));
        for (const int p : parsePageArray(op.value(QStringLiteral("pages")), pageCount)) {
            pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, p);
            fz_rect unrot{};
            int rot = 0;
            getUnrotatedPageBoxAndRotation(pageObj, unrot, rot);
            const double pdfW = (rot == 90 || rot == 270) ? h : w;
            const double pdfH = (rot == 90 || rot == 270) ? w : h;
            const fz_rect r{
                unrot.x0,
                unrot.y0,
                unrot.x0 + static_cast<float>(pdfW),
                unrot.y0 + static_cast<float>(pdfH),
            };
            setPageBox(pageObj, "MediaBox", r);
            setPageBox(pageObj, "CropBox", r);
            setPageBox(pageObj, "TrimBox", r);
            setPageBox(pageObj, "BleedBox", r);
        }
        return;
    }
    if (action == QLatin1String("bleed")) {
        const double l = op.value(QStringLiteral("left")).toDouble();
        const double t = op.value(QStringLiteral("top")).toDouble();
        const double r = op.value(QStringLiteral("right")).toDouble();
        const double b = op.value(QStringLiteral("bottom")).toDouble();
        for (const int p : parsePageArray(op.value(QStringLiteral("pages")), pageCount)) {
            setPageBleed(doc, p, l, t, r, b);
        }
        return;
    }
    if (action == QLatin1String("binding_guides")) {
        addBindingGuides(doc, op);
        return;
    }
    if (action == QLatin1String("watermark_pages")) {
        addWatermark(doc,
                     parsePageArray(op.value(QStringLiteral("pages")), pageCount),
                     op.value(QStringLiteral("text")).toString(),
                     op.value(QStringLiteral("fontsize")).toDouble(42.0),
                     op.value(QStringLiteral("opacity")).toDouble(0.2),
                     op.value(QStringLiteral("angle")).toDouble(-35.0));
        return;
    }
    if (action == QLatin1String("set_form_field")) {
        applyFormField(doc, op);
        return;
    }
    if (action == QLatin1String("fill_form")) {
        for (const auto& fv : op.value(QStringLiteral("fields")).toArray()) {
            applyFormField(doc, fv.toObject());
        }
        return;
    }
    if (action == QLatin1String("stamp_image")) {
        stampImageOverlay(doc, op);
        return;
    }
    if (action == QLatin1String("add_rect")) {
        applyAddRectObject(doc, op);
        return;
    }
    if (action == QLatin1String("add_image_object")) {
        applyAddImageObject(doc, op);
        return;
    }
    if (action == QLatin1String("move_object")) {
        applyMoveObject(doc, op);
        return;
    }
    if (action == QLatin1String("delete_object")) {
        applyDeleteObject(doc, op);
        return;
    }
    if (action == QLatin1String("replace_image_object")) {
        applyReplaceImageObject(doc, op);
        return;
    }
    if (action == QLatin1String("redact_rect")) {
        applyRedactRect(doc, op);
        return;
    }

    // Per-page actions
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);

    if (action == QLatin1String("rotate")) {
        rotatePage(doc, pageIdx, op.value(QStringLiteral("degrees")).toInt());
    } else if (action == QLatin1String("move")) {
        const int target = op.value(QStringLiteral("target")).toInt(-1);
        if (target < 0 || target >= pageCount) fail(trKo("이동할 페이지 범위를 확인하세요."));
        std::vector<int> order(static_cast<size_t>(pageCount));
        std::iota(order.begin(), order.end(), 0);
        const int moved = order[pageIdx];
        order.erase(order.begin() + pageIdx);
        order.insert(order.begin() + target, moved);
        reorderPages(doc, order);
    } else if (action == QLatin1String("delete")) {
        deletePages(doc, {pageIdx});
    } else if (action == QLatin1String("insert")) {
        const QString filePath = op.value(QStringLiteral("file")).toString();
        const std::string utf8 = toUtf8(filePath);
        DocGuard other(mupdf::ll_pdf_open_document(utf8.c_str()));
        const QString otherPw = op.value(QStringLiteral("password")).toString();
        bool unlocked = !mupdf::ll_pdf_needs_password(other.get());
        if (!unlocked && !otherPw.isEmpty()) {
            const std::string utf8Pw = toUtf8(otherPw);
            unlocked = (mupdf::ll_pdf_authenticate_password(other.get(), utf8Pw.c_str()) != 0);
        }
        if (!unlocked) fail(trKo("암호화된 문서는 삽입할 수 없습니다."));
        const int otherCount = mupdf::ll_pdf_count_pages(other.get());
        GraftMapGuard gmap(mupdf::ll_pdf_new_graft_map(doc));
        for (int i = 0; i < otherCount; ++i) {
            mupdf::ll_pdf_graft_mapped_page(gmap.get(), pageIdx + 1 + i, other.get(), i);
        }
    } else if (action == QLatin1String("ocr")) {
        insertOcrText(doc, pageIdx, op.value(QStringLiteral("items")).toArray());
    } else if (action == QLatin1String("highlight")) {
        auto applyAnnotStyleFromOp = [](pdf_annot* target, const QJsonObject& o,
                                        const float defaultRgb[3], bool applyBorderWidth) {
            float col[3] = {defaultRgb[0], defaultRgb[1], defaultRgb[2]};
            if (o.contains(QStringLiteral("color")) && o.value(QStringLiteral("color")).isArray()) {
                const auto ca = o.value(QStringLiteral("color")).toArray();
                if (ca.size() >= 3) {
                    col[0] = static_cast<float>(std::clamp(ca[0].toDouble(), 0.0, 1.0));
                    col[1] = static_cast<float>(std::clamp(ca[1].toDouble(), 0.0, 1.0));
                    col[2] = static_cast<float>(std::clamp(ca[2].toDouble(), 0.0, 1.0));
                }
            }
            mupdf::ll_pdf_set_annot_color(target, 3, col);
            if (applyBorderWidth) {
                const float w = static_cast<float>(std::clamp(o.value(QStringLiteral("width")).toDouble(2.0), 0.5, 24.0));
                mupdf::ll_pdf_set_annot_border_width(target, w);
            }
            if (o.contains(QStringLiteral("opacity"))) {
                const float opVal = static_cast<float>(std::clamp(o.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0));
                mupdf::ll_pdf_set_annot_opacity(target, opVal);
            }
        };
        const QJsonArray rects = op.value(QStringLiteral("rects")).toArray();
        if (rects.isEmpty()) fail(trKo("하이라이트 영역을 지정하세요."));
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        // pdf_set_annot_quad_points expects doc (display) coordinates directly.
        std::vector<fz_quad> quads;
        quads.reserve(rects.size());
        for (const auto& rv : rects) {
            const auto a = rv.toArray();
            if (a.size() < 4) continue;
            const float x0 = static_cast<float>(a[0].toDouble());
            const float y0 = static_cast<float>(a[1].toDouble());
            const float x1 = static_cast<float>(a[2].toDouble());
            const float y1 = static_cast<float>(a[3].toDouble());
            fz_quad q{};
            q.ul = {x0, y0};
            q.ur = {x1, y0};
            q.ll = {x0, y1};
            q.lr = {x1, y1};
            quads.push_back(q);
        }
        if (quads.empty()) fail(trKo("하이라이트 영역을 지정하세요."));
        pdf_annot* annot = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_HIGHLIGHT);
        setAnnotNameFromOp(annot, op);
        mupdf::ll_pdf_set_annot_quad_points(annot, static_cast<int>(quads.size()), quads.data());
        const float yellow[3] = {0.98f, 0.80f, 0.08f};
        applyAnnotStyleFromOp(annot, op, yellow, false);
        const QString contents = op.value(QStringLiteral("contents")).toString();
        if (!contents.isEmpty()) {
            const std::string utf8 = toUtf8(contents);
            mupdf::ll_pdf_set_annot_contents(annot, utf8.c_str());
        }
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("underline") || action == QLatin1String("strikeout")) {
        const bool isUnderline = (action == QLatin1String("underline"));
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        std::vector<fz_quad> quads;
        for (const auto& rv : op.value(QStringLiteral("rects")).toArray()) {
            const auto a = rv.toArray();
            if (a.size() >= 4) {
                const float x0 = static_cast<float>(a[0].toDouble());
                const float y0 = static_cast<float>(a[1].toDouble());
                const float x1 = static_cast<float>(a[2].toDouble());
                const float y1 = static_cast<float>(a[3].toDouble());
                quads.push_back({{x0, y0}, {x1, y0}, {x0, y1}, {x1, y1}});
            }
        }
        if (quads.empty()) fail(trKo("표시할 텍스트 영역을 먼저 선택하세요."));
        pdf_annot* annot = mupdf::ll_pdf_create_annot(
            page.get(), isUnderline ? PDF_ANNOT_UNDERLINE : PDF_ANNOT_STRIKE_OUT);
        setAnnotNameFromOp(annot, op);
        mupdf::ll_pdf_set_annot_quad_points(annot, static_cast<int>(quads.size()), quads.data());
        float col[3] = {
            isUnderline ? 0.09f : 0.86f,
            isUnderline ? 0.64f : 0.15f,
            isUnderline ? 0.29f : 0.15f,
        };
        if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
            const auto ca = op.value(QStringLiteral("color")).toArray();
            if (ca.size() >= 3) {
                col[0] = static_cast<float>(std::clamp(ca[0].toDouble(), 0.0, 1.0));
                col[1] = static_cast<float>(std::clamp(ca[1].toDouble(), 0.0, 1.0));
                col[2] = static_cast<float>(std::clamp(ca[2].toDouble(), 0.0, 1.0));
            }
        }
        mupdf::ll_pdf_set_annot_color(annot, 3, col);
        if (op.contains(QStringLiteral("opacity"))) {
            mupdf::ll_pdf_set_annot_opacity(
                annot, static_cast<float>(std::clamp(op.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0)));
        }
        const QString contents = op.value(QStringLiteral("contents")).toString();
        if (!contents.isEmpty()) {
            const std::string utf8 = toUtf8(contents);
            mupdf::ll_pdf_set_annot_contents(annot, utf8.c_str());
        }
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("annot_rect")) {
        const auto ra = op.value(QStringLiteral("rect")).toArray();
        if (ra.size() < 4) fail(trKo("올바르지 않은 사각형 좌표입니다."));
        const float x0 = static_cast<float>(std::min(ra[0].toDouble(), ra[2].toDouble()));
        const float y0 = static_cast<float>(std::min(ra[1].toDouble(), ra[3].toDouble()));
        const float x1 = static_cast<float>(std::max(ra[0].toDouble(), ra[2].toDouble()));
        const float y1 = static_cast<float>(std::max(ra[1].toDouble(), ra[3].toDouble()));
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        pdf_annot* annot = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_SQUARE);
        setAnnotNameFromOp(annot, op);
        mupdf::ll_pdf_set_annot_rect(annot, {x0, y0, x1, y1});
        float col[3] = {0.15f, 0.39f, 0.92f};
        if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
            const auto ca = op.value(QStringLiteral("color")).toArray();
            if (ca.size() >= 3) {
                col[0] = static_cast<float>(std::clamp(ca[0].toDouble(), 0.0, 1.0));
                col[1] = static_cast<float>(std::clamp(ca[1].toDouble(), 0.0, 1.0));
                col[2] = static_cast<float>(std::clamp(ca[2].toDouble(), 0.0, 1.0));
            }
        }
        mupdf::ll_pdf_set_annot_color(annot, 3, col);
        mupdf::ll_pdf_set_annot_border_width(
            annot, static_cast<float>(std::clamp(op.value(QStringLiteral("width")).toDouble(2.0), 0.5, 24.0)));
        if (op.contains(QStringLiteral("opacity"))) {
            mupdf::ll_pdf_set_annot_opacity(
                annot, static_cast<float>(std::clamp(op.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0)));
        }
        const QString contents = op.value(QStringLiteral("contents")).toString();
        if (!contents.isEmpty()) {
            const std::string cUtf8 = toUtf8(contents);
            mupdf::ll_pdf_set_annot_contents(annot, cUtf8.c_str());
        }
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("annot_arrow")) {
        const float x0 = static_cast<float>(op.value(QStringLiteral("x0")).toDouble());
        const float y0 = static_cast<float>(op.value(QStringLiteral("y0")).toDouble());
        const float x1 = static_cast<float>(op.value(QStringLiteral("x1")).toDouble());
        const float y1 = static_cast<float>(op.value(QStringLiteral("y1")).toDouble());
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        pdf_annot* annot = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_LINE);
        setAnnotNameFromOp(annot, op);
        mupdf::ll_pdf_set_annot_line(annot, {x0, y0}, {x1, y1});
        mupdf::ll_pdf_set_annot_line_ending_styles(annot, PDF_ANNOT_LE_NONE, PDF_ANNOT_LE_OPEN_ARROW);
        float col[3] = {0.86f, 0.15f, 0.15f};
        if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
            const auto ca = op.value(QStringLiteral("color")).toArray();
            if (ca.size() >= 3) {
                col[0] = static_cast<float>(std::clamp(ca[0].toDouble(), 0.0, 1.0));
                col[1] = static_cast<float>(std::clamp(ca[1].toDouble(), 0.0, 1.0));
                col[2] = static_cast<float>(std::clamp(ca[2].toDouble(), 0.0, 1.0));
            }
        }
        mupdf::ll_pdf_set_annot_color(annot, 3, col);
        mupdf::ll_pdf_set_annot_border_width(
            annot, static_cast<float>(std::clamp(op.value(QStringLiteral("width")).toDouble(2.0), 0.5, 24.0)));
        if (op.contains(QStringLiteral("opacity"))) {
            mupdf::ll_pdf_set_annot_opacity(
                annot, static_cast<float>(std::clamp(op.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0)));
        }
        const QString contents = op.value(QStringLiteral("contents")).toString();
        if (!contents.isEmpty()) {
            const std::string cUtf8 = toUtf8(contents);
            mupdf::ll_pdf_set_annot_contents(annot, cUtf8.c_str());
        }
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("annot_ink")) {
        const QJsonArray strokes = op.value(QStringLiteral("strokes")).toArray();
        if (strokes.isEmpty()) fail(trKo("잉크 필기 경로가 비어 있습니다."));
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        pdf_annot* annot = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_INK);
        setAnnotNameFromOp(annot, op);
        int totalPts = 0;
        for (const auto& sv : strokes) {
            const QJsonArray pts = sv.toArray();
            if (pts.size() < 2) continue;
            mupdf::ll_pdf_add_annot_ink_list_stroke(annot);
            for (const auto& pv : pts) {
                const QJsonArray p = pv.toArray();
                if (p.size() < 2) continue;
                mupdf::ll_pdf_add_annot_ink_list_stroke_vertex(
                    annot, {static_cast<float>(p[0].toDouble()), static_cast<float>(p[1].toDouble())});
                ++totalPts;
            }
        }
        if (totalPts < 2) {
            mupdf::ll_pdf_delete_annot(page.get(), annot);
            fail(trKo("잉크 필기 경로가 비어 있습니다."));
        }
        float col[3] = {0.86f, 0.15f, 0.15f};
        if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
            const auto ca = op.value(QStringLiteral("color")).toArray();
            if (ca.size() >= 3) {
                col[0] = static_cast<float>(std::clamp(ca[0].toDouble(), 0.0, 1.0));
                col[1] = static_cast<float>(std::clamp(ca[1].toDouble(), 0.0, 1.0));
                col[2] = static_cast<float>(std::clamp(ca[2].toDouble(), 0.0, 1.0));
            }
        }
        mupdf::ll_pdf_set_annot_color(annot, 3, col);
        mupdf::ll_pdf_set_annot_border_width(
            annot, static_cast<float>(std::clamp(op.value(QStringLiteral("width")).toDouble(2.0), 0.5, 24.0)));
        if (op.contains(QStringLiteral("opacity"))) {
            mupdf::ll_pdf_set_annot_opacity(
                annot, static_cast<float>(std::clamp(op.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0)));
        }
        const QString contents = op.value(QStringLiteral("contents")).toString();
        if (!contents.isEmpty()) {
            const std::string cUtf8 = toUtf8(contents);
            mupdf::ll_pdf_set_annot_contents(annot, cUtf8.c_str());
        }
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("note")) {
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        // pdf_set_annot_rect expects doc (display) coordinates directly.
        const float x = static_cast<float>(op.value(QStringLiteral("x")).toDouble());
        const float y = static_cast<float>(op.value(QStringLiteral("y")).toDouble());
        pdf_annot* annot = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_TEXT);
        setAnnotNameFromOp(annot, op);
        mupdf::ll_pdf_set_annot_rect(annot, {x, y, x + 24.0f, y + 24.0f});
        if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
            const auto ca = op.value(QStringLiteral("color")).toArray();
            if (ca.size() >= 3) {
                const float col[3] = {
                    static_cast<float>(std::clamp(ca[0].toDouble(), 0.0, 1.0)),
                    static_cast<float>(std::clamp(ca[1].toDouble(), 0.0, 1.0)),
                    static_cast<float>(std::clamp(ca[2].toDouble(), 0.0, 1.0)),
                };
                mupdf::ll_pdf_set_annot_color(annot, 3, col);
            }
        }
        if (op.contains(QStringLiteral("opacity"))) {
            mupdf::ll_pdf_set_annot_opacity(
                annot, static_cast<float>(std::clamp(op.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0)));
        }
        const std::string textUtf8 = toUtf8(op.value(QStringLiteral("text")).toString());
        mupdf::ll_pdf_set_annot_contents(annot, textUtf8.c_str());
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("edit_note") || action == QLatin1String("delete_annot") ||
               action == QLatin1String("update_annot_style")) {
        auto annotTypeStr = [](enum pdf_annot_type t) -> QString {
            switch (t) {
            case PDF_ANNOT_HIGHLIGHT: return QStringLiteral("highlight");
            case PDF_ANNOT_TEXT: return QStringLiteral("note");
            case PDF_ANNOT_UNDERLINE: return QStringLiteral("underline");
            case PDF_ANNOT_STRIKE_OUT: return QStringLiteral("strikeout");
            case PDF_ANNOT_SQUIGGLY: return QStringLiteral("squiggly");
            case PDF_ANNOT_FREE_TEXT: return QStringLiteral("freetext");
            case PDF_ANNOT_SQUARE: return QStringLiteral("square");
            case PDF_ANNOT_CIRCLE: return QStringLiteral("circle");
            case PDF_ANNOT_LINE: return QStringLiteral("line");
            case PDF_ANNOT_INK: return QStringLiteral("ink");
            default: return {};
            }
        };
        auto readAnnotNm = [](pdf_annot* a) -> QString {
            pdf_obj* obj = mupdf::ll_pdf_annot_obj(a);
            if (!obj) return {};
            pdf_obj* nmObj = mupdf::ll_pdf_dict_gets(obj, "NM");
            if (!nmObj) return {};
            const char* raw = mupdf::ll_pdf_to_text_string(nmObj);
            return raw ? QString::fromUtf8(raw) : QString();
        };
        auto findMatchingAnnot = [&](pdf_page* p) -> pdf_annot* {
            const QString targetNm = op.value(QStringLiteral("nm")).toString();
            if (!targetNm.isEmpty()) {
                for (pdf_annot* a = mupdf::ll_pdf_first_annot(p); a; a = mupdf::ll_pdf_next_annot(a)) {
                    if (readAnnotNm(a) == targetNm) {
                        return a;
                    }
                }
            }
            const int targetXref = op.value(QStringLiteral("xref")).toInt(-1);
            if (targetXref > 0) {
                for (pdf_annot* a = mupdf::ll_pdf_first_annot(p); a; a = mupdf::ll_pdf_next_annot(a)) {
                    if (mupdf::ll_pdf_to_num(mupdf::ll_pdf_annot_obj(a)) == targetXref) {
                        const QString candNm = readAnnotNm(a);
                        if (targetNm.isEmpty() || candNm.isEmpty() || candNm == targetNm) {
                            return a;
                        }
                    }
                }
            }
            // Bbox proximity fallback only for legacy annotations without PDF /NM identity.
            if (!targetNm.isEmpty()) {
                return nullptr;
            }
            const QJsonArray ra = op.value(QStringLiteral("rect")).toArray();
            if (ra.size() == 4) {
                const float tx0 = static_cast<float>(std::min(ra[0].toDouble(), ra[2].toDouble()));
                const float ty0 = static_cast<float>(std::min(ra[1].toDouble(), ra[3].toDouble()));
                const float tx1 = static_cast<float>(std::max(ra[0].toDouble(), ra[2].toDouble()));
                const float ty1 = static_cast<float>(std::max(ra[1].toDouble(), ra[3].toDouble()));
                const float tcx = (tx0 + tx1) * 0.5f;
                const float tcy = (ty0 + ty1) * 0.5f;
                const QString wantType = op.value(QStringLiteral("annot_type")).toString();
                const fz_rect bounds = mupdf::ll_pdf_bound_page(p, FZ_CROP_BOX);
                pdf_annot* best = nullptr;
                float bestScore = 1e9f;
                for (pdf_annot* a = mupdf::ll_pdf_first_annot(p); a; a = mupdf::ll_pdf_next_annot(a)) {
                    if (!wantType.isEmpty() && annotTypeStr(mupdf::ll_pdf_annot_type(a)) != wantType) {
                        continue;
                    }
                    const fz_rect r = mupdf::ll_pdf_bound_annot(a);
                    const float rx0 = r.x0 - bounds.x0;
                    const float ry0 = r.y0 - bounds.y0;
                    const float rx1 = r.x1 - bounds.x0;
                    const float ry1 = r.y1 - bounds.y0;
                    const float maxEdge = std::max({std::fabs(rx0 - tx0), std::fabs(ry0 - ty0),
                                                    std::fabs(rx1 - tx1), std::fabs(ry1 - ty1)});
                    const float centerDist = std::hypot(((rx0 + rx1) * 0.5f) - tcx,
                                                        ((ry0 + ry1) * 0.5f) - tcy);
                    if (maxEdge <= 8.0f || centerDist <= 6.0f) {
                        const float score = maxEdge + centerDist * 0.1f;
                        if (score < bestScore) {
                            bestScore = score;
                            best = a;
                        }
                    }
                }
                return best;
            }
            return nullptr;
        };
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        pdf_annot* target = findMatchingAnnot(page.get());
        if (action == QLatin1String("edit_note")) {
            if (!target) {
                fail(trKo("수정할 주석을 찾을 수 없습니다."));
            }
            const std::string textUtf8 = toUtf8(op.value(QStringLiteral("text")).toString());
            mupdf::ll_pdf_set_annot_contents(target, textUtf8.c_str());
            mupdf::ll_pdf_update_annot(target);
        } else if (action == QLatin1String("update_annot_style")) {
            if (!target) {
                fail(trKo("수정할 주석을 찾을 수 없습니다."));
            }
            if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
                const auto ca = op.value(QStringLiteral("color")).toArray();
                if (ca.size() >= 3) {
                    const float col[3] = {
                        static_cast<float>(std::clamp(ca[0].toDouble(), 0.0, 1.0)),
                        static_cast<float>(std::clamp(ca[1].toDouble(), 0.0, 1.0)),
                        static_cast<float>(std::clamp(ca[2].toDouble(), 0.0, 1.0)),
                    };
                    mupdf::ll_pdf_set_annot_color(target, 3, col);
                }
            }
            if (op.contains(QStringLiteral("width"))) {
                const enum pdf_annot_type t = mupdf::ll_pdf_annot_type(target);
                if (t == PDF_ANNOT_SQUARE || t == PDF_ANNOT_CIRCLE ||
                    t == PDF_ANNOT_LINE || t == PDF_ANNOT_INK || t == PDF_ANNOT_FREE_TEXT) {
                    const float w = static_cast<float>(std::clamp(op.value(QStringLiteral("width")).toDouble(2.0), 0.5, 24.0));
                    mupdf::ll_pdf_set_annot_border_width(target, w);
                }
            }
            if (op.contains(QStringLiteral("opacity"))) {
                const float opVal = static_cast<float>(std::clamp(op.value(QStringLiteral("opacity")).toDouble(1.0), 0.05, 1.0));
                mupdf::ll_pdf_set_annot_opacity(target, opVal);
            }
            mupdf::ll_pdf_update_annot(target);
        } else {
            if (!target) {
                fail(trKo("삭제할 주석을 찾을 수 없습니다."));
            }
            mupdf::ll_pdf_delete_annot(page.get(), target);
        }
    } else if (action == QLatin1String("text")) {
        const float x = static_cast<float>(op.value(QStringLiteral("x")).toDouble());
        const float y = static_cast<float>(op.value(QStringLiteral("y")).toDouble());
        const QString text = op.value(QStringLiteral("text")).toString();
        const double size = op.value(QStringLiteral("size")).toDouble(11.0);
        const QString fontKey = op.value(QStringLiteral("font")).toString();
        const QString fontFile = op.value(QStringLiteral("fontfile")).toString();
        double fg[3] = {0.0, 0.0, 0.0};
        if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
            const auto ca = op.value(QStringLiteral("color")).toArray();
            if (ca.size() >= 3) { fg[0] = ca[0].toDouble(); fg[1] = ca[1].toDouble(); fg[2] = ca[2].toDouble(); }
        }
        if (op.contains(QStringLiteral("bg")) && op.value(QStringLiteral("bg")).isArray()) {
            const auto bgArr = op.value(QStringLiteral("bg")).toArray();
            if (bgArr.size() >= 3) {
                const bool useCjk = !isAsciiOnly(text);
                const double textW = measureTextWidth(text, size, useCjk);
                const fz_rect bgRect{
                    x - 1.0f,
                    static_cast<float>(y - size),
                    static_cast<float>(x + textW + 2.0),
                    static_cast<float>(y + size * 0.3),
                };
                drawFilledRectOverlay(doc, pageIdx, bgRect,
                                      bgArr[0].toDouble(1.0), bgArr[1].toDouble(1.0), bgArr[2].toDouble(1.0));
            }
        }
        drawTextOverlay(doc, pageIdx, {x, y}, text, size, fg[0], fg[1], fg[2], 1.0, false, fontKey, fontFile);
    } else if (action == QLatin1String("replace")) {
        const auto spans = extractSpans(doc, pageIdx);
        const int idx = op.value(QStringLiteral("index")).toInt(-1);
        if (idx < 0 || idx >= static_cast<int>(spans.size())) {
            fail(trKo("원본 텍스트 인덱스가 올바르지 않습니다."));
        }
        const auto& sp = spans[idx];
        if (sp.text != op.value(QStringLiteral("original")).toString()) {
            fail(trKo("원본 텍스트가 변경되었습니다."));
        }
        const QString newText = op.value(QStringLiteral("text")).toString();
        const bool explicitSize = op.contains(QStringLiteral("size"));
        double size = explicitSize ? op.value(QStringLiteral("size")).toDouble(sp.size) : sp.size;
        const bool explicitlyEnlarged = explicitSize && (size > sp.size + 0.05);
        const QString fontKey = op.value(QStringLiteral("font")).toString();
        const QString fontFile = op.value(QStringLiteral("fontfile")).toString();
        const bool cleanBg = op.value(QStringLiteral("clean_background")).toBool(false);
        double bg[3] = {1.0, 1.0, 1.0};
        double fg[3] = {sp.r, sp.g, sp.b};
        if (cleanBg) {
            sampleBgFg(doc, pageIdx, sp.bbox, bg, fg);
            if (op.contains(QStringLiteral("bg")) && op.value(QStringLiteral("bg")).isArray()) {
                const auto a = op.value(QStringLiteral("bg")).toArray();
                if (a.size() >= 3) { bg[0] = a[0].toDouble(); bg[1] = a[1].toDouble(); bg[2] = a[2].toDouble(); }
            }
            if (op.contains(QStringLiteral("fg")) && op.value(QStringLiteral("fg")).isArray()) {
                const auto a = op.value(QStringLiteral("fg")).toArray();
                if (a.size() >= 3) { fg[0] = a[0].toDouble(); fg[1] = a[1].toDouble(); fg[2] = a[2].toDouble(); }
            }
        }
        if (op.contains(QStringLiteral("color")) && op.value(QStringLiteral("color")).isArray()) {
            const auto ca = op.value(QStringLiteral("color")).toArray();
            if (ca.size() >= 3) { fg[0] = ca[0].toDouble(); fg[1] = ca[1].toDouble(); fg[2] = ca[2].toDouble(); }
        }
        {
            PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
            // pdf_set_annot_rect expects doc (display) coordinates directly.
            pdf_annot* r = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_REDACT);
            mupdf::ll_pdf_set_annot_rect(r, sp.bbox);
            mupdf::ll_pdf_update_annot(r);
            pdf_redact_options opts{};
            opts.black_boxes = 0;
            opts.image_method = PDF_REDACT_IMAGE_NONE;
            opts.line_art = PDF_REDACT_LINE_ART_NONE;
            opts.text = PDF_REDACT_TEXT_REMOVE;
            mupdf::ll_pdf_redact_page(doc, page.get(), &opts);
        }
        if (cleanBg) {
            const fz_rect cover{sp.bbox.x0 - 1.0f, sp.bbox.y0 - 1.0f, sp.bbox.x1 + 1.0f, sp.bbox.y1 + 1.0f};
            drawFilledRectOverlay(doc, pageIdx, cover, bg[0], bg[1], bg[2]);
        }
        if (!newText.isEmpty()) {
            const bool useCjk = !isAsciiOnly(newText);
            const double maxW = static_cast<double>(sp.bbox.x1 - sp.bbox.x0);
            const double boxH = static_cast<double>(sp.bbox.y1 - sp.bbox.y0);
            const double measured = measureTextWidth(newText, size, useCjk);
            const bool isVerticalOrNarrow = (boxH > maxW * 2.0) || (maxW < size * 0.8);
            if (!explicitlyEnlarged && !isVerticalOrNarrow && maxW > 0.0 && measured > maxW) {
                size = std::max(4.0, size * maxW / measured);
            }
            drawTextOverlay(doc, pageIdx, sp.origin, newText, size, fg[0], fg[1], fg[2], 1.0, false, fontKey, fontFile);
        }
    } else if (action == QLatin1String("bookmark")) {
        const QString title = op.value(QStringLiteral("text")).toString().trimmed();
        if (title.isEmpty()) fail(trKo("올바르지 않은 책갈피입니다."));
        auto toc = loadToc(doc);
        toc.push_back({1, title, pageIdx + 1});
        saveToc(doc, toc);
    } else if (action == QLatin1String("watermark")) {
        addWatermark(doc, {pageIdx}, op.value(QStringLiteral("text")).toString(), 42.0, 0.2, -35.0);
    } else if (action == QLatin1String("crop")) {
        const auto fr = op.value(QStringLiteral("fractions")).toArray();
        if (fr.size() < 4) fail(trKo("올바르지 않은 자르기 영역입니다."));
        cropPages(doc, {pageIdx}, fr[0].toDouble(), fr[1].toDouble(), fr[2].toDouble(), fr[3].toDouble());
    } else {
        fail(trKo("지원하지 않는 편집 작업입니다."));
    }
}

// --- Tool dispatch (matching native_editor_worker.py:_execute_tool) ---------

QJsonObject executeTool(const QString& tool, const QJsonObject& req) {
    if (tool == QLatin1String("compress")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString output = req.value(QStringLiteral("output")).toString();
        const QString preset = req.value(QStringLiteral("preset")).toString(QStringLiteral("balanced"));
        int dpiThreshold = 0;
        int dpiTarget = 0;
        const char* qualityStr = nullptr;
        if (preset == QLatin1String("lossless")) {
            // No image recompression.
        } else if (preset == QLatin1String("balanced")) {
            dpiThreshold = 180; dpiTarget = 150; qualityStr = "75";
        } else if (preset == QLatin1String("strong")) {
            dpiThreshold = 120; dpiTarget = 96; qualityStr = "55";
        } else {
            fail(trKo("지원하지 않는 PDF 압축 설정입니다: %1").arg(preset));
        }

        const qint64 beforeBytes = QFileInfo(source).size();
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (!authenticateIfProvided(doc.get(), req)) fail(describeEditRestriction(doc.get()));
        if (dpiThreshold > 0) {
            pdf_image_rewriter_options iopts{};
            iopts.color_lossless_image_subsample_method = FZ_SUBSAMPLE_AVERAGE;
            iopts.color_lossy_image_subsample_method = FZ_SUBSAMPLE_AVERAGE;
            iopts.color_lossless_image_subsample_threshold = dpiThreshold;
            iopts.color_lossless_image_subsample_to = dpiTarget;
            iopts.color_lossy_image_subsample_threshold = dpiThreshold;
            iopts.color_lossy_image_subsample_to = dpiTarget;
            iopts.color_lossless_image_recompress_method = FZ_RECOMPRESS_JPEG;
            iopts.color_lossy_image_recompress_method = FZ_RECOMPRESS_JPEG;
            iopts.color_lossless_image_recompress_quality = const_cast<char*>(qualityStr);
            iopts.color_lossy_image_recompress_quality = const_cast<char*>(qualityStr);
            iopts.gray_lossless_image_subsample_method = FZ_SUBSAMPLE_AVERAGE;
            iopts.gray_lossy_image_subsample_method = FZ_SUBSAMPLE_AVERAGE;
            iopts.gray_lossless_image_subsample_threshold = dpiThreshold;
            iopts.gray_lossless_image_subsample_to = dpiTarget;
            iopts.gray_lossy_image_subsample_threshold = dpiThreshold;
            iopts.gray_lossy_image_subsample_to = dpiTarget;
            iopts.gray_lossless_image_recompress_method = FZ_RECOMPRESS_JPEG;
            iopts.gray_lossy_image_recompress_method = FZ_RECOMPRESS_JPEG;
            iopts.gray_lossless_image_recompress_quality = const_cast<char*>(qualityStr);
            iopts.gray_lossy_image_recompress_quality = const_cast<char*>(qualityStr);
            iopts.recompress_when = FZ_RECOMPRESS_WHEN_SMALLER;
            mupdf::ll_pdf_rewrite_images(doc.get(), &iopts);
        }
        pdf_write_options wopts = defaultWriteOpts(4, true);
        wopts.do_use_objstms = 1;
        wopts.compression_effort = 75;
        // Save to temp sibling; close source first if overwriting same file.
        const QString tmp = makeTempSibling(output, QStringLiteral("tmp"));
        TempFileGuard guard(tmp);
        const std::string utf8Tmp = toUtf8(tmp);
        mupdf::ll_pdf_save_document(doc.get(), utf8Tmp.c_str(), &wopts);
        doc.reset();
        atomicReplaceFile(tmp, output);
        guard.keep = true;
        return QJsonObject{
            {QStringLiteral("output"), output},
            {QStringLiteral("before_bytes"), beforeBytes},
            {QStringLiteral("after_bytes"), QFileInfo(output).size()},
        };
    }

    if (tool == QLatin1String("merge")) {
        const QJsonArray files = req.value(QStringLiteral("files")).toArray();
        if (files.size() < 2) fail(trKo("병합할 PDF 파일을 2개 이상 선택하세요."));
        const QString output = req.value(QStringLiteral("output")).toString();
        DocGuard merged(mupdf::ll_pdf_create_document());
        for (const auto& fv : files) {
            const QString path = fv.toString();
            const std::string utf8 = toUtf8(path);
            DocGuard src(mupdf::ll_pdf_open_document(utf8.c_str()));
            if (!authenticateDocForPath(src.get(), req, path)) fail(describeEditRestriction(src.get()));
            GraftMapGuard gmap(mupdf::ll_pdf_new_graft_map(merged.get()));
            const int n = mupdf::ll_pdf_count_pages(src.get());
            for (int i = 0; i < n; ++i) {
                mupdf::ll_pdf_graft_mapped_page(gmap.get(), -1, src.get(), i);
            }
        }
        const int totalPages = mupdf::ll_pdf_count_pages(merged.get());
        savePdfAtomic(merged.get(), output, defaultWriteOpts(3, true));
        return QJsonObject{{QStringLiteral("output"), output}, {QStringLiteral("pages"), totalPages}};
    }

    if (tool == QLatin1String("split")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString outDir = req.value(QStringLiteral("output_dir")).toString();
        QDir().mkpath(outDir);
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (!authenticateIfProvided(doc.get(), req)) fail(describeEditRestriction(doc.get()));
        const auto groups = parsePageGroups(req.value(QStringLiteral("ranges")).toString(),
                                            mupdf::ll_pdf_count_pages(doc.get()));
        const QString stem = QFileInfo(source).completeBaseName();
        QJsonArray created;
        for (const auto& g : groups) {
            const QString outFile = QDir(outDir).filePath(
                QStringLiteral("%1_%2.pdf").arg(stem, pageGroupLabel(g)));
            extractPagesAtomic(doc.get(), g, outFile);
            created.append(outFile);
        }
        return QJsonObject{{QStringLiteral("files"), created}};
    }

    if (tool == QLatin1String("extract")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString output = req.value(QStringLiteral("output")).toString();
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (!authenticateIfProvided(doc.get(), req)) fail(describeEditRestriction(doc.get()));
        const auto pages = parsePageArray(req.value(QStringLiteral("pages")), mupdf::ll_pdf_count_pages(doc.get()));
        if (pages.empty()) fail(trKo("추출할 페이지를 선택하세요."));
        extractPagesAtomic(doc.get(), pages, output);
        return QJsonObject{{QStringLiteral("output"), output}, {QStringLiteral("pages"), static_cast<int>(pages.size())}};
    }

    if (tool == QLatin1String("pdf_to_images")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString outDir = req.value(QStringLiteral("output_dir")).toString();
        QDir().mkpath(outDir);
        const QString fmt = req.value(QStringLiteral("format")).toString(QStringLiteral("png")).toLower();
        if (fmt != QLatin1String("png") && fmt != QLatin1String("jpeg")) {
            fail(trKo("지원하지 않는 이미지 형식입니다."));
        }
        const int dpi = req.value(QStringLiteral("dpi")).toInt(200);
        if (dpi != 0 && (dpi < 72 || dpi > 600)) fail(trKo("이미지 내보내기 설정이 올바르지 않습니다."));
        const QString ext = (fmt == QLatin1String("jpeg")) ? QStringLiteral("jpg") : fmt;

        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (!authenticateIfProvided(doc.get(), req)) fail(describeEditRestriction(doc.get()));
        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());
        std::vector<int> pages;
        if (req.contains(QStringLiteral("pages")) && req.value(QStringLiteral("pages")).isArray() &&
            !req.value(QStringLiteral("pages")).toArray().isEmpty()) {
            pages = parsePageArray(req.value(QStringLiteral("pages")), pageCount);
        } else {
            pages.resize(static_cast<size_t>(pageCount));
            std::iota(pages.begin(), pages.end(), 0);
        }

        const QString stemArg = req.value(QStringLiteral("stem")).toString().trimmed();
        const QString stem = stemArg.isEmpty() ? QFileInfo(source).completeBaseName() : stemArg;
        QJsonArray created;
        for (const int p : pages) {
            PageGuard page(mupdf::ll_pdf_load_page(doc.get(), p));
            const fz_rect rect = mupdf::ll_pdf_bound_page(page.get(), FZ_CROP_BOX);
            const double w = std::max(1.0, static_cast<double>(rect.x1 - rect.x0));
            const double h = std::max(1.0, static_cast<double>(rect.y1 - rect.y0));
            const double effectiveDpi = (dpi == 0)
                                            ? detectPageOriginalDpi(doc.get(), p, w, h)
                                            : static_cast<double>(dpi);
            double scale = std::min({
                effectiveDpi / 72.0,
                static_cast<double>(kMaxRasterizeDimension) / std::max(w, h),
                std::sqrt(kMaxRasterizePixels / (w * h)),
            });
            scale = std::max(scale, 1.0 / std::max(w, h));
            const float zoom = static_cast<float>(scale);
            PixGuard pix(mupdf::ll_fz_new_pixmap_from_page(
                reinterpret_cast<fz_page*>(page.get()),
                mupdf::ll_fz_scale(zoom, zoom), mupdf::ll_fz_device_rgb(), 0));
            const QString outFile = QDir(outDir).filePath(
                QStringLiteral("%1_p%2.%3").arg(stem).arg(p + 1, 3, 10, QLatin1Char('0')).arg(ext));
            const QString tmp = makeTempSibling(outFile, QStringLiteral("tmp"));
            TempFileGuard guard(tmp);
            const std::string utf8Tmp = toUtf8(tmp);
            if (fmt == QLatin1String("jpeg")) {
                mupdf::ll_fz_save_pixmap_as_jpeg(pix.get(), utf8Tmp.c_str(), 90);
            } else {
                mupdf::ll_fz_save_pixmap_as_png(pix.get(), utf8Tmp.c_str());
            }
            atomicReplaceFile(tmp, outFile);
            guard.keep = true;
            created.append(outFile);
        }
        return QJsonObject{{QStringLiteral("files"), created}};
    }

    if (tool == QLatin1String("export_text")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString output = req.value(QStringLiteral("output")).toString();
        const QString fmt = req.value(QStringLiteral("format")).toString(QStringLiteral("txt")).toLower();
        if (fmt != QLatin1String("txt") && fmt != QLatin1String("md")) {
            fail(trKo("지원하지 않는 텍스트 형식입니다."));
        }
        const bool pageHeaders = req.value(QStringLiteral("page_headers")).toBool(true);

        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (!authenticateIfProvided(doc.get(), req)) fail(describeEditRestriction(doc.get()));
        if (!mupdf::ll_pdf_has_permission(doc.get(), FZ_PERMISSION_COPY)) {
            fail(trKo("이 문서는 텍스트 복사가 제한되어 있습니다."));
        }

        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());
        std::vector<int> pages;
        if (req.contains(QStringLiteral("pages")) && req.value(QStringLiteral("pages")).isArray() &&
            !req.value(QStringLiteral("pages")).toArray().isEmpty()) {
            pages = parsePageArray(req.value(QStringLiteral("pages")), pageCount);
        } else {
            pages.resize(static_cast<size_t>(pageCount));
            std::iota(pages.begin(), pages.end(), 0);
        }

        struct TextBlockEntry {
            fz_rect bbox{};
            QString text;
        };

        QStringList pageSections;
        for (const int p : pages) {
            fz_stext_options opts{};
            opts.flags = FZ_STEXT_PRESERVE_WHITESPACE | FZ_STEXT_PRESERVE_LIGATURES;
            StextGuard stext(mupdf::ll_fz_new_stext_page_from_page_number(
                reinterpret_cast<fz_document*>(doc.get()), p, &opts));

            std::vector<TextBlockEntry> blocks;
            if (stext.get()) {
                for (fz_stext_block* blk = stext.get()->first_block; blk; blk = blk->next) {
                    if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
                    QStringList lines;
                    for (fz_stext_line* line = blk->u.t.first_line; line; line = line->next) {
                        QString lineStr;
                        for (fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                            const char32_t cp = static_cast<char32_t>(ch->c);
                            lineStr.append(QString::fromUcs4(&cp, 1));
                        }
                        while (lineStr.endsWith(QLatin1Char(' ')) || lineStr.endsWith(QLatin1Char('\t'))) {
                            lineStr.chop(1);
                        }
                        if (!lineStr.isEmpty()) {
                            lines.append(lineStr);
                        }
                    }
                    const QString btxt = lines.join(QLatin1Char('\n')).trimmed();
                    if (!btxt.isEmpty()) {
                        blocks.push_back(TextBlockEntry{blk->bbox, btxt});
                    }
                }
            }

            // Reading-order sort: group horizontally separated columns left-to-right, top-to-bottom.
            std::sort(blocks.begin(), blocks.end(), [](const TextBlockEntry& a, const TextBlockEntry& b) {
                const bool horizOverlap = !(a.bbox.x1 <= b.bbox.x0 + 4.0f || b.bbox.x1 <= a.bbox.x0 + 4.0f);
                if (horizOverlap) {
                    if (std::fabs(a.bbox.y0 - b.bbox.y0) > 2.0f) return a.bbox.y0 < b.bbox.y0;
                    return a.bbox.x0 < b.bbox.x0;
                }
                const bool vertOverlap = !(a.bbox.y1 <= b.bbox.y0 + 4.0f || b.bbox.y1 <= a.bbox.y0 + 4.0f);
                if (vertOverlap) {
                    return a.bbox.x0 < b.bbox.x0;
                }
                return a.bbox.y0 < b.bbox.y0;
            });

            QStringList blockTexts;
            blockTexts.reserve(static_cast<qsizetype>(blocks.size()));
            for (const auto& b : blocks) blockTexts.append(b.text);

            QString section;
            if (pageHeaders) {
                section = (fmt == QLatin1String("md"))
                              ? trKo("## %1쪽").arg(p + 1)
                              : trKo("=== %1쪽 ===").arg(p + 1);
                if (!blockTexts.isEmpty()) {
                    section += QStringLiteral("\n\n") + blockTexts.join(QStringLiteral("\n\n"));
                }
            } else {
                section = blockTexts.join(QStringLiteral("\n\n"));
            }
            pageSections.append(section);
        }

        const QString fullText = pageSections.join(QStringLiteral("\n\n\n")) + QLatin1Char('\n');
        const QString parentDir = QFileInfo(output).absolutePath();
        if (!parentDir.isEmpty()) QDir().mkpath(parentDir);
        const QString tmp = makeTempSibling(output, QStringLiteral("tmp"));
        TempFileGuard guard(tmp);
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            fail(trKo("텍스트 파일을 저장할 수 없습니다."));
        }
        const QByteArray utf8Bytes = fullText.toUtf8();
        if (f.write(utf8Bytes) != utf8Bytes.size()) {
            f.close();
            fail(trKo("텍스트 파일 쓰기에 실패했습니다."));
        }
        f.close();
        atomicReplaceFile(tmp, output);
        guard.keep = true;
        return QJsonObject{
            {QStringLiteral("output"), output},
            {QStringLiteral("pages"), static_cast<int>(pages.size())},
            {QStringLiteral("chars"), static_cast<int>(fullText.size())},
        };
    }

    if (tool == QLatin1String("extract_images")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString outDir = req.value(QStringLiteral("output_dir")).toString();
        QDir().mkpath(outDir);
        const int minSize = std::max(1, req.value(QStringLiteral("min_size")).toInt(16));
        const QString stemArg = req.value(QStringLiteral("stem")).toString().trimmed();
        const QString stem = stemArg.isEmpty() ? QFileInfo(source).completeBaseName() : stemArg;

        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (!authenticateIfProvided(doc.get(), req)) fail(describeEditRestriction(doc.get()));
        if (!mupdf::ll_pdf_has_permission(doc.get(), FZ_PERMISSION_COPY)) {
            fail(trKo("이 문서는 콘텐츠 추출이 제한되어 있습니다."));
        }

        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());
        std::vector<int> pages;
        if (req.contains(QStringLiteral("pages")) && req.value(QStringLiteral("pages")).isArray() &&
            !req.value(QStringLiteral("pages")).toArray().isEmpty()) {
            pages = parsePageArray(req.value(QStringLiteral("pages")), pageCount);
        } else {
            pages.resize(static_cast<size_t>(pageCount));
            std::iota(pages.begin(), pages.end(), 0);
        }

        QSet<int> exportedXrefs;
        QJsonArray created;

        std::function<void(pdf_obj*, int, int&, QSet<int>&)> walkResources =
            [&](pdf_obj* resDict, int pageIdx, int& imgIdx, QSet<int>& visitedForms) {
                if (!resDict || !mupdf::ll_pdf_is_dict(resDict)) return;
                pdf_obj* xobjs = mupdf::ll_pdf_dict_gets(resDict, "XObject");
                if (!xobjs || !mupdf::ll_pdf_is_dict(xobjs)) return;
                const int n = mupdf::ll_pdf_dict_len(xobjs);
                for (int i = 0; i < n; ++i) {
                    pdf_obj* val = mupdf::ll_pdf_dict_get_val(xobjs, i);
                    if (!val || !mupdf::ll_pdf_is_dict(val)) continue;
                    pdf_obj* sub = mupdf::ll_pdf_dict_gets(val, "Subtype");
                    if (!sub || !mupdf::ll_pdf_is_name(sub)) continue;
                    const QString subName = QString::fromUtf8(mupdf::ll_pdf_to_name(sub));
                    const int xref = mupdf::ll_pdf_to_num(val);
                    if (subName == QLatin1String("Form")) {
                        if (xref > 0) {
                            if (visitedForms.contains(xref)) continue;
                            visitedForms.insert(xref);
                        }
                        pdf_obj* formRes = mupdf::ll_pdf_dict_gets(val, "Resources");
                        walkResources(formRes, pageIdx, imgIdx, visitedForms);
                        continue;
                    }
                    if (subName != QLatin1String("Image")) continue;
                    if (xref > 0 && exportedXrefs.contains(xref)) continue;
                    pdf_obj* isMask = mupdf::ll_pdf_dict_gets(val, "ImageMask");
                    if (isMask && mupdf::ll_pdf_to_bool(isMask)) continue;
                    pdf_obj* wObj = mupdf::ll_pdf_dict_gets(val, "Width");
                    pdf_obj* hObj = mupdf::ll_pdf_dict_gets(val, "Height");
                    const int iwDecl = wObj ? mupdf::ll_pdf_to_int(wObj) : 0;
                    const int ihDecl = hObj ? mupdf::ll_pdf_to_int(hObj) : 0;
                    if (iwDecl < minSize || ihDecl < minSize) continue;

                    if (xref > 0) exportedXrefs.insert(xref);
                    ImageGuard img;
                    try {
                        img.reset(mupdf::ll_pdf_load_image(doc.get(), val));
                    } catch (...) {
                        continue;
                    }
                    if (!img.get()) continue;

                    pdf_obj* smask = mupdf::ll_pdf_dict_gets(val, "SMask");
                    fz_compressed_buffer* cb = mupdf::ll_fz_compressed_image_buffer(img.get());
                    const bool isCmyk = img.get()->colorspace &&
                                        mupdf::ll_fz_colorspace_n(img.get()->colorspace) > 3;
                    const bool saveRawJpeg =
                        !smask && !isCmyk && cb && cb->buffer && cb->params.type == FZ_IMAGE_JPEG;

                    ++imgIdx;
                    if (saveRawJpeg) {
                        unsigned char* raw = nullptr;
                        const size_t rawLen = mupdf::ll_fz_buffer_storage(cb->buffer, &raw);
                        if (raw && rawLen > 0) {
                            const QString outFile = QDir(outDir).filePath(
                                QStringLiteral("%1_p%2_img%3.jpg")
                                    .arg(stem)
                                    .arg(pageIdx + 1, 3, 10, QLatin1Char('0'))
                                    .arg(imgIdx, 2, 10, QLatin1Char('0')));
                            const QString tmp = makeTempSibling(outFile, QStringLiteral("tmp"));
                            TempFileGuard guard(tmp);
                            QFile f(tmp);
                            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                                f.write(reinterpret_cast<const char*>(raw), static_cast<qint64>(rawLen)) ==
                                    static_cast<qint64>(rawLen)) {
                                f.close();
                                atomicReplaceFile(tmp, outFile);
                                guard.keep = true;
                                created.append(outFile);
                                continue;
                            }
                        }
                    }

                    int decW = 0, decH = 0;
                    fz_pixmap* rawPix = nullptr;
                    try {
                        rawPix = mupdf::ll_fz_get_pixmap_from_image(img.get(), nullptr, nullptr, &decW, &decH);
                    } catch (...) {
                        continue;
                    }
                    PixGuard pix(rawPix);
                    if (!pix.get()) continue;
                    fz_pixmap* rawRgb = nullptr;
                    if (pix.get()->colorspace != mupdf::ll_fz_device_rgb() &&
                        pix.get()->colorspace != mupdf::ll_fz_device_gray()) {
                        fz_color_params cp{};
                        cp.ri = FZ_RI_RELATIVE_COLORIMETRIC;
                        rawRgb = mupdf::ll_fz_convert_pixmap(
                            pix.get(), mupdf::ll_fz_device_rgb(), nullptr, nullptr, cp, pix.get()->alpha);
                    }
                    PixGuard rgbPix(rawRgb);
                    fz_pixmap* savePix = rgbPix.get() ? rgbPix.get() : pix.get();
                    const QString outFile = QDir(outDir).filePath(
                        QStringLiteral("%1_p%2_img%3.png")
                            .arg(stem)
                            .arg(pageIdx + 1, 3, 10, QLatin1Char('0'))
                            .arg(imgIdx, 2, 10, QLatin1Char('0')));
                    const QString tmp = makeTempSibling(outFile, QStringLiteral("tmp"));
                    TempFileGuard guard(tmp);
                    const std::string utf8Tmp = toUtf8(tmp);
                    mupdf::ll_fz_save_pixmap_as_png(savePix, utf8Tmp.c_str());
                    atomicReplaceFile(tmp, outFile);
                    guard.keep = true;
                    created.append(outFile);
                }
            };

        for (const int p : pages) {
            pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc.get(), p);
            if (!pageObj) continue;
            pdf_obj* resDict = mupdf::ll_pdf_dict_gets(pageObj, "Resources");
            int imgIdx = 0;
            QSet<int> visitedForms;
            walkResources(resDict, p, imgIdx, visitedForms);
        }
        return QJsonObject{
            {QStringLiteral("files"), created},
            {QStringLiteral("count"), static_cast<int>(created.size())},
        };
    }

    if (tool == QLatin1String("images_to_pdf")) {
        const QJsonArray files = req.value(QStringLiteral("files")).toArray();
        if (files.isEmpty()) fail(trKo("변환할 이미지가 없습니다."));
        const QString output = req.value(QStringLiteral("output")).toString();
        static const QStringList kAllowed = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                             QStringLiteral("bmp"), QStringLiteral("tif"), QStringLiteral("tiff"),
                                             QStringLiteral("webp"), QStringLiteral("gif")};
        DocGuard doc(mupdf::ll_pdf_create_document());
        for (const auto& fv : files) {
            const QString path = fv.toString();
            const QString ext = QFileInfo(path).suffix().toLower();
            if (!kAllowed.contains(ext)) {
                fail(trKo("지원하지 않는 이미지 형식이 있습니다."));
            }
            ImageGuard img;
            if (ext == QLatin1String("png") || ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) {
                const std::string utf8 = toUtf8(path);
                img.reset(mupdf::ll_fz_new_image_from_file(utf8.c_str()));
            } else {
                QImage qi(path);
                if (qi.isNull()) fail(trKo("이미지를 열 수 없습니다: %1").arg(path));
                QByteArray pngBytes;
                QBuffer qbuf(&pngBytes);
                qbuf.open(QIODevice::WriteOnly);
                if (!qi.save(&qbuf, "PNG")) fail(trKo("이미지 변환에 실패했습니다: %1").arg(path));
                BufGuard buf(mupdf::ll_fz_new_buffer_from_copied_data(
                    reinterpret_cast<const unsigned char*>(pngBytes.constData()),
                    static_cast<size_t>(pngBytes.size())));
                img.reset(mupdf::ll_fz_new_image_from_buffer(buf.get()));
            }
            const double w = static_cast<double>(img.get()->w);
            const double h = static_cast<double>(img.get()->h);
            addImagePage(doc.get(), img.get(), w, h);
        }
        const int count = mupdf::ll_pdf_count_pages(doc.get());
        if (count < 1) fail(trKo("이미지에서 PDF 페이지를 만들지 못했습니다."));
        savePdfAtomic(doc.get(), output, defaultWriteOpts(3, true));
        return QJsonObject{{QStringLiteral("output"), output}, {QStringLiteral("pages"), count}};
    }

    if (tool == QLatin1String("inspect_pdfa")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        const bool unlocked = authenticateIfProvided(doc.get(), req);
        if (!unlocked) {
            return QJsonObject{
                {QStringLiteral("pdfa"), QString()},
                {QStringLiteral("is_pdfa"), false},
                {QStringLiteral("encrypted"), true},
                {QStringLiteral("edit_restriction"), describeEditRestriction(doc.get(), unlocked)},
            };
        }
        const QString pdfa = detectPdfAConformance(doc.get());
        return QJsonObject{
            {QStringLiteral("pdfa"), pdfa},
            {QStringLiteral("is_pdfa"), !pdfa.isEmpty()},
            {QStringLiteral("encrypted"), false},
            {QStringLiteral("has_illustrator_data"), hasIllustratorData(doc.get())},
            {QStringLiteral("unembedded_fonts"), QJsonArray::fromStringList(findUnembeddedFonts(doc.get()))},
            {QStringLiteral("edit_restriction"), describeEditRestriction(doc.get(), unlocked)},
        };
    }

    if (tool == QLatin1String("inspect_widgets")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const int targetPage = req.value(QStringLiteral("page")).toInt(-1);
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        const bool unlocked = authenticateIfProvided(doc.get(), req);
        if (!unlocked) {
            return QJsonObject{
                {QStringLiteral("widgets"), QJsonArray{}},
                {QStringLiteral("has_widgets"), false},
                {QStringLiteral("editable"), false},
                {QStringLiteral("encrypted"), true},
                {QStringLiteral("pdfa"), QString()},
                {QStringLiteral("edit_restriction_reason"), describeEditRestriction(doc.get(), false)},
            };
        }
        const bool editable = mupdf::ll_pdf_has_permission(doc.get(), FZ_PERMISSION_EDIT) != 0;
        const QString pdfa = detectPdfAConformance(doc.get());
        const QString editRestriction = describeEditRestriction(doc.get(), unlocked);
        const QJsonArray ops = req.value(QStringLiteral("operations")).toArray();
        if (!ops.isEmpty()) {
            ensureEditable(doc.get(), unlocked);
            for (const auto& opVal : ops) {
                applyOperation(doc.get(), opVal.toObject());
            }
        }
        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());
        const int startPage = (targetPage >= 0) ? targetPage : 0;
        const int endPage = (targetPage >= 0) ? std::min(pageCount, targetPage + 1) : pageCount;
        QJsonArray arr;
        for (int p = startPage; p < endPage; ++p) {
            PageGuard page(mupdf::ll_pdf_load_page(doc.get(), p));
            for (pdf_annot* w = mupdf::ll_pdf_first_widget(page.get()); w; w = mupdf::ll_pdf_next_widget(w)) {
                pdf_obj* wObj = mupdf::ll_pdf_annot_obj(w);
                const int xref = wObj ? mupdf::ll_pdf_to_num(wObj) : 0;
                const enum pdf_widget_type wtype = mupdf::ll_pdf_widget_type(w);
                const QString typeStr = widgetTypeToString(wtype);
                const fz_rect r = mupdf::ll_pdf_bound_widget(w);
                const int flags = mupdf::ll_pdf_annot_field_flags(w);
                const bool readonly = mupdf::ll_pdf_widget_is_readonly(w) != 0 ||
                                      ((flags & PDF_FIELD_IS_READ_ONLY) != 0);
                const QString name = wObj ? QString::fromStdString(mupdf::ll_pdf_load_field_name2(wObj)) : QString();
                const char* labelRaw = mupdf::ll_pdf_annot_field_label(w);
                const QString label = labelRaw ? QString::fromUtf8(labelRaw) : QString();
                const char* valRaw = mupdf::ll_pdf_annot_field_value(w);
                const QString value = valRaw ? QString::fromUtf8(valRaw) : QString();

                QJsonObject obj{
                    {QStringLiteral("page"), p},
                    {QStringLiteral("xref"), xref},
                    {QStringLiteral("name"), name},
                    {QStringLiteral("label"), label},
                    {QStringLiteral("type"), typeStr},
                    {QStringLiteral("rect"), QJsonArray{r.x0, r.y0, r.x1, r.y1}},
                    {QStringLiteral("flags"), flags},
                    {QStringLiteral("readonly"), readonly},
                    {QStringLiteral("required"), (flags & PDF_FIELD_IS_REQUIRED) != 0},
                    {QStringLiteral("multiline"), wtype == PDF_WIDGET_TYPE_TEXT && ((flags & PDF_TX_FIELD_IS_MULTILINE) != 0)},
                    {QStringLiteral("password"), wtype == PDF_WIDGET_TYPE_TEXT && ((flags & PDF_TX_FIELD_IS_PASSWORD) != 0)},
                    {QStringLiteral("max_len"), wtype == PDF_WIDGET_TYPE_TEXT ? mupdf::ll_pdf_text_widget_max_len(w) : 0},
                    {QStringLiteral("editable_combo"), wtype == PDF_WIDGET_TYPE_COMBOBOX && ((flags & PDF_CH_FIELD_IS_EDIT) != 0)},
                    {QStringLiteral("multiselect"), wtype == PDF_WIDGET_TYPE_LISTBOX && (mupdf::ll_pdf_choice_widget_is_multiselect(w) != 0)},
                    {QStringLiteral("value"), value},
                };
                if (wtype == PDF_WIDGET_TYPE_CHECKBOX || wtype == PDF_WIDGET_TYPE_RADIOBUTTON) {
                    const QString onState = widgetOnStateName(wObj);
                    obj.insert(QStringLiteral("on_state"), onState);
                    obj.insert(QStringLiteral("checked"), isButtonWidgetChecked(wObj, onState, value));
                } else if (wtype == PDF_WIDGET_TYPE_COMBOBOX || wtype == PDF_WIDGET_TYPE_LISTBOX) {
                    QJsonArray opts;
                    for (const auto& s : mupdf::ll_pdf_choice_widget_options2(w, 0)) {
                        opts.append(QString::fromUtf8(s.c_str()));
                    }
                    QJsonArray expOpts;
                    for (const auto& s : mupdf::ll_pdf_choice_widget_options2(w, 1)) {
                        expOpts.append(QString::fromUtf8(s.c_str()));
                    }
                    obj.insert(QStringLiteral("options"), opts);
                    obj.insert(QStringLiteral("export_options"), expOpts);
                }
                arr.append(obj);
            }
        }
        return QJsonObject{
            {QStringLiteral("widgets"), arr},
            {QStringLiteral("has_widgets"), !arr.isEmpty()},
            {QStringLiteral("editable"), editable},
            {QStringLiteral("encrypted"), false},
            {QStringLiteral("pdfa"), pdfa},
            {QStringLiteral("edit_restriction_reason"), editRestriction},
        };
    }

    if (tool == QLatin1String("inspect_objects")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const int pageIdx = req.value(QStringLiteral("page")).toInt(0);
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        const bool unlocked = authenticateIfProvided(doc.get(), req);
        if (!unlocked) {
            return QJsonObject{{QStringLiteral("objects"), QJsonArray{}}, {QStringLiteral("encrypted"), true}};
        }
        const QJsonArray ops = req.value(QStringLiteral("operations")).toArray();
        if (!ops.isEmpty()) {
            ensureEditable(doc.get(), unlocked);
            for (const auto& opVal : ops) applyOperation(doc.get(), opVal.toObject());
        }
        validatePageIndex(doc.get(), pageIdx);
        QJsonArray arr;
        pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc.get(), pageIdx);
        for (const auto& v : loadSpdfObjects(pageObj)) {
            QJsonObject o = v.toObject();
            o.insert(QStringLiteral("existing"), false);
            arr.append(o);
        }
        for (const auto& h : scanExistingImagesOnPage(doc.get(), pageIdx)) {
            arr.append(QJsonObject{
                {QStringLiteral("id"), QStringLiteral("existing-image:%1:%2").arg(h.contentXref).arg(h.ordinal)},
                {QStringLiteral("kind"), QStringLiteral("image")},
                {QStringLiteral("rect"), QJsonArray{h.displayRect.x0, h.displayRect.y0, h.displayRect.x1, h.displayRect.y1}},
                {QStringLiteral("existing"), true},
                {QStringLiteral("content"), h.contentXref},
                {QStringLiteral("ordinal"), h.ordinal},
            });
        }
        return QJsonObject{{QStringLiteral("objects"), arr}, {QStringLiteral("encrypted"), false}};
    }

    if (tool == QLatin1String("hwpx_inspect")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        if (isLegacyHwpFile(source)) {
            fail(trKo("구형 바이너리 .hwp 파일은 읽기 전용입니다. .hwpx 파일만 직접 편집할 수 있습니다."));
        }
        const std::string utf8Src = toUtf8(source);
        ArchiveGuard arch(mupdf::ll_fz_open_zip_archive(utf8Src.c_str()));
        std::vector<HwpxRunParsed> runs;
        std::vector<HwpxMemoParsed> memos;
        quint32 maxFieldId = 0;
        int maxMemoNum = 0;
        qint64 totalSize = 0;
        for (const QString& sec : listHwpxSections(arch.get())) {
            const QByteArray xml = readArchiveEntryBytes(arch.get(), sec);
            totalSize += xml.size();
            if (totalSize > kHwpxPackageLimit) fail(trKo("HWPX 패키지 크기가 허용 한도를 초과했습니다."));
            parseHwpxSectionXml(sec, xml, runs, memos, maxFieldId, maxMemoNum);
        }
        QJsonArray rArr, mArr;
        for (const auto& r : runs) {
            rArr.append(QJsonObject{
                {QStringLiteral("index"), r.index},
                {QStringLiteral("section"), r.section},
                {QStringLiteral("paragraph"), r.paragraph},
                {QStringLiteral("cell"), r.cell},
                {QStringLiteral("text"), r.text},
            });
        }
        for (const auto& m : memos) {
            mArr.append(QJsonObject{
                {QStringLiteral("index"), m.index},
                {QStringLiteral("section"), m.section},
                {QStringLiteral("author"), m.author},
                {QStringLiteral("text"), m.text},
                {QStringLiteral("anchor_text"), m.anchorText},
                {QStringLiteral("editable"), m.editable},
            });
        }
        return QJsonObject{{QStringLiteral("runs"), rArr}, {QStringLiteral("memos"), mArr}};
    }

    if (tool == QLatin1String("hwpx_save")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        if (isLegacyHwpFile(source)) {
            fail(trKo("구형 바이너리 .hwp 파일은 읽기 전용입니다. .hwpx 파일만 직접 편집할 수 있습니다."));
        }
        const QString dest = req.value(QStringLiteral("output")).toString(source);
        const std::string utf8Src = toUtf8(source);
        ArchiveGuard arch(mupdf::ll_fz_open_zip_archive(utf8Src.c_str()));

        std::vector<HwpxRunParsed> runs;
        std::vector<HwpxMemoParsed> memos;
        quint32 maxFieldId = 0;
        int maxMemoNum = 0;
        QHash<QString, QByteArray> sectionXmls;
        for (const QString& sec : listHwpxSections(arch.get())) {
            const QByteArray xml = readArchiveEntryBytes(arch.get(), sec);
            sectionXmls.insert(sec, xml);
            parseHwpxSectionXml(sec, xml, runs, memos, maxFieldId, maxMemoNum);
        }

        struct SpanPatch { int start; int end; QByteArray repl; };
        QHash<QString, std::vector<SpanPatch>> patches;
        int updatedRuns = 0;
        int updatedMemos = 0;

        for (const auto& v : req.value(QStringLiteral("text_edits")).toArray()) {
            const QJsonObject o = v.toObject();
            const int idx = o.value(QStringLiteral("index")).toInt(-1);
            if (idx < 0 || idx >= static_cast<int>(runs.size())) fail(trKo("잘못된 텍스트 인덱스입니다."));
            const QString val = o.value(QStringLiteral("text")).toString();
            for (const QChar ch : val) {
                if (ch.unicode() < 32) fail(trKo("텍스트는 줄바꿈이나 제어 문자 없이 입력하세요."));
            }
            const auto& r = runs[idx];
            patches[r.section].push_back({r.startByte, r.endByte, xmlEscapeBytes(val)});
            ++updatedRuns;
        }

        QSet<int> deletedMemoSet;
        for (const auto& v : req.value(QStringLiteral("memo_deletes")).toArray()) {
            const int idx = v.toInt(-1);
            if (idx < 0 || idx >= static_cast<int>(memos.size())) continue;
            const auto& m = memos[idx];
            if (!m.editable || m.fieldEndByte <= m.fieldBeginByte) continue;
            patches[m.section].push_back({m.fieldBeginByte, m.fieldEndByte, QByteArray()});
            if (m.fieldEndCtrlEnd > m.fieldEndCtrlStart &&
                (m.fieldEndCtrlStart >= m.fieldEndByte || m.fieldEndCtrlEnd <= m.fieldBeginByte)) {
                patches[m.section].push_back({m.fieldEndCtrlStart, m.fieldEndCtrlEnd, QByteArray()});
            }
            deletedMemoSet.insert(idx);
            ++updatedMemos;
        }

        for (const auto& v : req.value(QStringLiteral("memo_edits")).toArray()) {
            const QJsonObject o = v.toObject();
            const int idx = o.value(QStringLiteral("index")).toInt(-1);
            if (idx < 0 || idx >= static_cast<int>(memos.size()) || deletedMemoSet.contains(idx)) continue;
            const auto& m = memos[idx];
            if (!m.editable) continue;
            const QString val = o.value(QStringLiteral("text")).toString();
            if (m.subListInnerStart >= 0 && m.subListInnerEnd >= m.subListInnerStart) {
                const QByteArray repl = buildHwpxSubListParagraphs(m.nsPrefix, val, m.paraOpenTag, m.runOpenTag);
                patches[m.section].push_back({m.subListInnerStart, m.subListInnerEnd, repl});
                ++updatedMemos;
            } else if (m.firstTextStart >= 0) {
                patches[m.section].push_back({m.firstTextStart, m.firstTextEnd, xmlEscapeBytes(val)});
                ++updatedMemos;
            }
        }

        int nextMemoNum = std::max(static_cast<int>(memos.size()) + 1, maxMemoNum + 1);
        quint32 nextFieldId = std::max<quint32>(100000u, maxFieldId + 1);
        for (const auto& v : req.value(QStringLiteral("memo_adds")).toArray()) {
            const QJsonObject o = v.toObject();
            const int rIdx = o.value(QStringLiteral("run_index")).toInt(-1);
            if (rIdx < 0 || rIdx >= static_cast<int>(runs.size())) continue;
            const auto& r = runs[rIdx];
            const QString author = o.value(QStringLiteral("author")).toString(QStringLiteral("Leaflet"));
            const QString text = o.value(QStringLiteral("text")).toString();
            const QByteArray memoXml = buildNewHwpxMemoXml(r.nsPrefix, nextMemoNum++, nextFieldId++, author, text);
            patches[r.section].push_back({r.runCloseByte, r.runCloseByte, memoXml});
            ++updatedMemos;
        }

        for (auto it = patches.begin(); it != patches.end(); ++it) {
            auto& list = it.value();
            std::sort(list.begin(), list.end(), [](const SpanPatch& a, const SpanPatch& b) {
                if (a.start != b.start) return a.start > b.start;
                return a.end > b.end;
            });
            QByteArray xml = sectionXmls.value(it.key());
            for (const auto& p : list) {
                xml.replace(p.start, p.end - p.start, p.repl);
            }
            sectionXmls.insert(it.key(), xml);
        }

        const QString tmp = makeTempSibling(dest, QStringLiteral("tmp"));
        TempFileGuard guard(tmp);
        const std::string utf8Tmp = toUtf8(tmp);
        ZipWriterGuard zw(mupdf::ll_fz_new_zip_writer(utf8Tmp.c_str()));

        const int entryCount = mupdf::ll_fz_count_archive_entries(arch.get());
        // Write "mimetype" uncompressed first per OCF/HWPX spec if present.
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < entryCount; ++i) {
                const char* ename = mupdf::ll_fz_list_archive_entry(arch.get(), i);
                if (!ename) continue;
                const QString name = QString::fromUtf8(ename);
                const bool isMime = (name == QLatin1String("mimetype"));
                if ((pass == 0 && !isMime) || (pass == 1 && isMime)) continue;
                const QByteArray data = sectionXmls.contains(name)
                                            ? sectionXmls.value(name)
                                            : readArchiveEntryBytes(arch.get(), name);
                BufGuard b(mupdf::ll_fz_new_buffer_from_copied_data(
                    reinterpret_cast<const unsigned char*>(data.constData()),
                    static_cast<size_t>(data.size())));
                mupdf::ll_fz_write_zip_entry(zw.get(), ename, b.get(), isMime ? 0 : 1);
            }
        }
        mupdf::ll_fz_close_zip_writer(zw.get());
        zw.reset();
        arch.reset();
        atomicReplaceFile(tmp, dest);
        guard.keep = true;

        return QJsonObject{
            {QStringLiteral("saved"), dest},
            {QStringLiteral("updated_runs"), updatedRuns},
            {QStringLiteral("updated_memos"), updatedMemos},
        };
    }

    if (tool == QLatin1String("export_annotations")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString output = req.value(QStringLiteral("output")).toString();
        const QString fmt = req.value(QStringLiteral("format")).toString(QStringLiteral("md")).toLower();
        const QString title = req.value(QStringLiteral("title")).toString(QFileInfo(source).completeBaseName());
        if (output.isEmpty()) fail(trKo("저장할 파일 경로를 지정하세요."));
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        const bool unlocked = authenticateIfProvided(doc.get(), req);
        if (!unlocked) fail(describeEditRestriction(doc.get(), unlocked));
        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());

        auto typeLabel = [](int t) -> QString {
            switch (t) {
            case PDF_ANNOT_TEXT: return trKo("메모");
            case PDF_ANNOT_HIGHLIGHT: return trKo("하이라이트");
            case PDF_ANNOT_UNDERLINE: return trKo("밑줄");
            case PDF_ANNOT_STRIKE_OUT: return trKo("취소선");
            case PDF_ANNOT_SQUIGGLY: return trKo("물결 밑줄");
            case PDF_ANNOT_SQUARE: return trKo("사각형");
            case PDF_ANNOT_CIRCLE: return trKo("타원");
            case PDF_ANNOT_LINE: return trKo("화살표/선");
            case PDF_ANNOT_INK: return trKo("자유 필기");
            case PDF_ANNOT_FREE_TEXT: return trKo("텍스트 상자");
            default: return QString::fromUtf8(mupdf::ll_pdf_string_from_annot_type(static_cast<enum pdf_annot_type>(t)));
            }
        };

        auto extractQuote = [&](pdf_page* page, const fz_rect& rect) -> QString {
            fz_stext_options opts{};
            StextGuard st(mupdf::ll_fz_new_stext_page_from_page(reinterpret_cast<fz_page*>(page), &opts));
            if (!st.get()) return {};
            QStringList words;
            for (fz_stext_block* blk = st.get()->first_block; blk; blk = blk->next) {
                if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
                for (fz_stext_line* line = blk->u.t.first_line; line; line = line->next) {
                    QString lineBuf;
                    for (fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                        const float cx = 0.5f * (ch->quad.ul.x + ch->quad.lr.x);
                        const float cy = 0.5f * (ch->quad.ul.y + ch->quad.lr.y);
                        if (cx >= rect.x0 - 2.0f && cx <= rect.x1 + 2.0f &&
                            cy >= rect.y0 - 2.0f && cy <= rect.y1 + 2.0f) {
                            const char32_t cp = static_cast<char32_t>(ch->c);
                            lineBuf.append(QString::fromUcs4(&cp, 1));
                        }
                    }
                    const QString trimmed = lineBuf.simplified();
                    if (!trimmed.isEmpty()) words.append(trimmed);
                }
            }
            return words.join(QLatin1Char(' ')).trimmed();
        };

        QStringList outLines;
        if (fmt == QLatin1String("md")) {
            outLines.append(trKo("# %1 — 주석 요약").arg(title));
            outLines.append(QString());
        } else {
            outLines.append(trKo("[%1 — 주석 요약]").arg(title));
            outLines.append(QString());
        }
        int totalCount = 0;
        for (int p = 0; p < pageCount; ++p) {
            PageGuard page(mupdf::ll_pdf_load_page(doc.get(), p));
            QStringList pageLines;
            for (pdf_annot* a = mupdf::ll_pdf_first_annot(page.get()); a; a = mupdf::ll_pdf_next_annot(a)) {
                const int t = mupdf::ll_pdf_annot_type(a);
                if (t == PDF_ANNOT_LINK || t == PDF_ANNOT_WIDGET || t == PDF_ANNOT_POPUP) continue;
                const QString kind = typeLabel(t);
                const char* authRaw = mupdf::ll_pdf_annot_author(a);
                const QString author = authRaw ? QString::fromUtf8(authRaw).trimmed() : QString();
                const char* contRaw = mupdf::ll_pdf_annot_contents(a);
                const QString contents = contRaw ? QString::fromUtf8(contRaw).trimmed() : QString();
                QString quote;
                if (t == PDF_ANNOT_HIGHLIGHT || t == PDF_ANNOT_UNDERLINE ||
                    t == PDF_ANNOT_STRIKE_OUT || t == PDF_ANNOT_SQUIGGLY) {
                    const fz_rect br = mupdf::ll_pdf_bound_annot(a);
                    quote = extractQuote(page.get(), br);
                }
                ++totalCount;
                if (fmt == QLatin1String("md")) {
                    QString head = QStringLiteral("- **%1**").arg(kind);
                    if (!author.isEmpty()) head += QStringLiteral(" (%1)").arg(author);
                    pageLines.append(head);
                    if (!quote.isEmpty()) pageLines.append(QStringLiteral("  > %1").arg(quote));
                    if (!contents.isEmpty()) pageLines.append(QStringLiteral("  - %1").arg(contents));
                } else {
                    QString head = QStringLiteral("[%1]").arg(kind);
                    if (!author.isEmpty()) head += QStringLiteral(" %1:").arg(author);
                    pageLines.append(head);
                    if (!quote.isEmpty()) pageLines.append(QStringLiteral("  \"%1\"").arg(quote));
                    if (!contents.isEmpty()) pageLines.append(QStringLiteral("  %1").arg(contents));
                }
            }
            if (!pageLines.isEmpty()) {
                outLines.append(fmt == QLatin1String("md")
                                    ? trKo("## %1쪽").arg(p + 1)
                                    : trKo("=== %1쪽 ===").arg(p + 1));
                outLines.append(pageLines);
                outLines.append(QString());
            }
        }
        if (totalCount == 0) {
            outLines.append(trKo("(주석 없음)"));
        }
        const QString fullText = outLines.join(QLatin1Char('\n')) + QLatin1Char('\n');
        const QString parentDir = QFileInfo(output).absolutePath();
        if (!parentDir.isEmpty()) QDir().mkpath(parentDir);
        const QString tmp = makeTempSibling(output, QStringLiteral("tmp"));
        TempFileGuard guard(tmp);
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            fail(trKo("주석 요약 파일을 저장할 수 없습니다."));
        }
        const QByteArray utf8Bytes = fullText.toUtf8();
        if (f.write(utf8Bytes) != utf8Bytes.size()) {
            f.close();
            fail(trKo("주석 요약 파일 쓰기에 실패했습니다."));
        }
        f.close();
        atomicReplaceFile(tmp, output);
        guard.keep = true;
        return QJsonObject{
            {QStringLiteral("output"), output},
            {QStringLiteral("count"), totalCount},
            {QStringLiteral("pages"), pageCount},
        };
    }

    if (tool == QLatin1String("set_security")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString output = req.value(QStringLiteral("output")).toString();
        const QString action = req.value(QStringLiteral("action")).toString(QStringLiteral("encrypt")).toLower();
        if (!output.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) || pathsEqual(output, source)) {
            fail(trKo("원본과 다른 새 PDF 파일을 지정하세요."));
        }
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        const bool unlocked = authenticateIfProvided(doc.get(), req);
        if (!unlocked) fail(describeEditRestriction(doc.get(), unlocked));
        ensureEditable(doc.get(), unlocked);
        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());

        pdf_write_options wopts = defaultWriteOpts(3, true);
        applySecurityWriteOptions(wopts, action, req);
        savePdfAtomic(doc.get(), output, wopts);
        return QJsonObject{
            {QStringLiteral("output"), output},
            {QStringLiteral("encrypted"), action == QLatin1String("encrypt")},
            {QStringLiteral("pages"), pageCount},
        };
    }

    if (tool == QLatin1String("sanitize")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString output = req.value(QStringLiteral("output")).toString();
        if (!output.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) || pathsEqual(output, source)) {
            fail(trKo("원본과 다른 새 PDF 파일을 지정하세요."));
        }
        const bool rmMeta = req.value(QStringLiteral("remove_metadata")).toBool(true);
        const bool rmEdit = req.value(QStringLiteral("remove_editing_data")).toBool(true);
        const bool rmAnnots = req.value(QStringLiteral("remove_annotations")).toBool(true);
        const bool rmAttach = req.value(QStringLiteral("remove_attachments_scripts")).toBool(true);

        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        const bool unlocked = authenticateIfProvided(doc.get(), req);
        if (!unlocked) fail(describeEditRestriction(doc.get(), unlocked));
        ensureEditable(doc.get(), unlocked);
        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());

        stripSaveInformation(doc.get(), rmMeta, rmEdit, rmEdit);
        if (rmEdit) {
            pdf_obj* root = mupdf::ll_pdf_dict_gets(mupdf::ll_pdf_trailer(doc.get()), "Root");
            if (root) mupdf::ll_pdf_dict_dels(root, "PieceInfo");
            for (int p = 0; p < pageCount; ++p) {
                pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc.get(), p);
                if (pageObj) mupdf::ll_pdf_dict_dels(pageObj, "PieceInfo");
            }
        }
        if (rmAttach) {
            pdf_obj* root = mupdf::ll_pdf_dict_gets(mupdf::ll_pdf_trailer(doc.get()), "Root");
            if (root) {
                mupdf::ll_pdf_dict_dels(root, "JavaScript");
                mupdf::ll_pdf_dict_dels(root, "AA");
                mupdf::ll_pdf_dict_dels(root, "Collection");
                pdf_obj* names = mupdf::ll_pdf_dict_gets(root, "Names");
                if (names && mupdf::ll_pdf_is_dict(names)) {
                    mupdf::ll_pdf_dict_dels(names, "JavaScript");
                    mupdf::ll_pdf_dict_dels(names, "EmbeddedFiles");
                }
            }
        }
        int removedAnnots = 0;
        if (rmAnnots) {
            for (int p = 0; p < pageCount; ++p) {
                PageGuard page(mupdf::ll_pdf_load_page(doc.get(), p));
                std::vector<pdf_annot*> toDelete;
                for (pdf_annot* a = mupdf::ll_pdf_first_annot(page.get()); a; a = mupdf::ll_pdf_next_annot(a)) {
                    const int t = mupdf::ll_pdf_annot_type(a);
                    if (t != PDF_ANNOT_LINK && t != PDF_ANNOT_WIDGET) {
                        toDelete.push_back(a);
                    }
                }
                for (pdf_annot* a : toDelete) {
                    mupdf::ll_pdf_delete_annot(page.get(), a);
                    ++removedAnnots;
                }
            }
        }
        pdf_write_options wopts = defaultWriteOpts(4, true);
        wopts.do_clean = 1;
        wopts.do_sanitize = 1;
        savePdfAtomic(doc.get(), output, wopts);
        return QJsonObject{
            {QStringLiteral("output"), output},
            {QStringLiteral("pages"), pageCount},
            {QStringLiteral("removed_annotations"), removedAnnots},
            {QStringLiteral("removed_metadata"), rmMeta},
        };
    }

    if (tool == QLatin1String("inspect_spans")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const int pageIdx = req.value(QStringLiteral("page")).toInt(-1);
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (!authenticateIfProvided(doc.get(), req)) fail(describeEditRestriction(doc.get()));
        for (const auto& opVal : req.value(QStringLiteral("operations")).toArray()) {
            applyOperation(doc.get(), opVal.toObject());
        }
        const auto spans = extractSpans(doc.get(), pageIdx);
        QJsonArray arr;
        for (int i = 0; i < static_cast<int>(spans.size()); ++i) {
            const auto& s = spans[i];
            arr.append(QJsonObject{
                {QStringLiteral("index"), i},
                {QStringLiteral("text"), s.text},
                {QStringLiteral("bbox"), QJsonArray{s.bbox.x0, s.bbox.y0, s.bbox.x1, s.bbox.y1}},
                {QStringLiteral("size"), s.size},
                {QStringLiteral("is_scanned"), s.isScanned},
                {QStringLiteral("color"), QJsonArray{s.r, s.g, s.b}},
            });
        }
        return QJsonObject{{QStringLiteral("spans"), arr}};
    }

    fail(trKo("지원하지 않는 도구 작업입니다: %1").arg(tool));
}

} // namespace

bool ensureMuPdfDllLoaded(QString* errorOut) {
    static bool loaded = false;
    if (loaded) return true;

    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList dirs = {
        appDir,
        appDir + QStringLiteral("/_internal/pymupdf"),
        appDir + QStringLiteral("/_internal/native"),
        QDir(appDir).filePath(QStringLiteral("..")),
    };
    const QString envDir = qEnvironmentVariable("LEAFLET_MUPDF_DIR");
    if (!envDir.isEmpty()) dirs.prepend(envDir);

    for (const QString& d : dirs) {
        const QString candidate = QDir(d).filePath(QStringLiteral("mupdfcpp64.dll"));
        if (QFile::exists(candidate)) {
            const std::wstring wDir = QDir::toNativeSeparators(d).toStdWString();
            const std::wstring wDll = QDir::toNativeSeparators(candidate).toStdWString();
            SetDllDirectoryW(wDir.c_str());
            if (LoadLibraryW(wDll.c_str())) {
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

QJsonObject executeRequest(const QJsonObject& req) {
    const QString tool = req.value(QStringLiteral("tool")).toString();
    if (!tool.isEmpty()) {
        return executeTool(tool, req);
    }

    const QString source = req.value(QStringLiteral("source")).toString();
    if (source.isEmpty()) fail(trKo("원본 파일 경로가 없습니다."));
    const std::string utf8Src = toUtf8(source);
    DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
    const bool unlocked = authenticateIfProvided(doc.get(), req);
    const bool savePdfA = req.value(QStringLiteral("save_pdfa")).toBool(false);
    const QString securityAction = req.value(QStringLiteral("security_action")).toString().toLower();
    if (savePdfA && securityAction == QLatin1String("encrypt")) {
        fail(trKo("PDF/A 규격은 암호화를 지원하지 않습니다. PDF/A와 암호 보호는 함께 선택할 수 없습니다."));
    }
    if (savePdfA && isDocEncrypted(doc.get()) && securityAction != QLatin1String("decrypt")) {
        fail(trKo("암호로 보호된 PDF는 PDF/A 규격상 암호화가 금지되어 저장할 수 없습니다."));
    }
    ensureEditable(doc.get(), unlocked);

    const QJsonArray ops = req.value(QStringLiteral("operations")).toArray();
    for (const auto& opVal : ops) {
        applyOperation(doc.get(), opVal.toObject());
    }

    if (req.contains(QStringLiteral("spans"))) {
        const auto spans = extractSpans(doc.get(), req.value(QStringLiteral("spans")).toInt(-1));
        QJsonArray texts;
        for (const auto& s : spans) texts.append(s.text);
        return QJsonObject{{QStringLiteral("texts"), texts}};
    }

    const bool inPlace = req.value(QStringLiteral("in_place")).toBool(false);
    const bool removeMetadata = req.value(QStringLiteral("remove_metadata")).toBool(false);
    const bool removeEditingData = req.value(QStringLiteral("remove_editing_data")).toBool(false);
    const QString titleHint = req.value(QStringLiteral("title_hint")).toString(QFileInfo(source).completeBaseName());
    const bool hasAiOpt = req.contains(QStringLiteral("illustrator_compatible")) &&
                          !req.value(QStringLiteral("illustrator_compatible")).isNull();
    const bool aiCompat = hasAiOpt && req.value(QStringLiteral("illustrator_compatible")).toBool();
    const bool removeIllustrator = (hasAiOpt ? aiCompat : !ops.isEmpty()) && hasIllustratorData(doc.get());

    if (savePdfA && inPlace) {
        fail(trKo("PDF/A 저장은 원본을 덮어쓸 수 없습니다. 다른 파일을 지정하세요."));
    }
    if (!securityAction.isEmpty() && inPlace) {
        fail(trKo("암호 설정 또는 해제는 원본을 덮어쓸 수 없습니다. 다른 파일을 지정하세요."));
    }

    if (req.contains(QStringLiteral("rasterize_dpi")) && !req.value(QStringLiteral("rasterize_dpi")).isNull()) {
        if (inPlace) {
            fail(trKo("이미지 PDF 저장은 원본을 덮어쓸 수 없습니다. 다른 파일을 지정하세요."));
        }
        const QString output = req.value(QStringLiteral("output")).toString();
        if (!output.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) || pathsEqual(output, source)) {
            fail(trKo("새 PDF 파일을 지정하세요."));
        }
        pdf_write_options secOpts = defaultWriteOpts(3, true);
        if (!securityAction.isEmpty()) {
            applySecurityWriteOptions(secOpts, securityAction, req);
        }
        exportRasterizedPdf(doc.get(), output, req.value(QStringLiteral("rasterize_dpi")).toInt(kDefaultRasterizeDpi),
                            removeMetadata, savePdfA, titleHint,
                            securityAction.isEmpty() ? nullptr : &secOpts,
                            !securityAction.isEmpty());
        QJsonObject res{
            {QStringLiteral("pages"), mupdf::ll_pdf_count_pages(doc.get())},
            {QStringLiteral("output"), output},
            {QStringLiteral("rasterized"), true},
        };
        if (savePdfA) res.insert(QStringLiteral("pdfa"), QStringLiteral("PDF/A-2b"));
        if (!securityAction.isEmpty()) res.insert(QStringLiteral("encrypted"), securityAction == QLatin1String("encrypt"));
        return res;
    }

    const QString dest = inPlace ? source : req.value(QStringLiteral("output")).toString();
    if (!inPlace && (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) || pathsEqual(dest, source))) {
        fail(trKo("새 PDF 파일을 지정하세요."));
    }

    const int pageCount = mupdf::ll_pdf_count_pages(doc.get());
    stripSaveInformation(doc.get(), removeMetadata, removeEditingData, removeIllustrator);
    QStringList unembeddedAfter;
    if (savePdfA) {
        applyPdfA2bCompliance(doc.get(), removeMetadata ? QString() : titleHint);
        unembeddedAfter = findUnembeddedFonts(doc.get());
    }

    const QString tmp = makeTempSibling(dest, QStringLiteral("tmp"));
    TempFileGuard guard(tmp);
    const std::string utf8Tmp = toUtf8(tmp);
    const bool preserveXrefs = req.value(QStringLiteral("preserve_xrefs")).toBool(false);
    pdf_write_options wopts = defaultWriteOpts((savePdfA && !preserveXrefs) ? 3 : 1, true);
    if (savePdfA) {
        wopts.do_encrypt = PDF_ENCRYPT_NONE;
    } else if (!securityAction.isEmpty()) {
        applySecurityWriteOptions(wopts, securityAction, req);
    }
    mupdf::ll_pdf_save_document(doc.get(), utf8Tmp.c_str(), &wopts);
    // Close source document before replacing destination on Windows.
    doc.reset();
    atomicReplaceFile(tmp, dest);
    guard.keep = true;

    if (inPlace) {
        return QJsonObject{{QStringLiteral("pages"), pageCount}, {QStringLiteral("saved"), source}};
    }
    QJsonObject res{{QStringLiteral("pages"), pageCount}, {QStringLiteral("output"), dest}};
    if (savePdfA) {
        res.insert(QStringLiteral("pdfa"), QStringLiteral("PDF/A-2b"));
        if (!unembeddedAfter.isEmpty()) {
            res.insert(QStringLiteral("unembedded_fonts"), QJsonArray::fromStringList(unembeddedAfter));
        }
    }
    if (!securityAction.isEmpty()) {
        res.insert(QStringLiteral("encrypted"), securityAction == QLatin1String("encrypt"));
    }
    return res;
}

} // namespace leaflet::editor
