#include "editor_pdf_ops.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonValue>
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
        fail(QStringLiteral("파일 교체에 실패했습니다 (Win32 error %1).").arg(err));
    }
}

void writeBytesAtomic(const QByteArray& bytes, const QString& destPath) {
    const QString tmp = makeTempSibling(destPath, QStringLiteral("tmp"));
    TempFileGuard guard(tmp);
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fail(QStringLiteral("임시 파일을 열 수 없습니다: %1").arg(f.errorString()));
    }
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        fail(QStringLiteral("파일 쓰기에 실패했습니다: %1").arg(f.errorString()));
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

pdf_write_options defaultWriteOpts(int garbage = 3, bool deflate = true) {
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

void ensureEditable(pdf_document* doc) {
    if (isDocEncrypted(doc)) {
        fail(QStringLiteral("암호화된 문서는 현재 편집할 수 없습니다."));
    }
    if (!mupdf::ll_pdf_has_permission(doc, FZ_PERMISSION_EDIT)) {
        fail(QStringLiteral("This PDF does not permit document changes."));
    }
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

void wrapExistingContentsWithSaveRestore(pdf_document* doc, pdf_obj* pageObj, const QByteArray& prefix, const QByteArray& suffix) {
    pdf_obj* contents = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
    if (!contents) return;

    auto wrapStreamRef = [&](pdf_obj* ref) {
        if (!ref || !mupdf::ll_pdf_is_indirect(ref)) return;
        BufGuard oldBuf(mupdf::ll_pdf_load_stream(ref));
        unsigned char* raw = nullptr;
        const size_t oldLen = mupdf::ll_fz_buffer_storage(oldBuf.get(), &raw);
        BufGuard newBuf(mupdf::ll_fz_new_buffer(oldLen + static_cast<size_t>(prefix.size() + suffix.size())));
        mupdf::ll_fz_append_data(newBuf.get(), prefix.constData(), static_cast<size_t>(prefix.size()));
        if (raw && oldLen > 0) {
            mupdf::ll_fz_append_data(newBuf.get(), raw, oldLen);
        }
        mupdf::ll_fz_append_data(newBuf.get(), suffix.constData(), static_cast<size_t>(suffix.size()));
        mupdf::ll_pdf_update_stream(doc, ref, newBuf.get(), 0);
    };

    if (mupdf::ll_pdf_is_array(contents)) {
        const int n = mupdf::ll_pdf_array_len(contents);
        for (int i = 0; i < n; ++i) {
            wrapStreamRef(mupdf::ll_pdf_array_get(contents, i));
        }
    } else if (mupdf::ll_pdf_is_indirect(contents)) {
        wrapStreamRef(contents);
    }
}

void appendOverlayStream(pdf_document* doc, pdf_obj* pageObj, const QByteArray& data) {
    // Wrap existing streams in q/Q once so prior state changes do not bleed into overlays.
    BufGuard buf(mupdf::ll_fz_new_buffer(static_cast<size_t>(data.size()) + 16));
    const QByteArray wrapped = "q\n" + data + "\nQ\n";
    mupdf::ll_fz_append_data(buf.get(), wrapped.constData(), static_cast<size_t>(wrapped.size()));

    ObjGuard dict(mupdf::ll_pdf_new_dict(doc, 1));
    ObjGuard streamRef(mupdf::ll_pdf_add_stream(doc, buf.get(), dict.get(), 0));

    pdf_obj* contents = mupdf::ll_pdf_dict_gets(pageObj, "Contents");
    if (!contents) {
        mupdf::ll_pdf_dict_puts(pageObj, "Contents", streamRef.get());
    } else if (mupdf::ll_pdf_is_array(contents)) {
        // Ensure existing contents are isolated if not already wrapped by us.
        wrapExistingContentsWithSaveRestore(doc, pageObj, "q\n", "\nQ\n");
        mupdf::ll_pdf_array_push(contents, streamRef.get());
    } else {
        wrapExistingContentsWithSaveRestore(doc, pageObj, "q\n", "\nQ\n");
        ObjGuard arr(mupdf::ll_pdf_new_array(doc, 2));
        mupdf::ll_pdf_array_push(arr.get(), contents);
        mupdf::ll_pdf_array_push(arr.get(), streamRef.get());
        mupdf::ll_pdf_dict_puts(pageObj, "Contents", arr.get());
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
        fail(QStringLiteral("페이지 범위를 확인하세요."));
    }
}

std::vector<int> parsePageArray(const QJsonValue& val, int pageCount) {
    std::vector<int> pages;
    for (const auto& item : val.toArray()) {
        const int p = item.toInt(-1);
        if (p < 0 || p >= pageCount) {
            fail(QStringLiteral("페이지 범위를 확인하세요."));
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
    if (!root) fail(QStringLiteral("PDF Catalog를 찾을 수 없습니다."));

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

void exportRasterizedPdf(pdf_document* src, const QString& destPath, int dpi, bool removeMetadata) {
    if (isDocEncrypted(src)) {
        fail(QStringLiteral("Password-protected PDFs cannot be saved as images because their security settings must be preserved."));
    }
    if (dpi < 72 || dpi > 600) {
        fail(QStringLiteral("Image resolution must be between 72 and 600 DPI."));
    }
    const int pageCount = mupdf::ll_pdf_count_pages(src);
    if (pageCount < 1) {
        fail(QStringLiteral("Cannot save an empty PDF as images."));
    }

    DocGuard out(mupdf::ll_pdf_create_document());
    for (int i = 0; i < pageCount; ++i) {
        PageGuard page(mupdf::ll_pdf_load_page(src, i));
        const fz_rect rect = mupdf::ll_pdf_bound_page(page.get(), FZ_CROP_BOX);
        const double w = std::max(1.0, static_cast<double>(rect.x1 - rect.x0));
        const double h = std::max(1.0, static_cast<double>(rect.y1 - rect.y0));
        double scale = std::min({
            static_cast<double>(dpi) / 72.0,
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

    savePdfAtomic(out.get(), destPath, defaultWriteOpts(3, true));
}

// --- Page range parsing (exact port of pdfeditor/page_ranges.py) ------------

std::vector<std::vector<int>> parsePageGroups(const QString& text, int pageCount) {
    if (pageCount < 1) fail(QStringLiteral("분리할 페이지가 없습니다."));
    const QString value = text.trimmed();
    if (value == QStringLiteral("*")) {
        std::vector<std::vector<int>> all;
        all.reserve(pageCount);
        for (int i = 0; i < pageCount; ++i) all.push_back({i});
        return all;
    }
    if (value.isEmpty()) fail(QStringLiteral("페이지 범위를 입력하세요."));

    const QRegularExpression re(QStringLiteral(R"(^(\d+)(?:\s*-\s*(\d+))?$)"));
    const QStringList groupTexts = value.split(QLatin1Char(';'));
    std::vector<std::vector<int>> groups;
    for (int g = 0; g < groupTexts.size(); ++g) {
        const QString gt = groupTexts[g].trimmed();
        if (gt.isEmpty()) {
            fail(QStringLiteral("%1번째 출력 범위가 비어 있습니다.").arg(g + 1));
        }
        std::vector<int> pages;
        QSet<int> seen;
        for (const QString& rawTok : gt.split(QLatin1Char(','))) {
            const QString tok = rawTok.trimmed();
            const auto m = re.match(tok);
            if (!m.hasMatch()) {
                fail(QStringLiteral("올바르지 않은 페이지 범위: %1").arg(tok.isEmpty() ? QStringLiteral("(빈 값)") : tok));
            }
            const int start = m.captured(1).toInt();
            const int end = m.captured(2).isEmpty() ? start : m.captured(2).toInt();
            if (start > end) {
                fail(QStringLiteral("페이지 범위의 시작이 끝보다 큽니다: %1").arg(tok));
            }
            if (start < 1 || end > pageCount) {
                fail(QStringLiteral("페이지 범위는 1-%1 사이여야 합니다: %2").arg(pageCount).arg(tok));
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
    if (indices.empty()) fail(QStringLiteral("페이지 그룹이 비어 있습니다."));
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
    if (pages.empty()) fail(QStringLiteral("추출할 페이지가 없습니다."));
    const int total = mupdf::ll_pdf_count_pages(src);
    DocGuard out(mupdf::ll_pdf_create_document());
    GraftMapGuard gmap(mupdf::ll_pdf_new_graft_map(out.get()));
    for (const int idx : pages) {
        if (idx < 0 || idx >= total) fail(QStringLiteral("페이지 범위를 확인하세요."));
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
        fail(QStringLiteral("페이지 순서는 모든 페이지를 정확히 한 번 포함해야 합니다."));
    }
    mupdf::ll_pdf_rearrange_pages(doc, n, order.data(), PDF_CLEAN_STRUCTURE_KEEP);
}

void deletePages(pdf_document* doc, std::vector<int> pages) {
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    std::reverse(pages.begin(), pages.end());
    const int n = mupdf::ll_pdf_count_pages(doc);
    if (n - static_cast<int>(pages.size()) < 1) {
        fail(QStringLiteral("문서에는 최소 한 페이지가 남아 있어야 합니다."));
    }
    for (const int p : pages) {
        if (p < 0 || p >= n) fail(QStringLiteral("페이지 범위를 확인하세요."));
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

void cropPages(pdf_document* doc, const std::vector<int>& pages, double f0, double f1, double f2, double f3) {
    if (!(0.0 <= f0 && f0 < f2 && f2 <= 1.0 && 0.0 <= f1 && f1 < f3 && f3 <= 1.0)) {
        fail(QStringLiteral("Invalid crop rectangle."));
    }
    const int n = mupdf::ll_pdf_count_pages(doc);
    std::set<int> uniq(pages.begin(), pages.end());
    if (uniq.empty() || *uniq.begin() < 0 || *uniq.rbegin() >= n) {
        fail(QStringLiteral("Invalid page selection."));
    }
    for (const int idx : uniq) {
        PageGuard page(mupdf::ll_pdf_load_page(doc, idx));
        fz_rect disp{};
        const fz_matrix inv = displayToPdfMatrix(page.get(), &disp);
        const float w = disp.x1 - disp.x0;
        const float h = disp.y1 - disp.y0;
        const fz_rect selected{
            disp.x0 + static_cast<float>(f0) * w,
            disp.y0 + static_cast<float>(f1) * h,
            disp.x0 + static_cast<float>(f2) * w,
            disp.y0 + static_cast<float>(f3) * h,
        };
        fz_rect cropPdf = xformRect(selected, inv);
        if (cropPdf.x0 > cropPdf.x1) std::swap(cropPdf.x0, cropPdf.x1);
        if (cropPdf.y0 > cropPdf.y1) std::swap(cropPdf.y0, cropPdf.y1);
        if ((cropPdf.x1 - cropPdf.x0) < 1.0f || (cropPdf.y1 - cropPdf.y0) < 1.0f) {
            fail(QStringLiteral("The crop area is too small."));
        }
        setPageBox(mupdf::ll_pdf_lookup_page_obj(doc, idx), "CropBox", cropPdf);
    }
}

void setPageBleed(pdf_document* doc, int pageIndex, double left, double top, double right, double bottom) {
    validatePageIndex(doc, pageIndex);
    if (left < 0 || top < 0 || right < 0 || bottom < 0) fail(QStringLiteral("Invalid bleed margins."));
    if (left > 720 || top > 720 || right > 720 || bottom > 720) fail(QStringLiteral("Bleed margins are too large."));
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_rect r = mupdf::ll_pdf_bound_page(page.get(), FZ_CROP_BOX);
    const double w = r.x1 - r.x0;
    const double h = r.y1 - r.y0;
    if (w < 1.0 || h < 1.0) fail(QStringLiteral("Invalid page size."));
    page.reset();

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    if (std::fabs(left) > 1e-9 || std::fabs(bottom) > 1e-9) {
        const QByteArray prefix = "q 1 0 0 1 " + formatDouble(left) + " " + formatDouble(bottom) + " cm\n";
        wrapExistingContentsWithSaveRestore(doc, pageObj, prefix, "\nQ");
    }
    const fz_rect media{0.0f, 0.0f, static_cast<float>(w + left + right), static_cast<float>(h + top + bottom)};
    const fz_rect trim{static_cast<float>(left), static_cast<float>(bottom),
                       static_cast<float>(left + w), static_cast<float>(bottom + h)};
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
    if (pages.empty()) fail(QStringLiteral("Invalid page range"));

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
        fail(QStringLiteral("Unknown guide position"));
    }
    if (!std::isfinite(offset) || offset < 0 || !std::isfinite(inset) || inset < 0) {
        fail(QStringLiteral("Invalid guide distance"));
    }
    if (!std::isfinite(lineWidth) || lineWidth < 0.1 || lineWidth > 10.0 ||
        !std::isfinite(gray) || gray < 0.0 || gray > 1.0) {
        fail(QStringLiteral("Invalid guide style"));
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
            fail(QStringLiteral("안내선이 페이지 안에 들어오도록 위치와 끝 여백을 조절하세요. / Guide must fit inside the page."));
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
    if (text.isEmpty() || pages.empty()) fail(QStringLiteral("Invalid watermark selection."));
    if (fontSize < 4.0 || fontSize > 240.0 || opacity < 0.01 || opacity > 1.0) {
        fail(QStringLiteral("Invalid watermark appearance."));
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

void drawTextOverlay(pdf_document* doc, int pageIndex, fz_point dispOrigin, const QString& text,
                     double fontSize, double r, double g, double b, double horizScale = 1.0, bool invisible = false) {
    if (text.isEmpty()) return;
    validatePageIndex(doc, pageIndex);
    PageGuard page(mupdf::ll_pdf_load_page(doc, pageIndex));
    const fz_matrix inv = displayToPdfMatrix(page.get());
    page.reset();

    pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, pageIndex);
    const bool useCjk = !isAsciiOnly(text);
    const QByteArray fontRes = ensurePageFont(doc, pageObj, useCjk);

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
    stream += encodeTextForFont(text, useCjk) + " Tj\nET\n";
    appendOverlayStream(doc, pageObj, stream);
}

void insertOcrText(pdf_document* doc, int pageIndex, const QJsonArray& items) {
    validatePageIndex(doc, pageIndex);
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
        drawTextOverlay(doc, pageIndex, {static_cast<float>(x0), static_cast<float>(baseline)},
                        text, fontSize, 0.0, 0.0, 0.0, scale, true);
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
        const QRegularExpression tfRe(QStringLiteral(R"(/[^\s]+\s+([0-9]+(?:\.[0-9]+)?)\s+Tf\s*(.*))"));
        const auto m = tfRe.match(existingDa);
        if (m.hasMatch()) {
            sizeStr = m.captured(1);
            const QString tail = m.captured(2).trimmed();
            if (!tail.isEmpty()) colorStr = tail;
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
    for (pdf_annot* w = mupdf::ll_pdf_first_widget(page.get()); w; w = mupdf::ll_pdf_next_widget(w)) {
        pdf_obj* wObj = mupdf::ll_pdf_annot_obj(w);
        const int xref = wObj ? mupdf::ll_pdf_to_num(wObj) : 0;
        if (targetXref > 0 && xref == targetXref) {
            target = w;
            break;
        }
        if (targetXref <= 0 && !targetName.isEmpty() && wObj) {
            const QString wName = QString::fromStdString(mupdf::ll_pdf_load_field_name2(wObj));
            if (wName == targetName) {
                target = w;
                break;
            }
        }
    }
    if (!target) {
        fail(QStringLiteral("양식 필드를 찾을 수 없습니다."));
    }
    const int flags = mupdf::ll_pdf_annot_field_flags(target);
    if (mupdf::ll_pdf_widget_is_readonly(target) || (flags & PDF_FIELD_IS_READ_ONLY)) {
        fail(QStringLiteral("읽기 전용 양식 필드는 수정할 수 없습니다."));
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
    } else {
        fail(QStringLiteral("이 양식 필드 유형은 직접 입력을 지원하지 않습니다."));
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
    fail(QStringLiteral("이미지 리소스 이름을 할당할 수 없습니다."));
}

void stampImageOverlay(pdf_document* doc, const QJsonObject& op) {
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);
    const QJsonArray rectArr = op.value(QStringLiteral("rect")).toArray();
    if (rectArr.size() < 4) {
        fail(QStringLiteral("서명/도장 배치 영역이 올바르지 않습니다."));
    }
    const double x0 = rectArr[0].toDouble();
    const double y0 = rectArr[1].toDouble();
    const double x1 = rectArr[2].toDouble();
    const double y1 = rectArr[3].toDouble();
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1) ||
        x1 <= x0 + 1.0 || y1 <= y0 + 1.0) {
        fail(QStringLiteral("서명/도장 배치 영역이 너무 작거나 올바르지 않습니다."));
    }
    const double opacity = qBound(0.05, op.value(QStringLiteral("opacity")).toDouble(1.0), 1.0);

    QImage img;
    const QString b64 = op.value(QStringLiteral("image_base64")).toString();
    if (!b64.isEmpty()) {
        const QByteArray raw = QByteArray::fromBase64(b64.toLatin1());
        if (!img.loadFromData(raw)) {
            fail(QStringLiteral("서명/도장 이미지 데이터를 읽을 수 없습니다."));
        }
    } else {
        const QString imgPath = op.value(QStringLiteral("image_path")).toString();
        if (imgPath.isEmpty() || !img.load(imgPath)) {
            fail(QStringLiteral("서명/도장 이미지 파일을 열 수 없습니다."));
        }
    }
    if (img.isNull() || img.width() < 1 || img.height() < 1) {
        fail(QStringLiteral("서명/도장 이미지가 비어 있습니다."));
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
            fail(QStringLiteral("서명/도장 이미지를 PNG로 변환할 수 없습니다."));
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

void applyOperation(pdf_document* doc, const QJsonObject& op) {
    const QString action = op.value(QStringLiteral("action")).toString();
    const int pageCount = mupdf::ll_pdf_count_pages(doc);

    if (action == QLatin1String("rename_bookmark")) {
        auto toc = loadToc(doc);
        const int idx = op.value(QStringLiteral("index")).toInt(-1);
        const QString title = op.value(QStringLiteral("title")).toString().trimmed();
        if (idx < 0 || idx >= static_cast<int>(toc.size())) fail(QStringLiteral("Invalid bookmark."));
        if (title.isEmpty()) fail(QStringLiteral("A bookmark needs a title."));
        toc[idx].title = title;
        saveToc(doc, toc);
        return;
    }
    if (action == QLatin1String("delete_bookmark")) {
        auto toc = loadToc(doc);
        const int idx = op.value(QStringLiteral("index")).toInt(-1);
        if (idx < 0 || idx >= static_cast<int>(toc.size())) fail(QStringLiteral("Invalid bookmark."));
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
                    fail(QStringLiteral("Invalid bookmark order."));
                }
                pairs.emplace_back(existing[oldIdx].level, oldIdx);
            }
        }
        std::vector<int> indices;
        for (const auto& p : pairs) indices.push_back(p.second);
        std::sort(indices.begin(), indices.end());
        std::vector<int> expected(existing.size());
        std::iota(expected.begin(), expected.end(), 0);
        if (indices != expected) fail(QStringLiteral("Invalid bookmark order."));
        std::vector<TocEntry> next;
        int prevLvl = 0;
        for (const auto& p : pairs) {
            if (p.first < 1 || p.first > prevLvl + 1) fail(QStringLiteral("Invalid bookmark hierarchy."));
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
            if (a.size() < 3) fail(QStringLiteral("Invalid bookmark outline."));
            const int lvl = a[0].toInt();
            const QString title = a[1].toString().trimmed();
            const int pno = a[2].toInt();
            if (title.isEmpty() || pno < 1 || pno > pageCount || lvl < 1 || lvl > prevLvl + 1) {
                fail(QStringLiteral("Invalid bookmark outline."));
            }
            next.push_back({lvl, title, pno});
            prevLvl = lvl;
        }
        if (next.empty()) fail(QStringLiteral("The bookmark outline is empty."));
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
    if (action == QLatin1String("crop_pages")) {
        const auto pages = parsePageArray(op.value(QStringLiteral("pages")), pageCount);
        const auto fr = op.value(QStringLiteral("fractions")).toArray();
        if (fr.size() < 4) fail(QStringLiteral("Invalid crop rectangle."));
        cropPages(doc, pages, fr[0].toDouble(), fr[1].toDouble(), fr[2].toDouble(), fr[3].toDouble());
        return;
    }
    if (action == QLatin1String("canvas_size")) {
        const double w = op.value(QStringLiteral("width")).toDouble();
        const double h = op.value(QStringLiteral("height")).toDouble();
        if (w < 1.0 || h < 1.0) fail(QStringLiteral("Invalid canvas size."));
        if (w > 20000.0 || h > 20000.0) fail(QStringLiteral("The canvas size is too large."));
        const fz_rect r{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)};
        for (const int p : parsePageArray(op.value(QStringLiteral("pages")), pageCount)) {
            pdf_obj* pageObj = mupdf::ll_pdf_lookup_page_obj(doc, p);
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

    // Per-page actions
    const int pageIdx = op.value(QStringLiteral("page")).toInt(-1);
    validatePageIndex(doc, pageIdx);

    if (action == QLatin1String("rotate")) {
        rotatePage(doc, pageIdx, op.value(QStringLiteral("degrees")).toInt());
    } else if (action == QLatin1String("move")) {
        const int target = op.value(QStringLiteral("target")).toInt(-1);
        if (target < 0 || target >= pageCount) fail(QStringLiteral("이동할 페이지 범위를 확인하세요."));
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
        if (isDocEncrypted(other.get())) fail(QStringLiteral("암호화된 문서는 삽입할 수 없습니다."));
        const int otherCount = mupdf::ll_pdf_count_pages(other.get());
        GraftMapGuard gmap(mupdf::ll_pdf_new_graft_map(doc));
        for (int i = 0; i < otherCount; ++i) {
            mupdf::ll_pdf_graft_mapped_page(gmap.get(), pageIdx + 1 + i, other.get(), i);
        }
    } else if (action == QLatin1String("ocr")) {
        insertOcrText(doc, pageIdx, op.value(QStringLiteral("items")).toArray());
    } else if (action == QLatin1String("highlight")) {
        const QJsonArray rects = op.value(QStringLiteral("rects")).toArray();
        if (rects.isEmpty()) fail(QStringLiteral("하이라이트 영역을 지정하세요."));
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
        if (quads.empty()) fail(QStringLiteral("하이라이트 영역을 지정하세요."));
        pdf_annot* annot = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_HIGHLIGHT);
        mupdf::ll_pdf_set_annot_quad_points(annot, static_cast<int>(quads.size()), quads.data());
        const float yellow[3] = {1.0f, 1.0f, 0.0f};
        mupdf::ll_pdf_set_annot_color(annot, 3, yellow);
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("note")) {
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        // pdf_set_annot_rect expects doc (display) coordinates directly.
        const float x = static_cast<float>(op.value(QStringLiteral("x")).toDouble());
        const float y = static_cast<float>(op.value(QStringLiteral("y")).toDouble());
        pdf_annot* annot = mupdf::ll_pdf_create_annot(page.get(), PDF_ANNOT_TEXT);
        mupdf::ll_pdf_set_annot_rect(annot, {x, y, x + 24.0f, y + 24.0f});
        const std::string textUtf8 = toUtf8(op.value(QStringLiteral("text")).toString());
        mupdf::ll_pdf_set_annot_contents(annot, textUtf8.c_str());
        mupdf::ll_pdf_update_annot(annot);
    } else if (action == QLatin1String("edit_note")) {
        const int targetXref = op.value(QStringLiteral("xref")).toInt(-1);
        const std::string textUtf8 = toUtf8(op.value(QStringLiteral("text")).toString());
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        for (pdf_annot* a = mupdf::ll_pdf_first_annot(page.get()); a; a = mupdf::ll_pdf_next_annot(a)) {
            if (mupdf::ll_pdf_to_num(mupdf::ll_pdf_annot_obj(a)) == targetXref) {
                mupdf::ll_pdf_set_annot_contents(a, textUtf8.c_str());
                mupdf::ll_pdf_update_annot(a);
                break;
            }
        }
    } else if (action == QLatin1String("delete_annot")) {
        const int targetXref = op.value(QStringLiteral("xref")).toInt(-1);
        PageGuard page(mupdf::ll_pdf_load_page(doc, pageIdx));
        for (pdf_annot* a = mupdf::ll_pdf_first_annot(page.get()); a; a = mupdf::ll_pdf_next_annot(a)) {
            if (mupdf::ll_pdf_to_num(mupdf::ll_pdf_annot_obj(a)) == targetXref) {
                mupdf::ll_pdf_delete_annot(page.get(), a);
                break;
            }
        }
    } else if (action == QLatin1String("text")) {
        const float x = static_cast<float>(op.value(QStringLiteral("x")).toDouble());
        const float y = static_cast<float>(op.value(QStringLiteral("y")).toDouble());
        const QString text = op.value(QStringLiteral("text")).toString();
        const double size = op.value(QStringLiteral("size")).toDouble(11.0);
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
        drawTextOverlay(doc, pageIdx, {x, y}, text, size, 0.0, 0.0, 0.0);
    } else if (action == QLatin1String("replace")) {
        const auto spans = extractSpans(doc, pageIdx);
        const int idx = op.value(QStringLiteral("index")).toInt(-1);
        if (idx < 0 || idx >= static_cast<int>(spans.size())) {
            fail(QStringLiteral("원본 텍스트 인덱스가 올바르지 않습니다."));
        }
        const auto& sp = spans[idx];
        if (sp.text != op.value(QStringLiteral("original")).toString()) {
            fail(QStringLiteral("원본 텍스트가 변경되었습니다."));
        }
        const QString newText = op.value(QStringLiteral("text")).toString();
        double size = op.contains(QStringLiteral("size")) ? op.value(QStringLiteral("size")).toDouble(sp.size) : sp.size;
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
            const double measured = measureTextWidth(newText, size, useCjk);
            if (maxW > 0.0 && measured > maxW) {
                size = std::max(4.0, size * maxW / measured);
            }
            drawTextOverlay(doc, pageIdx, sp.origin, newText, size, fg[0], fg[1], fg[2]);
        }
    } else if (action == QLatin1String("bookmark")) {
        const QString title = op.value(QStringLiteral("text")).toString().trimmed();
        if (title.isEmpty()) fail(QStringLiteral("Invalid bookmark."));
        auto toc = loadToc(doc);
        toc.push_back({1, title, pageIdx + 1});
        saveToc(doc, toc);
    } else if (action == QLatin1String("watermark")) {
        addWatermark(doc, {pageIdx}, op.value(QStringLiteral("text")).toString(), 42.0, 0.2, -35.0);
    } else if (action == QLatin1String("crop")) {
        const auto fr = op.value(QStringLiteral("fractions")).toArray();
        if (fr.size() < 4) fail(QStringLiteral("Invalid crop rectangle."));
        cropPages(doc, {pageIdx}, fr[0].toDouble(), fr[1].toDouble(), fr[2].toDouble(), fr[3].toDouble());
    } else {
        fail(QStringLiteral("지원하지 않는 편집 작업입니다."));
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
            fail(QStringLiteral("Unknown PDF compression preset: %1").arg(preset));
        }

        const qint64 beforeBytes = QFileInfo(source).size();
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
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
        if (files.size() < 2) fail(QStringLiteral("병합할 PDF 파일을 2개 이상 선택하세요."));
        const QString output = req.value(QStringLiteral("output")).toString();
        DocGuard merged(mupdf::ll_pdf_create_document());
        for (const auto& fv : files) {
            const std::string utf8 = toUtf8(fv.toString());
            DocGuard src(mupdf::ll_pdf_open_document(utf8.c_str()));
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
        const auto pages = parsePageArray(req.value(QStringLiteral("pages")), mupdf::ll_pdf_count_pages(doc.get()));
        if (pages.empty()) fail(QStringLiteral("추출할 페이지를 선택하세요."));
        extractPagesAtomic(doc.get(), pages, output);
        return QJsonObject{{QStringLiteral("output"), output}, {QStringLiteral("pages"), static_cast<int>(pages.size())}};
    }

    if (tool == QLatin1String("pdf_to_images")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const QString outDir = req.value(QStringLiteral("output_dir")).toString();
        QDir().mkpath(outDir);
        const QString fmt = req.value(QStringLiteral("format")).toString(QStringLiteral("png")).toLower();
        if (fmt != QLatin1String("png") && fmt != QLatin1String("jpeg")) {
            fail(QStringLiteral("Unsupported image format."));
        }
        const int dpi = req.value(QStringLiteral("dpi")).toInt(200);
        if (dpi < 72 || dpi > 600) fail(QStringLiteral("Invalid image export options."));
        const QString ext = (fmt == QLatin1String("jpeg")) ? QStringLiteral("jpg") : fmt;

        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        const int pageCount = mupdf::ll_pdf_count_pages(doc.get());
        std::vector<int> pages;
        if (req.contains(QStringLiteral("pages")) && req.value(QStringLiteral("pages")).isArray() &&
            !req.value(QStringLiteral("pages")).toArray().isEmpty()) {
            pages = parsePageArray(req.value(QStringLiteral("pages")), pageCount);
        } else {
            pages.resize(static_cast<size_t>(pageCount));
            std::iota(pages.begin(), pages.end(), 0);
        }

        const QString stem = QFileInfo(source).completeBaseName();
        const float zoom = static_cast<float>(dpi) / 72.0f;
        QJsonArray created;
        for (const int p : pages) {
            PageGuard page(mupdf::ll_pdf_load_page(doc.get(), p));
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

    if (tool == QLatin1String("images_to_pdf")) {
        const QJsonArray files = req.value(QStringLiteral("files")).toArray();
        if (files.isEmpty()) fail(QStringLiteral("변환할 이미지가 없습니다."));
        const QString output = req.value(QStringLiteral("output")).toString();
        static const QStringList kAllowed = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                             QStringLiteral("bmp"), QStringLiteral("tif"), QStringLiteral("tiff")};
        DocGuard doc(mupdf::ll_pdf_create_document());
        for (const auto& fv : files) {
            const QString path = fv.toString();
            const QString ext = QFileInfo(path).suffix().toLower();
            if (!kAllowed.contains(ext)) {
                fail(QStringLiteral("지원하지 않는 이미지 형식이 있습니다."));
            }
            ImageGuard img;
            if (ext == QLatin1String("png") || ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) {
                const std::string utf8 = toUtf8(path);
                img.reset(mupdf::ll_fz_new_image_from_file(utf8.c_str()));
            } else {
                QImage qi(path);
                if (qi.isNull()) fail(QStringLiteral("이미지를 열 수 없습니다: %1").arg(path));
                QByteArray pngBytes;
                QBuffer qbuf(&pngBytes);
                qbuf.open(QIODevice::WriteOnly);
                if (!qi.save(&qbuf, "PNG")) fail(QStringLiteral("이미지 변환에 실패했습니다: %1").arg(path));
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
        if (count < 1) fail(QStringLiteral("이미지에서 PDF 페이지를 만들지 못했습니다."));
        savePdfAtomic(doc.get(), output, defaultWriteOpts(3, true));
        return QJsonObject{{QStringLiteral("output"), output}, {QStringLiteral("pages"), count}};
    }

    if (tool == QLatin1String("inspect_widgets")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const int targetPage = req.value(QStringLiteral("page")).toInt(-1);
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
        if (isDocEncrypted(doc.get())) {
            return QJsonObject{
                {QStringLiteral("widgets"), QJsonArray{}},
                {QStringLiteral("has_widgets"), false},
                {QStringLiteral("editable"), false},
                {QStringLiteral("encrypted"), true},
            };
        }
        const bool editable = mupdf::ll_pdf_has_permission(doc.get(), FZ_PERMISSION_EDIT) != 0;
        const QJsonArray ops = req.value(QStringLiteral("operations")).toArray();
        if (!ops.isEmpty()) {
            ensureEditable(doc.get());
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
        };
    }

    if (tool == QLatin1String("inspect_spans")) {
        const QString source = req.value(QStringLiteral("source")).toString();
        const int pageIdx = req.value(QStringLiteral("page")).toInt(-1);
        const std::string utf8Src = toUtf8(source);
        DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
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
            });
        }
        return QJsonObject{{QStringLiteral("spans"), arr}};
    }

    fail(QStringLiteral("지원하지 않는 도구 작업입니다: %1").arg(tool));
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
    if (errorOut) *errorOut = QStringLiteral("mupdfcpp64.dll을 찾을 수 없습니다.");
    return false;
}

QJsonObject executeRequest(const QJsonObject& req) {
    const QString tool = req.value(QStringLiteral("tool")).toString();
    if (!tool.isEmpty()) {
        return executeTool(tool, req);
    }

    const QString source = req.value(QStringLiteral("source")).toString();
    if (source.isEmpty()) fail(QStringLiteral("원본 파일 경로가 없습니다."));
    const std::string utf8Src = toUtf8(source);
    DocGuard doc(mupdf::ll_pdf_open_document(utf8Src.c_str()));
    ensureEditable(doc.get());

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
    const bool hasAiOpt = req.contains(QStringLiteral("illustrator_compatible")) &&
                          !req.value(QStringLiteral("illustrator_compatible")).isNull();
    const bool aiCompat = hasAiOpt && req.value(QStringLiteral("illustrator_compatible")).toBool();
    const bool removeIllustrator = (hasAiOpt ? aiCompat : !ops.isEmpty()) && hasIllustratorData(doc.get());

    if (req.contains(QStringLiteral("rasterize_dpi")) && !req.value(QStringLiteral("rasterize_dpi")).isNull()) {
        if (inPlace) {
            fail(QStringLiteral("이미지 PDF 저장은 원본을 덮어쓸 수 없습니다. 다른 파일을 지정하세요."));
        }
        const QString output = req.value(QStringLiteral("output")).toString();
        if (!output.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) || pathsEqual(output, source)) {
            fail(QStringLiteral("새 PDF 파일을 지정하세요."));
        }
        exportRasterizedPdf(doc.get(), output, req.value(QStringLiteral("rasterize_dpi")).toInt(kDefaultRasterizeDpi),
                            removeMetadata);
        return QJsonObject{
            {QStringLiteral("pages"), mupdf::ll_pdf_count_pages(doc.get())},
            {QStringLiteral("output"), output},
            {QStringLiteral("rasterized"), true},
        };
    }

    const QString dest = inPlace ? source : req.value(QStringLiteral("output")).toString();
    if (!inPlace && (!dest.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive) || pathsEqual(dest, source))) {
        fail(QStringLiteral("새 PDF 파일을 지정하세요."));
    }

    const int pageCount = mupdf::ll_pdf_count_pages(doc.get());
    stripSaveInformation(doc.get(), removeMetadata, removeEditingData, removeIllustrator);

    const QString tmp = makeTempSibling(dest, QStringLiteral("tmp"));
    TempFileGuard guard(tmp);
    const std::string utf8Tmp = toUtf8(tmp);
    const pdf_write_options wopts = defaultWriteOpts(3, true);
    mupdf::ll_pdf_save_document(doc.get(), utf8Tmp.c_str(), &wopts);
    // Close source document before replacing destination on Windows.
    doc.reset();
    atomicReplaceFile(tmp, dest);
    guard.keep = true;

    if (inPlace) {
        return QJsonObject{{QStringLiteral("pages"), pageCount}, {QStringLiteral("saved"), source}};
    }
    return QJsonObject{{QStringLiteral("pages"), pageCount}, {QStringLiteral("output"), dest}};
}

} // namespace leaflet::editor
