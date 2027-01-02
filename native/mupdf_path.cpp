// Built against the exact headers/import library shipped with PyMuPDF.
#pragma warning(push)
#pragma warning(disable: 4100 4611) // Warnings in upstream inline headers only.
#include "mupdf/functions.h"
#pragma warning(pop)
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <new>

struct Result { std::vector<unsigned char> bytes; size_t count=0; bool failed=false; };
static void append(void* opaque, unsigned char tag, const float* coordinates, size_t count) noexcept {
    auto& result=*static_cast<Result*>(opaque);
    if (result.failed) return;
    try {
        if (result.bytes.size()+1+count*8 > 16*1024*1024) { result.failed=true; return; }
        result.bytes.push_back(tag);
        for(size_t i=0;i<count;++i) {
            double number=coordinates[i]; unsigned char bytes[8];
            std::memcpy(bytes,&number,8);
            result.bytes.insert(result.bytes.end(),bytes,bytes+8);
        }
        ++result.count;
    } catch (...) { result.failed=true; }
}
static void move(fz_context*,void* arg,float x,float y) {float v[]={x,y};append(arg,1,v,2);}
static void line(fz_context*,void* arg,float x,float y) {float v[]={x,y};append(arg,2,v,2);}
static void cubic(fz_context*,void* arg,float a,float b,float c,float d,float e,float f) {
    float v[]={a,b,c,d,e,f};append(arg,3,v,6);
}
static void close(fz_context*,void* arg) {append(arg,4,nullptr,0);}
extern "C" __declspec(dllexport) const char* leaflet_path_version() {return FZ_VERSION;}
extern "C" __declspec(dllexport) void leaflet_path_drop(Result* result) {delete result;}
extern "C" __declspec(dllexport) Result* leaflet_path_walk(const fz_path* path,
    const unsigned char** data,size_t* size,size_t* count) noexcept {
    if(!path || !data || !size || !count) return nullptr;
    Result* result=nullptr;
    try {
        result=new Result();
        const fz_path_walker walker={move,line,cubic,close,nullptr,nullptr,nullptr,nullptr};
        mupdf::ll_fz_walk_path(path,&walker,result);
        if(result->failed) {delete result;return nullptr;}
        *data=result->bytes.data(); *size=result->bytes.size(); *count=result->count;
        return result;
    } catch (...) {delete result;return nullptr;}
}

extern "C" __declspec(dllexport) Result* leaflet_text_scan(const fz_text* text,
    const float* matrix, const unsigned char** data,size_t* size,size_t* count) noexcept {
    if(!text || !matrix || !data || !size || !count) return nullptr;
    Result* result=nullptr;
    try {
        result=new Result();
        const fz_matrix page={matrix[0],matrix[1],matrix[2],matrix[3],matrix[4],matrix[5]};
        for(auto* span=text->head;span;span=span->next) {
            for(int index=0;index<span->len;++index) {
                const auto& item=span->items[index];
                if(item.gid==-1) continue;
                // Preserve Python's cmap/invisible-codepoint recovery path.
                if(item.gid<0 || result->bytes.size()+40 > 16*1024*1024) {
                    delete result;return nullptr;
                }
                fz_matrix local=span->trm;local.e=item.x;local.f=item.y;
                const fz_matrix transformed=mupdf::ll_fz_concat(local,page);
                static_assert(sizeof(fz_matrix)==24,"matrix record ABI");
                const uint64_t font=reinterpret_cast<uintptr_t>(span->font);
                const int32_t gid=item.gid,ucs=item.ucs;
                const auto add=[&](const void* pointer,size_t length) {
                    const auto* bytes=static_cast<const unsigned char*>(pointer);
                    result->bytes.insert(result->bytes.end(),bytes,bytes+length);
                };
                add(&font,8);add(&gid,4);add(&ucs,4);add(&transformed,24);
                ++result->count;
            }
        }
        *data=result->bytes.data();*size=result->bytes.size();*count=result->count;return result;
    } catch(...) {delete result;return nullptr;}
}

extern "C" __declspec(dllexport) Result* leaflet_glyph_walk(fz_font* font,int gid,
    const unsigned char** data,size_t* size,size_t* count) noexcept {
    if(!font || gid<0) return nullptr;
    fz_path* path=nullptr;
    try {
        path=mupdf::ll_fz_outline_glyph(font,gid,fz_matrix{1,0,0,1,0,0});
        if(!path) return nullptr;
        Result* result=leaflet_path_walk(path,data,size,count);
        mupdf::ll_fz_drop_path(path);
        return result;
    } catch(...) {
        if(path) mupdf::ll_fz_drop_path(path);
        return nullptr;
    }
}

#include "mupdf_scene.h"

namespace {
struct DocDrop { void operator()(fz_document* d) const { mupdf::ll_fz_drop_document(d); } };
struct PageDrop { void operator()(fz_page* p) const { mupdf::ll_fz_drop_page(p); } };
struct StextDrop { void operator()(fz_stext_page* s) const { mupdf::ll_fz_drop_stext_page(s); } };
struct OutlineDrop { void operator()(fz_outline* o) const { mupdf::ll_fz_drop_outline(o); } };
struct SepDrop { void operator()(fz_separations* s) const { mupdf::ll_fz_drop_separations(s); } };
struct ArchiveDrop { void operator()(fz_archive* a) const { mupdf::ll_fz_drop_archive(a); } };
struct BufferDrop { void operator()(fz_buffer* b) const { mupdf::ll_fz_drop_buffer(b); } };

void appendJsonEscaped(std::string& out, const char* s) {
    out.push_back('"');
    if (s) {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
            const unsigned char c = *p;
            switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
            }
        }
    }
    out.push_back('"');
}

void collectOutlineJson(
    fz_document* doc,
    const fz_outline* node,
    int level,
    int& itemCount,
    std::string& out,
    bool& first
) {
    if (!node || level > 32) return;
    for (const fz_outline* cur = node; cur && itemCount < 4096; cur = cur->next) {
        int pageNum = -1;
        if (cur->page.page >= 0) {
            pageNum = mupdf::ll_fz_page_number_from_location(doc, cur->page);
        } else if (cur->uri) {
            const fz_location loc = mupdf::ll_fz_resolve_link(doc, cur->uri, nullptr, nullptr);
            if (loc.page >= 0) {
                pageNum = mupdf::ll_fz_page_number_from_location(doc, loc);
            }
        }
        if (!first) out.push_back(',');
        first = false;
        out.append("{\"level\":");
        out.append(std::to_string(level));
        out.append(",\"title\":");
        appendJsonEscaped(out, cur->title ? cur->title : "");
        out.append(",\"page\":");
        out.append(std::to_string(pageNum));
        out.push_back('}');
        ++itemCount;
        if (cur->down) {
            collectOutlineJson(doc, cur->down, level + 1, itemCount, out, first);
        }
    }
}
} // namespace

extern "C" __declspec(dllexport) void leaflet_pdf_free(void* ptr) noexcept {
    delete[] static_cast<unsigned char*>(ptr);
}

namespace {
std::mutex gPasswordMu;
std::unordered_map<std::string, std::string> gPasswords;
std::unordered_set<std::string> gEncrypted;

std::string passwordFor(const char* filename) {
    if (!filename) return {};
    std::lock_guard<std::mutex> lock(gPasswordMu);
    auto it = gPasswords.find(filename);
    return (it != gPasswords.end()) ? it->second : std::string();
}

struct LayoutSpec {
    float width = 520.0f;
    float height = 740.0f;
    float fontSize = 13.0f;
    std::string userCss = "@page { margin: 36pt; } body { margin: 0; line-height: 1.65; }";
    uint64_t cssHash = 0;
};

struct WriterDrop {
    void operator()(fz_document_writer* w) const noexcept {
        if (w) mupdf::ll_fz_drop_document_writer(w);
    }
};

uint64_t fnv1aHash(const std::string& s) noexcept {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

bool hasEpubExtension(const char* filename) noexcept {
    if (!filename) return false;
    const size_t len = std::strlen(filename);
    if (len < 5) return false;
    const char* ext = filename + (len - 5);
    return ext[0] == '.' &&
           std::tolower(static_cast<unsigned char>(ext[1])) == 'e' &&
           std::tolower(static_cast<unsigned char>(ext[2])) == 'p' &&
           std::tolower(static_cast<unsigned char>(ext[3])) == 'u' &&
           std::tolower(static_cast<unsigned char>(ext[4])) == 'b';
}

std::string normalizeKey(const char* filename) {
    if (!filename) return {};
    std::string s(filename);
    for (char& c : s) {
        if (c == '/') c = '\\';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::mutex gLayoutMu;
std::unordered_map<std::string, LayoutSpec> gLayouts;
std::mutex gLayoutApplyMu;

LayoutSpec layoutSpecFor(const char* filename) {
    LayoutSpec spec;
    spec.cssHash = fnv1aHash(spec.userCss);
    if (!filename) return spec;
    const std::string key = normalizeKey(filename);
    std::lock_guard<std::mutex> lock(gLayoutMu);
    auto it = gLayouts.find(key);
    if (it != gLayouts.end()) {
        return it->second;
    }
    return spec;
}

void applyReflowLayout(fz_document* doc, const LayoutSpec& spec, bool applyStyle = true) {
    if (!doc || !mupdf::ll_fz_is_document_reflowable(doc)) return;
    const float w = std::clamp(std::isfinite(spec.width) ? spec.width : 520.0f, 160.0f, 2000.0f);
    const float h = std::clamp(std::isfinite(spec.height) ? spec.height : 740.0f, 160.0f, 2400.0f);
    const float em = std::clamp(std::isfinite(spec.fontSize) ? spec.fontSize : 13.0f, 6.0f, 48.0f);
    std::lock_guard<std::mutex> lock(gLayoutApplyMu);
    if (applyStyle) {
        mupdf::ll_fz_style_document(doc, 1, spec.userCss.empty() ? nullptr : spec.userCss.c_str());
    }
    mupdf::ll_fz_layout_document(doc, w, h, em);
}

bool readFileStamp(const char* filename, uint64_t& outSize, int64_t& outMtime) noexcept {
    outSize = 0;
    outMtime = 0;
    try {
        const std::filesystem::path p = std::filesystem::u8path(filename);
        std::error_code ec;
        const auto sz = std::filesystem::file_size(p, ec);
        if (ec) return false;
        const auto mt = std::filesystem::last_write_time(p, ec);
        if (ec) return false;
        outSize = static_cast<uint64_t>(sz);
        outMtime = static_cast<int64_t>(mt.time_since_epoch().count());
        return true;
    } catch (...) {
        return false;
    }
}

struct ReflowCacheEntry {
    std::string key;
    uint64_t fileSize = 0;
    int64_t fileMtime = 0;
    LayoutSpec spec;
    std::mutex mu;
    std::unique_ptr<fz_document, DocDrop> doc;
};

constexpr size_t kMaxReflowCacheEntries = 2;
std::mutex gReflowCacheMu;
std::list<std::shared_ptr<ReflowCacheEntry>> gReflowCache;

struct DocLease {
    std::shared_ptr<ReflowCacheEntry> cached;
    std::unique_lock<std::mutex> cachedLock;
    std::unique_ptr<fz_document, DocDrop> owned;

    fz_document* get() const noexcept {
        return cached ? cached->doc.get() : owned.get();
    }
    explicit operator bool() const noexcept {
        return get() != nullptr;
    }
};

std::unique_ptr<fz_document, DocDrop> openAndAuthRawDoc(const char* filename, bool* outNeedsPassword = nullptr) {
    if (outNeedsPassword) *outNeedsPassword = false;
    mupdf::ll_fz_register_document_handlers();
    std::unique_ptr<fz_document, DocDrop> doc(mupdf::ll_fz_open_document(filename));
    if (!doc) return nullptr;
    if (mupdf::ll_fz_needs_password(doc.get())) {
        {
            std::lock_guard<std::mutex> lock(gPasswordMu);
            gEncrypted.insert(filename);
        }
        const std::string pw = passwordFor(filename);
        if (!pw.empty() && mupdf::ll_fz_authenticate_password(doc.get(), pw.c_str())) {
            return doc;
        }
        if (mupdf::ll_fz_authenticate_password(doc.get(), "")) {
            return doc;
        }
        if (outNeedsPassword) *outNeedsPassword = true;
        return nullptr;
    }
    return doc;
}

DocLease openAndAuthDoc(const char* filename, bool* outNeedsPassword = nullptr) {
    DocLease lease;
    if (!filename || filename[0] == '\0') return lease;
    if (!hasEpubExtension(filename)) {
        lease.owned = openAndAuthRawDoc(filename, outNeedsPassword);
        return lease;
    }
    const std::string key = normalizeKey(filename);
    const LayoutSpec spec = layoutSpecFor(filename);
    uint64_t fsize = 0;
    int64_t fmtime = 0;
    const bool hasStamp = readFileStamp(filename, fsize, fmtime);
    {
        std::lock_guard<std::mutex> lock(gReflowCacheMu);
        for (auto it = gReflowCache.begin(); it != gReflowCache.end(); ++it) {
            auto& entry = *it;
            if (entry->key == key &&
                (!hasStamp || (entry->fileSize == fsize && entry->fileMtime == fmtime))) {
                gReflowCache.splice(gReflowCache.begin(), gReflowCache, it);
                lease.cached = entry;
                break;
            }
        }
    }
    if (lease.cached) {
        lease.cachedLock = std::unique_lock<std::mutex>(lease.cached->mu);
        if (lease.cached->spec.width != spec.width ||
            lease.cached->spec.height != spec.height ||
            lease.cached->spec.fontSize != spec.fontSize ||
            lease.cached->spec.cssHash != spec.cssHash ||
            lease.cached->spec.userCss != spec.userCss) {
            const bool cssChanged = (lease.cached->spec.cssHash != spec.cssHash ||
                                     lease.cached->spec.userCss != spec.userCss);
            applyReflowLayout(lease.cached->doc.get(), spec, cssChanged);
            lease.cached->spec = spec;
        }
        if (outNeedsPassword) *outNeedsPassword = false;
        return lease;
    }
    auto raw = openAndAuthRawDoc(filename, outNeedsPassword);
    if (!raw) return lease;
    if (!mupdf::ll_fz_is_document_reflowable(raw.get())) {
        lease.owned = std::move(raw);
        return lease;
    }
    auto entry = std::make_shared<ReflowCacheEntry>();
    entry->key = key;
    entry->fileSize = fsize;
    entry->fileMtime = fmtime;
    entry->spec = spec;
    entry->doc = std::move(raw);
    applyReflowLayout(entry->doc.get(), spec);
    lease.cached = entry;
    lease.cachedLock = std::unique_lock<std::mutex>(entry->mu);
    {
        std::lock_guard<std::mutex> lock(gReflowCacheMu);
        gReflowCache.push_front(entry);
        while (gReflowCache.size() > kMaxReflowCacheEntries) {
            gReflowCache.pop_back();
        }
    }
    return lease;
}
} // namespace

extern "C" __declspec(dllexport) int leaflet_pdf_is_encrypted(const char* filename) noexcept {
    if (!filename) return 0;
    try {
        {
            std::lock_guard<std::mutex> lock(gPasswordMu);
            if (gPasswords.find(filename) != gPasswords.end() ||
                gEncrypted.find(filename) != gEncrypted.end()) {
                return 1;
            }
        }
        mupdf::ll_fz_register_document_handlers();
        std::unique_ptr<fz_document, DocDrop> doc(mupdf::ll_fz_open_document(filename));
        if (!doc) return 0;
        if (mupdf::ll_fz_needs_password(doc.get())) {
            std::lock_guard<std::mutex> lock(gPasswordMu);
            gEncrypted.insert(filename);
            return 1;
        }
        return 0;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_authenticate(
    const char* filename,
    const char* password
) noexcept {
    if (!filename) return 0;
    try {
        mupdf::ll_fz_register_document_handlers();
        std::unique_ptr<fz_document, DocDrop> doc(mupdf::ll_fz_open_document(filename));
        if (!doc) return 0;
        if (!mupdf::ll_fz_needs_password(doc.get())) return 1;
        {
            std::lock_guard<std::mutex> lock(gPasswordMu);
            gEncrypted.insert(filename);
        }
        const char* pw = password ? password : "";
        if (!mupdf::ll_fz_authenticate_password(doc.get(), pw)) {
            return 0;
        }
        {
            std::lock_guard<std::mutex> lock(gPasswordMu);
            gPasswords[filename] = pw;
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_has_permission(
    const char* filename,
    int perm_kind
) noexcept {
    if (!filename || filename[0] == '\0') return 1;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        pdf_document* pdoc = mupdf::ll_pdf_specifics(doc.get());
        if (!pdoc) return 1;
        const fz_permission perm = (perm_kind == 1) ? FZ_PERMISSION_PRINT : FZ_PERMISSION_COPY;
        return mupdf::ll_pdf_has_permission(pdoc, perm) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_inspect(
    const char* filename,
    int* out_page_count,
    double* out_sizes_xy,
    int max_pages,
    int* out_is_cmyk,
    int* out_needs_password
) noexcept {
    if (!filename || !out_page_count) return 0;
    *out_page_count = 0;
    if (out_is_cmyk) *out_is_cmyk = 0;
    if (out_needs_password) *out_needs_password = 0;
    try {
        bool needsPw = false;
        DocLease doc = openAndAuthDoc(filename, &needsPw);
        if (needsPw) {
            if (out_needs_password) *out_needs_password = 1;
            return 1;
        }
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        *out_page_count = count;
        const bool reflowable = mupdf::ll_fz_is_document_reflowable(doc.get()) != 0;
        const int limit = (out_sizes_xy && max_pages > 0) ? (std::min)(count, max_pages) : 0;
        if (reflowable && count > 0) {
            std::unique_ptr<fz_page, PageDrop> page0(mupdf::ll_fz_load_page(doc.get(), 0));
            const fz_rect r = page0 ? mupdf::ll_fz_bound_page(page0.get()) : fz_rect{0, 0, 520, 740};
            const double pw = std::max(1.0, double(r.x1) - double(r.x0));
            const double ph = std::max(1.0, double(r.y1) - double(r.y0));
            for (int i = 0; i < limit; ++i) {
                out_sizes_xy[i * 2] = pw;
                out_sizes_xy[i * 2 + 1] = ph;
            }
            return 1;
        }
        const int inspect_count = (limit > 0) ? limit : (out_is_cmyk && count > 0 ? 1 : 0);
        for (int i = 0; i < inspect_count; ++i) {
            std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), i));
            if (!page) return 0;
            if (i < limit) {
                const fz_rect r = mupdf::ll_fz_bound_page(page.get());
                out_sizes_xy[i * 2] = std::max(1.0, double(r.x1) - double(r.x0));
                out_sizes_xy[i * 2 + 1] = std::max(1.0, double(r.y1) - double(r.y0));
            }
            if (i == 0 && out_is_cmyk) {
                auto* pdf = mupdf::ll_pdf_page_from_fz_page(page.get());
                auto* group = pdf ? mupdf::ll_pdf_dict_gets(pdf->obj, "Group") : nullptr;
                const char* cs = group ? mupdf::ll_pdf_to_name(mupdf::ll_pdf_dict_gets(group, "CS")) : nullptr;
                if (cs && std::strcmp(cs, "DeviceCMYK") == 0) {
                    *out_is_cmyk = 1;
                }
            }
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

static thread_local bool proofCmyk = false;
extern "C" __declspec(dllexport) void leaflet_pdf_proof_cmyk(int enabled) noexcept {
    proofCmyk = enabled != 0;
}

static int renderPageToBgraBuffer(
    fz_page* page,
    const fz_matrix& ctm,
    int w,
    int h,
    int* out_w,
    int* out_h,
    int* out_stride,
    unsigned char** out_pixels
) {
    if (!page || w <= 0 || h <= 0) return 0;
    const fz_irect bbox = {0, 0, w, h};
    std::unique_ptr<fz_pixmap, leaflet_scene::PixDrop> pix(
        mupdf::ll_fz_new_pixmap_with_bbox(proofCmyk ? mupdf::ll_fz_device_cmyk() : mupdf::ll_fz_device_bgr(), bbox, nullptr, 1)
    );
    if (!pix || pix->n != (proofCmyk ? 5 : 4) || pix->w != w || pix->h != h) return 0;
    mupdf::ll_fz_clear_pixmap_with_value(pix.get(), 255);
    std::unique_ptr<fz_device, leaflet_scene::DevDrop> dev(
        mupdf::ll_fz_new_draw_device(ctm, pix.get())
    );
    if (!dev) return 0;
    mupdf::ll_fz_run_page(page, dev.get(), fz_matrix{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}, nullptr);
    mupdf::ll_fz_close_device(dev.get());
    if (proofCmyk) {
        dev.reset();
        pix.reset(mupdf::ll_fz_convert_pixmap(pix.get(), mupdf::ll_fz_device_bgr(),
                  nullptr, nullptr, leaflet_scene::default_params, 1));
        if (!pix || pix->n != 4) return 0;
    }
    const int row_bytes = w * 4;
    if (pix->stride < row_bytes) return 0;
    const size_t total = static_cast<size_t>(row_bytes) * static_cast<size_t>(h);
    auto buf = std::make_unique<unsigned char[]>(total);
    for (int y = 0; y < h; ++y) {
        std::memcpy(buf.get() + static_cast<size_t>(y) * row_bytes,
                    pix->samples + static_cast<size_t>(y) * pix->stride,
                    static_cast<size_t>(row_bytes));
    }
    *out_w = w;
    *out_h = h;
    *out_stride = row_bytes;
    *out_pixels = buf.release();
    return 1;
}

extern "C" __declspec(dllexport) int leaflet_pdf_render_bgra(
    const char* filename,
    int page_index,
    float scale,
    int max_dim,
    int* out_w,
    int* out_h,
    int* out_stride,
    unsigned char** out_pixels
) noexcept {
    if (!filename || page_index < 0 || !out_w || !out_h || !out_stride || !out_pixels ||
            !std::isfinite(scale) || scale <= 0.0f) {
        return 0;
    }
    *out_w = 0;
    *out_h = 0;
    *out_stride = 0;
    *out_pixels = nullptr;
    try {
        mupdf::ll_fz_set_aa_level(8);
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect r = mupdf::ll_fz_bound_page(page.get());
        const double pw = std::max(1.0, double(r.x1) - double(r.x0));
        const double ph = std::max(1.0, double(r.y1) - double(r.y0));
        const int clamped_max = std::clamp(max_dim, 64, 4096);
        double eff_scale = double(scale);
        eff_scale = std::min(eff_scale, double(clamped_max) / std::max(pw, ph));
        eff_scale = std::min(eff_scale, std::sqrt(16000000.0 / (pw * ph)));
        eff_scale = std::max(eff_scale, 1.0 / std::max(pw, ph));
        const int w = std::max(1, static_cast<int>(std::ceil(pw * eff_scale)));
        const int h = std::max(1, static_cast<int>(std::ceil(ph * eff_scale)));
        const fz_matrix ctm = {
            float(eff_scale), 0.0f, 0.0f, float(eff_scale),
            float(-double(r.x0) * eff_scale), float(-double(r.y0) * eff_scale)
        };
        return renderPageToBgraBuffer(page.get(), ctm, w, h, out_w, out_h, out_stride, out_pixels);
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_render_overprint_bgra(
    const char* filename,
    int page_index,
    float scale,
    int max_dim,
    int* out_w,
    int* out_h,
    int* out_stride,
    unsigned char** out_pixels
) noexcept {
    if (!filename || page_index < 0 || !out_w || !out_h || !out_stride || !out_pixels ||
            !std::isfinite(scale) || scale <= 0.0f) {
        return 0;
    }
    *out_w = 0;
    *out_h = 0;
    *out_stride = 0;
    *out_pixels = nullptr;
    try {
        mupdf::ll_fz_set_aa_level(8);
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect r = mupdf::ll_fz_bound_page(page.get());
        const double pw = std::max(1.0, double(r.x1) - double(r.x0));
        const double ph = std::max(1.0, double(r.y1) - double(r.y0));
        const int clamped_max = std::clamp(max_dim, 64, 4096);
        double eff_scale = double(scale);
        eff_scale = std::min(eff_scale, double(clamped_max) / std::max(pw, ph));
        eff_scale = std::min(eff_scale, std::sqrt(16000000.0 / (pw * ph)));
        eff_scale = std::max(eff_scale, 1.0 / std::max(pw, ph));

        std::unique_ptr<fz_separations, SepDrop> seps(mupdf::ll_fz_page_separations(page.get()));
        if (!seps) {
            seps.reset(mupdf::ll_fz_new_separations(0));
        } else {
            const int numSeps = mupdf::ll_fz_count_separations(seps.get());
            for (int i = 0; i < numSeps; ++i) {
                mupdf::ll_fz_set_separation_behavior(seps.get(), i, FZ_SEPARATION_COMPOSITE);
            }
        }
        const fz_matrix ctm{float(eff_scale), 0.0f, 0.0f, float(eff_scale), 0.0f, 0.0f};
        std::unique_ptr<fz_pixmap, leaflet_scene::PixDrop> cmyk(
            mupdf::ll_fz_new_pixmap_from_page_with_separations(
                page.get(), ctm, mupdf::ll_fz_device_cmyk(), seps.get(), 0));
        if (!cmyk || cmyk->w <= 0 || cmyk->h <= 0) return 0;

        const fz_color_params params{0, 0, 0, 0};
        std::unique_ptr<fz_pixmap, leaflet_scene::PixDrop> bgr(
            mupdf::ll_fz_convert_pixmap(
                cmyk.get(), mupdf::ll_fz_device_bgr(), nullptr, nullptr, params, 0));
        if (!bgr || bgr->n < 3 || bgr->w <= 0 || bgr->h <= 0) return 0;

        const int w = bgr->w;
        const int h = bgr->h;
        const int row_bytes = w * 4;
        const size_t total = static_cast<size_t>(row_bytes) * static_cast<size_t>(h);
        auto buf = std::make_unique<unsigned char[]>(total);
        for (int y = 0; y < h; ++y) {
            const unsigned char* srcRow = bgr->samples + static_cast<size_t>(y) * bgr->stride;
            unsigned char* dstRow = buf.get() + static_cast<size_t>(y) * row_bytes;
            for (int x = 0; x < w; ++x) {
                const unsigned char* sp = srcRow + static_cast<size_t>(x) * bgr->n;
                unsigned char* dp = dstRow + static_cast<size_t>(x) * 4;
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                dp[3] = 255;
            }
        }
        *out_w = w;
        *out_h = h;
        *out_stride = row_bytes;
        *out_pixels = buf.release();
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_render_clip_bgra(
    const char* filename,
    int page_index,
    float scale,
    float clip_x0,
    float clip_y0,
    float clip_x1,
    float clip_y1,
    int max_dim,
    float* out_actual_ltrb,
    int* out_w,
    int* out_h,
    int* out_stride,
    unsigned char** out_pixels
) noexcept {
    if (!filename || page_index < 0 || !out_w || !out_h || !out_stride || !out_pixels ||
            !std::isfinite(scale) || scale <= 0.0f ||
            !std::isfinite(clip_x0) || !std::isfinite(clip_y0) ||
            !std::isfinite(clip_x1) || !std::isfinite(clip_y1)) {
        return 0;
    }
    *out_w = 0;
    *out_h = 0;
    *out_stride = 0;
    *out_pixels = nullptr;
    if (out_actual_ltrb) {
        out_actual_ltrb[0] = 0.0f;
        out_actual_ltrb[1] = 0.0f;
        out_actual_ltrb[2] = 0.0f;
        out_actual_ltrb[3] = 0.0f;
    }
    try {
        mupdf::ll_fz_set_aa_level(8);
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect r = mupdf::ll_fz_bound_page(page.get());
        const double pw = std::max(1.0, double(r.x1) - double(r.x0));
        const double ph = std::max(1.0, double(r.y1) - double(r.y0));
        const double cx0 = std::clamp(double(std::min(clip_x0, clip_x1)), 0.0, pw);
        const double cy0 = std::clamp(double(std::min(clip_y0, clip_y1)), 0.0, ph);
        const double cx1 = std::clamp(double(std::max(clip_x0, clip_x1)), 0.0, pw);
        const double cy1 = std::clamp(double(std::max(clip_y0, clip_y1)), 0.0, ph);
        const double cw = cx1 - cx0;
        const double ch = cy1 - cy0;
        if (cw <= 1e-3 || ch <= 1e-3) return 0;

        const int clamped_max = std::clamp(max_dim, 64, 4096);
        double eff_scale = double(scale);
        eff_scale = std::min(eff_scale, double(clamped_max) / std::max(cw, ch));
        eff_scale = std::min(eff_scale, std::sqrt(16000000.0 / (cw * ch)));
        eff_scale = std::max(eff_scale, 1.0 / std::max(cw, ch));

        const int ix0 = std::max(0, static_cast<int>(std::floor(cx0 * eff_scale)));
        const int iy0 = std::max(0, static_cast<int>(std::floor(cy0 * eff_scale)));
        const int maxPxW = std::max(1, static_cast<int>(std::ceil(pw * eff_scale)));
        const int maxPxH = std::max(1, static_cast<int>(std::ceil(ph * eff_scale)));
        int ix1 = std::min(maxPxW, std::max(ix0 + 1, static_cast<int>(std::ceil(cx1 * eff_scale))));
        int iy1 = std::min(maxPxH, std::max(iy0 + 1, static_cast<int>(std::ceil(cy1 * eff_scale))));
        if (ix1 - ix0 > clamped_max) ix1 = ix0 + clamped_max;
        if (iy1 - iy0 > clamped_max) iy1 = iy0 + clamped_max;
        const int w = ix1 - ix0;
        const int h = iy1 - iy0;
        if (w <= 0 || h <= 0) return 0;

        const fz_matrix ctm = {
            float(eff_scale), 0.0f, 0.0f, float(eff_scale),
            float(-double(r.x0) * eff_scale - double(ix0)),
            float(-double(r.y0) * eff_scale - double(iy0))
        };
        if (!renderPageToBgraBuffer(page.get(), ctm, w, h, out_w, out_h, out_stride, out_pixels)) {
            return 0;
        }
        if (out_actual_ltrb) {
            out_actual_ltrb[0] = static_cast<float>(double(ix0) / eff_scale);
            out_actual_ltrb[1] = static_cast<float>(double(iy0) / eff_scale);
            out_actual_ltrb[2] = static_cast<float>(std::min(pw, double(ix1) / eff_scale));
            out_actual_ltrb[3] = static_cast<float>(std::min(ph, double(iy1) / eff_scale));
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_search_page(
    const char* filename,
    int page_index,
    const char* query_utf8,
    float* out_rects_ltrb,
    int max_rects,
    int* out_count
) noexcept {
    if (!filename || page_index < 0 || !query_utf8 || !out_count) return 0;
    *out_count = 0;
    if (query_utf8[0] == '\0') return 1;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
        std::unique_ptr<fz_stext_page, StextDrop> stext(
            mupdf::ll_fz_new_stext_page_from_page(page.get(), nullptr));
        if (!stext) return 0;
        const int cap = std::clamp(max_rects, 1, 512);
        std::vector<fz_quad> quads(static_cast<size_t>(cap));
        std::vector<int> hitMarks(static_cast<size_t>(cap), 0);
        const int found = mupdf::ll_fz_search_stext_page(
            stext.get(), query_utf8, hitMarks.data(), quads.data(), cap);
        const int n = (found > 0) ? (std::min)(found, cap) : 0;
        if (out_rects_ltrb && max_rects > 0) {
            const int writeN = (std::min)(n, max_rects);
            for (int i = 0; i < writeN; ++i) {
                const fz_rect r = mupdf::ll_fz_rect_from_quad(quads[static_cast<size_t>(i)]);
                out_rects_ltrb[i * 4 + 0] = r.x0 - bounds.x0;
                out_rects_ltrb[i * 4 + 1] = r.y0 - bounds.y0;
                out_rects_ltrb[i * 4 + 2] = r.x1 - bounds.x0;
                out_rects_ltrb[i * 4 + 3] = r.y1 - bounds.y0;
            }
        }
        *out_count = n;
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_select_text(
    const char* filename,
    int page_index,
    float ax,
    float ay,
    float bx,
    float by,
    float* out_rects_ltrb,
    int max_rects,
    int* out_rect_count,
    char** out_utf8_text
) noexcept {
    if (!filename || page_index < 0 || !out_rect_count) return 0;
    *out_rect_count = 0;
    if (out_utf8_text) *out_utf8_text = nullptr;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        if (pdf_document* pdoc = mupdf::ll_pdf_specifics(doc.get())) {
            if (!mupdf::ll_pdf_has_permission(pdoc, FZ_PERMISSION_COPY)) {
                return 0;
            }
        }
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
        std::unique_ptr<fz_stext_page, StextDrop> stext(
            mupdf::ll_fz_new_stext_page_from_page(page.get(), nullptr));
        if (!stext) return 0;

        const fz_point pa{ax + bounds.x0, ay + bounds.y0};
        const fz_point pb{bx + bounds.x0, by + bounds.y0};
        const int cap = std::clamp(max_rects, 1, 512);
        std::vector<fz_quad> quads(static_cast<size_t>(cap));
        const int found = mupdf::ll_fz_highlight_selection(
            stext.get(), pa, pb, quads.data(), cap);
        const int n = (found > 0) ? (std::min)(found, cap) : 0;
        if (out_rects_ltrb && max_rects > 0) {
            const int writeN = (std::min)(n, max_rects);
            for (int i = 0; i < writeN; ++i) {
                const fz_rect r = mupdf::ll_fz_rect_from_quad(quads[static_cast<size_t>(i)]);
                out_rects_ltrb[i * 4 + 0] = r.x0 - bounds.x0;
                out_rects_ltrb[i * 4 + 1] = r.y0 - bounds.y0;
                out_rects_ltrb[i * 4 + 2] = r.x1 - bounds.x0;
                out_rects_ltrb[i * 4 + 3] = r.y1 - bounds.y0;
            }
        }
        *out_rect_count = n;

        if (out_utf8_text) {
            char* raw = mupdf::ll_fz_copy_selection(stext.get(), pa, pb, 0);
            const size_t len = raw ? std::strlen(raw) : 0;
            auto buf = std::make_unique<unsigned char[]>(len + 1);
            if (len > 0) {
                std::memcpy(buf.get(), raw, len);
            }
            buf[len] = '\0';
            if (raw) {
                mupdf::ll_fz_free(raw);
            }
            *out_utf8_text = reinterpret_cast<char*>(buf.release());
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_outline(
    const char* filename,
    char** out_json_utf8
) noexcept {
    if (!filename || !out_json_utf8) return 0;
    *out_json_utf8 = nullptr;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        std::unique_ptr<fz_outline, OutlineDrop> root(mupdf::ll_fz_load_outline(doc.get()));
        std::string json = "[";
        if (root) {
            int itemCount = 0;
            bool first = true;
            collectOutlineJson(doc.get(), root.get(), 1, itemCount, json, first);
        }
        json.push_back(']');
        auto buf = std::make_unique<unsigned char[]>(json.size() + 1);
        std::memcpy(buf.get(), json.data(), json.size());
        buf[json.size()] = '\0';
        *out_json_utf8 = reinterpret_cast<char*>(buf.release());
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_luminosity_lut(
    int edge,
    unsigned char** out_rgba,
    int* out_size
) noexcept {
    if (!out_rgba || !out_size || edge < 2 || edge > 65) return 0;
    *out_rgba = nullptr;
    *out_size = 0;
    try {
        std::vector<unsigned char> levels(static_cast<size_t>(edge), 0);
        for (int i = 0; i < edge; ++i) {
            levels[static_cast<size_t>(i)] = static_cast<unsigned char>(
                (i * 255 + (edge - 1) / 2) / (edge - 1));
        }
        std::unique_ptr<fz_pixmap, leaflet_scene::PixDrop> src(
            mupdf::ll_fz_new_pixmap(mupdf::ll_fz_device_rgb(), edge, edge * edge, nullptr, 0));
        if (!src || src->n != 3 || src->w != edge || src->h != edge * edge) return 0;
        for (int r = 0; r < edge; ++r) {
            for (int g = 0; g < edge; ++g) {
                const int y = r * edge + g;
                unsigned char* dstRow = src->samples + static_cast<size_t>(y) * src->stride;
                for (int b = 0; b < edge; ++b) {
                    dstRow[b * 3 + 0] = levels[static_cast<size_t>(r)];
                    dstRow[b * 3 + 1] = levels[static_cast<size_t>(g)];
                    dstRow[b * 3 + 2] = levels[static_cast<size_t>(b)];
                }
            }
        }
        fz_color_params params{0, 0, 0, 0};
        params.ri |= FZ_RI_IN_SOFTMASK;
        std::unique_ptr<fz_pixmap, leaflet_scene::PixDrop> gray(
            mupdf::ll_fz_convert_pixmap(
                src.get(), mupdf::ll_fz_device_gray(), nullptr, nullptr, params, 0));
        if (!gray || gray->n < 1 || gray->w != edge || gray->h != edge * edge) return 0;

        const size_t texels = static_cast<size_t>(edge) * static_cast<size_t>(edge) * static_cast<size_t>(edge);
        const size_t totalBytes = texels * 4;
        auto buf = std::make_unique<unsigned char[]>(totalBytes);
        for (int y = 0; y < edge * edge; ++y) {
            const unsigned char* srcRow = gray->samples + static_cast<size_t>(y) * gray->stride;
            unsigned char* dstRow = buf.get() + static_cast<size_t>(y * edge) * 4;
            for (int x = 0; x < edge; ++x) {
                const unsigned char v = srcRow[x * gray->n];
                dstRow[x * 4 + 0] = v;
                dstRow[x * 4 + 1] = v;
                dstRow[x * 4 + 2] = v;
                dstRow[x * 4 + 3] = 255;
            }
        }
        *out_rgba = buf.release();
        *out_size = static_cast<int>(totalBytes);
        return 1;
    } catch (...) {
        return 0;
    }
}

namespace {
struct LinkDrop {
    void operator()(fz_link* p) const noexcept {
        if (p) mupdf::ll_fz_drop_link(p);
    }
};

void appendUtf8Codepoint(std::string& out, int cp) {
    if (cp <= 0) return;
    const uint32_t u = static_cast<uint32_t>(cp);
    if (u <= 0x7Fu) {
        out.push_back(static_cast<char>(u));
    } else if (u <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (u >> 6)));
        out.push_back(static_cast<char>(0x80u | (u & 0x3Fu)));
    } else if (u <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (u >> 12)));
        out.push_back(static_cast<char>(0x80u | ((u >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (u & 0x3Fu)));
    } else if (u <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (u >> 18)));
        out.push_back(static_cast<char>(0x80u | ((u >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((u >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (u & 0x3Fu)));
    }
}

bool isWordBreakChar(int cp) {
    if (cp <= 0x20 || cp == 0x7F || cp == 0xA0) return true;
    switch (cp) {
    case '.': case ',': case ';': case ':': case '!': case '?':
    case '(': case ')': case '[': case ']': case '{': case '}':
    case '<': case '>': case '"': case '\'': case '`': case '/':
    case '\\': case '|': case '@': case '#': case '$': case '%':
    case '^': case '&': case '*': case '+': case '=': case '~':
        return true;
    default:
        return false;
    }
}

std::string makeFloatJson(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return std::string(buf);
}

void appendRectJson(std::string& out, const fz_rect& r, const fz_rect& bounds) {
    out.push_back('[');
    out.append(makeFloatJson(double(r.x0) - double(bounds.x0)));
    out.push_back(',');
    out.append(makeFloatJson(double(r.y0) - double(bounds.y0)));
    out.push_back(',');
    out.append(makeFloatJson(double(r.x1) - double(bounds.x0)));
    out.push_back(',');
    out.append(makeFloatJson(double(r.y1) - double(bounds.y0)));
    out.push_back(']');
}

char* dupStringBuffer(const std::string& s) {
    auto buf = std::make_unique<unsigned char[]>(s.size() + 1);
    if (!s.empty()) {
        std::memcpy(buf.get(), s.data(), s.size());
    }
    buf[s.size()] = '\0';
    return reinterpret_cast<char*>(buf.release());
}

const char* annotTypeName(enum pdf_annot_type t) {
    switch (t) {
    case PDF_ANNOT_HIGHLIGHT: return "highlight";
    case PDF_ANNOT_TEXT: return "note";
    case PDF_ANNOT_UNDERLINE: return "underline";
    case PDF_ANNOT_STRIKE_OUT: return "strikeout";
    case PDF_ANNOT_SQUIGGLY: return "squiggly";
    case PDF_ANNOT_FREE_TEXT: return "freetext";
    case PDF_ANNOT_SQUARE: return "square";
    case PDF_ANNOT_CIRCLE: return "circle";
    case PDF_ANNOT_LINE: return "line";
    case PDF_ANNOT_INK: return "ink";
    default: return nullptr;
    }
}

bool rectsIntersect(const fz_rect& a, const fz_rect& b) {
    return a.x0 <= b.x1 && a.x1 >= b.x0 && a.y0 <= b.y1 && a.y1 >= b.y0;
}

std::string trimAscii(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    if (start > 0) s.erase(0, start);
    return s;
}
} // namespace

extern "C" __declspec(dllexport) int leaflet_pdf_page_links(
    const char* filename,
    int page_index,
    char** out_json_utf8
) noexcept {
    if (!filename || page_index < 0 || !out_json_utf8) return 0;
    *out_json_utf8 = nullptr;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
        std::unique_ptr<fz_link, LinkDrop> links(mupdf::ll_fz_load_links(page.get()));
        std::string json = "[";
        bool first = true;
        int emitted = 0;
        for (const fz_link* l = links.get(); l && emitted < 2048; l = l->next) {
            if (!l->uri || l->uri[0] == '\0') continue;
            const bool external = (mupdf::ll_fz_is_external_link(l->uri) != 0);
            int targetPage = -1;
            if (!external) {
                float xp = 0.0f;
                float yp = 0.0f;
                const fz_location loc = mupdf::ll_fz_resolve_link(doc.get(), l->uri, &xp, &yp);
                if (loc.page >= 0) {
                    targetPage = mupdf::ll_fz_page_number_from_location(doc.get(), loc);
                }
            }
            if (!first) json.push_back(',');
            first = false;
            json.append("{\"rect\":");
            appendRectJson(json, l->rect, bounds);
            json.append(",\"external\":");
            json.append(external ? "true" : "false");
            json.append(",\"uri\":");
            appendJsonEscaped(json, l->uri);
            json.append(",\"page\":");
            json.append(std::to_string(targetPage));
            json.push_back('}');
            ++emitted;
        }
        json.push_back(']');
        *out_json_utf8 = dupStringBuffer(json);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_word_at(
    const char* filename,
    int page_index,
    float x,
    float y,
    float* out_rect_ltrb,
    char** out_utf8_text
) noexcept {
    if (!filename || page_index < 0 || !out_rect_ltrb || !out_utf8_text) return 0;
    *out_utf8_text = nullptr;
    out_rect_ltrb[0] = out_rect_ltrb[1] = out_rect_ltrb[2] = out_rect_ltrb[3] = 0.0f;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        if (pdf_document* pdoc = mupdf::ll_pdf_specifics(doc.get())) {
            if (!mupdf::ll_pdf_has_permission(pdoc, FZ_PERMISSION_COPY)) {
                return 0;
            }
        }
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
        std::unique_ptr<fz_stext_page, StextDrop> stext(
            mupdf::ll_fz_new_stext_page_from_page(page.get(), nullptr));
        if (!stext) return 0;

        const float px = x + bounds.x0;
        const float py = y + bounds.y0;
        std::vector<const fz_stext_char*> lineChars;
        int hitIdx = -1;
        double bestDistSq = 36.0; // max 6pt fallback distance

        for (const fz_stext_block* blk = stext->first_block; blk; blk = blk->next) {
            if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
            for (const fz_stext_line* line = blk->u.t.first_line; line; line = line->next) {
                std::vector<const fz_stext_char*> chars;
                int exactIdx = -1;
                int nearIdx = -1;
                double nearDistSq = bestDistSq;
                for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                    const int idx = static_cast<int>(chars.size());
                    chars.push_back(ch);
                    const fz_rect r = mupdf::ll_fz_rect_from_quad(ch->quad);
                    if (px >= r.x0 - 2.0f && px <= r.x1 + 2.0f &&
                        py >= r.y0 - 2.0f && py <= r.y1 + 2.0f) {
                        if (!isWordBreakChar(ch->c) || exactIdx < 0) {
                            exactIdx = idx;
                        }
                    } else {
                        const double dx = (px < r.x0) ? (r.x0 - px) : ((px > r.x1) ? (px - r.x1) : 0.0);
                        const double dy = (py < r.y0) ? (r.y0 - py) : ((py > r.y1) ? (py - r.y1) : 0.0);
                        const double d2 = dx * dx + dy * dy;
                        if (d2 < nearDistSq && !isWordBreakChar(ch->c)) {
                            nearDistSq = d2;
                            nearIdx = idx;
                        }
                    }
                }
                if (exactIdx >= 0) {
                    lineChars = std::move(chars);
                    hitIdx = exactIdx;
                    break;
                }
                if (nearIdx >= 0 && nearDistSq < bestDistSq) {
                    bestDistSq = nearDistSq;
                    lineChars = std::move(chars);
                    hitIdx = nearIdx;
                }
            }
            if (!lineChars.empty() && hitIdx >= 0 && bestDistSq < 0.0) break;
        }
        if (hitIdx < 0 || lineChars.empty()) return 1;
        if (isWordBreakChar(lineChars[static_cast<size_t>(hitIdx)]->c)) return 1;

        int lo = hitIdx;
        int hi = hitIdx;
        while (lo > 0 && !isWordBreakChar(lineChars[static_cast<size_t>(lo - 1)]->c)) {
            --lo;
        }
        while (hi + 1 < static_cast<int>(lineChars.size()) &&
               !isWordBreakChar(lineChars[static_cast<size_t>(hi + 1)]->c)) {
            ++hi;
        }

        fz_rect uni = mupdf::ll_fz_rect_from_quad(lineChars[static_cast<size_t>(lo)]->quad);
        std::string text;
        for (int i = lo; i <= hi; ++i) {
            const fz_stext_char* ch = lineChars[static_cast<size_t>(i)];
            const fz_rect r = mupdf::ll_fz_rect_from_quad(ch->quad);
            uni.x0 = (std::min)(uni.x0, r.x0);
            uni.y0 = (std::min)(uni.y0, r.y0);
            uni.x1 = (std::max)(uni.x1, r.x1);
            uni.y1 = (std::max)(uni.y1, r.y1);
            appendUtf8Codepoint(text, ch->c);
        }
        out_rect_ltrb[0] = uni.x0 - bounds.x0;
        out_rect_ltrb[1] = uni.y0 - bounds.y0;
        out_rect_ltrb[2] = uni.x1 - bounds.x0;
        out_rect_ltrb[3] = uni.y1 - bounds.y0;
        *out_utf8_text = dupStringBuffer(text);
        return 1;
    } catch (...) {
        return 0;
    }
}

namespace {
struct ReadingSeg {
    fz_rect bbox;
    std::string text;
    float height = 10.0f;
};

struct XSpan {
    float x0 = 0.0f;
    float x1 = 0.0f;
};

void emitSingleColumnLines(
    const std::vector<ReadingSeg>& segs,
    std::vector<size_t> indices,
    float medH,
    std::vector<std::string>& outBlocks
) {
    if (indices.empty()) return;
    const float lineTol = (std::max)(2.5f, 0.45f * medH);
    const float paraGap = (std::max)(12.0f, 1.35f * medH);
    std::sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
        const float ca = 0.5f * (segs[a].bbox.y0 + segs[a].bbox.y1);
        const float cb = 0.5f * (segs[b].bbox.y0 + segs[b].bbox.y1);
        if (std::fabs(ca - cb) > lineTol) return ca < cb;
        return segs[a].bbox.x0 < segs[b].bbox.x0;
    });

    std::string block;
    std::string lineText;
    float lineCenterY = 0.0f;
    float lineBottomY = 0.0f;
    float prevLineBottom = 0.0f;
    bool hasLine = false;
    bool hasBlockLine = false;

    auto flushLine = [&]() {
        if (!hasLine) return;
        if (hasBlockLine && (lineCenterY - 0.5f * medH) - prevLineBottom > paraGap) {
            if (!block.empty()) {
                outBlocks.push_back(std::move(block));
                block.clear();
            }
            hasBlockLine = false;
        }
        if (!block.empty()) block.push_back('\n');
        block.append(lineText);
        prevLineBottom = lineBottomY;
        hasBlockLine = true;
        lineText.clear();
        hasLine = false;
    };

    for (size_t idx : indices) {
        const ReadingSeg& s = segs[idx];
        const float cy = 0.5f * (s.bbox.y0 + s.bbox.y1);
        if (!hasLine) {
            lineText = s.text;
            lineCenterY = cy;
            lineBottomY = s.bbox.y1;
            hasLine = true;
        } else if (std::fabs(cy - lineCenterY) <= lineTol) {
            if (!lineText.empty() && lineText.back() != ' ' && !s.text.empty() && s.text.front() != ' ') {
                lineText.push_back(' ');
            }
            lineText.append(s.text);
            lineCenterY = 0.5f * (lineCenterY + cy);
            lineBottomY = (std::max)(lineBottomY, s.bbox.y1);
        } else {
            flushLine();
            lineText = s.text;
            lineCenterY = cy;
            lineBottomY = s.bbox.y1;
            hasLine = true;
        }
    }
    flushLine();
    if (!block.empty()) outBlocks.push_back(std::move(block));
}

std::vector<std::vector<size_t>> splitByXColumns(
    const std::vector<ReadingSeg>& segs,
    const std::vector<size_t>& indices,
    float gutterMin
) {
    std::vector<XSpan> spans;
    spans.reserve(indices.size());
    for (size_t idx : indices) spans.push_back({segs[idx].bbox.x0, segs[idx].bbox.x1});
    std::sort(spans.begin(), spans.end(), [](const XSpan& a, const XSpan& b) {
        return a.x0 < b.x0;
    });
    std::vector<XSpan> merged;
    for (const XSpan& sp : spans) {
        if (merged.empty() || sp.x0 - merged.back().x1 > gutterMin) {
            merged.push_back(sp);
        } else {
            merged.back().x1 = (std::max)(merged.back().x1, sp.x1);
        }
    }
    if (merged.size() < 2) return {};
    std::vector<std::vector<size_t>> groups(merged.size());
    for (size_t idx : indices) {
        const float cx = 0.5f * (segs[idx].bbox.x0 + segs[idx].bbox.x1);
        size_t best = 0;
        for (size_t gi = 0; gi < merged.size(); ++gi) {
            if (cx >= merged[gi].x0 - gutterMin * 0.5f && cx <= merged[gi].x1 + gutterMin * 0.5f) {
                best = gi;
                break;
            }
            if (cx > merged[gi].x1) best = gi;
        }
        groups[best].push_back(idx);
    }
    std::vector<std::vector<size_t>> nonEmpty;
    for (auto& g : groups) {
        if (!g.empty()) nonEmpty.push_back(std::move(g));
    }
    return nonEmpty.size() >= 2 ? nonEmpty : std::vector<std::vector<size_t>>{};
}

std::vector<std::vector<size_t>> splitByYBands(
    const std::vector<ReadingSeg>& segs,
    const std::vector<size_t>& indices,
    float yTol,
    float yGapMin
) {
    struct YSpan {
        float y0 = 0.0f;
        float y1 = 0.0f;
    };
    std::vector<YSpan> spans;
    spans.reserve(indices.size());
    for (size_t idx : indices) {
        const float shrink = (std::min)(yTol, 0.2f * segs[idx].height);
        spans.push_back({segs[idx].bbox.y0 + shrink, segs[idx].bbox.y1 - shrink});
    }
    std::sort(spans.begin(), spans.end(), [](const YSpan& a, const YSpan& b) {
        return a.y0 < b.y0;
    });
    std::vector<YSpan> merged;
    for (const YSpan& sp : spans) {
        if (merged.empty() || sp.y0 - merged.back().y1 > yGapMin) {
            merged.push_back(sp);
        } else {
            merged.back().y1 = (std::max)(merged.back().y1, sp.y1);
        }
    }
    if (merged.size() < 2) return {};
    std::vector<std::vector<size_t>> groups(merged.size());
    for (size_t idx : indices) {
        const float cy = 0.5f * (segs[idx].bbox.y0 + segs[idx].bbox.y1);
        size_t best = 0;
        for (size_t gi = 0; gi < merged.size(); ++gi) {
            if (cy >= merged[gi].y0 - yGapMin * 0.5f && cy <= merged[gi].y1 + yGapMin * 0.5f) {
                best = gi;
                break;
            }
            if (cy > merged[gi].y1) best = gi;
        }
        groups[best].push_back(idx);
    }
    std::vector<std::vector<size_t>> nonEmpty;
    for (auto& g : groups) {
        if (!g.empty()) nonEmpty.push_back(std::move(g));
    }
    return nonEmpty.size() >= 2 ? nonEmpty : std::vector<std::vector<size_t>>{};
}

void orderSegmentsXYCut(
    const std::vector<ReadingSeg>& segs,
    const std::vector<size_t>& indices,
    float medH,
    int depth,
    std::vector<std::string>& outBlocks
) {
    if (indices.empty()) return;
    if (indices.size() <= 1 || depth > 24) {
        emitSingleColumnLines(segs, indices, medH, outBlocks);
        return;
    }

    float minX = segs[indices[0]].bbox.x0;
    float maxX = segs[indices[0]].bbox.x1;
    for (size_t idx : indices) {
        minX = (std::min)(minX, segs[idx].bbox.x0);
        maxX = (std::max)(maxX, segs[idx].bbox.x1);
    }
    const float regionW = maxX - minX;
    const float gutterMin = (std::max)(10.0f, 0.9f * medH);
    const float yTol = 0.15f * medH;
    const float yGapMin = (std::max)(2.0f, 0.35f * medH);

    // 1. Only Y-cut around wide spanning bands (e.g., full-width titles/abstracts)
    // so consecutive multi-column rows stay grouped together for X-column cutting.
    const auto yBands = splitByYBands(segs, indices, yTol, yGapMin);
    if (yBands.size() >= 2 && regionW > 180.0f) {
        auto isWideBand = [&](const std::vector<size_t>& band) {
            for (size_t idx : band) {
                if (segs[idx].bbox.x1 - segs[idx].bbox.x0 > 0.55f * regionW) {
                    return true;
                }
            }
            return false;
        };
        bool hasWideBand = false;
        bool hasNarrowBand = false;
        for (const auto& band : yBands) {
            if (isWideBand(band)) hasWideBand = true;
            else hasNarrowBand = true;
        }
        if (hasWideBand && hasNarrowBand) {
            std::vector<size_t> pendingNarrow;
            auto flushNarrow = [&]() {
                if (pendingNarrow.empty()) return;
                orderSegmentsXYCut(segs, pendingNarrow, medH, depth + 1, outBlocks);
                pendingNarrow.clear();
            };
            for (const auto& band : yBands) {
                if (isWideBand(band)) {
                    flushNarrow();
                    orderSegmentsXYCut(segs, band, medH, depth + 1, outBlocks);
                } else {
                    pendingNarrow.insert(pendingNarrow.end(), band.begin(), band.end());
                }
            }
            flushNarrow();
            return;
        }
    }

    // 2. Otherwise split cleanly along vertical column gutters (left to right).
    const auto xCols = splitByXColumns(segs, indices, gutterMin);
    if (xCols.size() >= 2) {
        for (const auto& col : xCols) {
            orderSegmentsXYCut(segs, col, medH, depth + 1, outBlocks);
        }
        return;
    }

    // 3. Fallback when wide spanning titles/abstracts slightly overlap column Y-ranges.
    if (regionW > 180.0f) {
        std::vector<size_t> wide;
        std::vector<size_t> narrow;
        for (size_t idx : indices) {
            if (segs[idx].bbox.x1 - segs[idx].bbox.x0 > 0.55f * regionW) {
                wide.push_back(idx);
            } else {
                narrow.push_back(idx);
            }
        }
        if (!wide.empty() && !splitByXColumns(segs, narrow, gutterMin).empty()) {
            std::sort(wide.begin(), wide.end(), [&](size_t a, size_t b) {
                return segs[a].bbox.y0 < segs[b].bbox.y0;
            });
            // Group wide segments into contiguous vertical bands to act as Y splitters.
            struct WideBand {
                float y0 = 0.0f;
                float y1 = 0.0f;
                std::vector<size_t> segsIdx;
            };
            std::vector<WideBand> wideBands;
            for (size_t wi : wide) {
                const fz_rect& r = segs[wi].bbox;
                if (wideBands.empty() || r.y0 - wideBands.back().y1 > 1.8f * medH) {
                    wideBands.push_back(WideBand{r.y0, r.y1, {wi}});
                } else {
                    wideBands.back().y1 = (std::max)(wideBands.back().y1, r.y1);
                    wideBands.back().segsIdx.push_back(wi);
                }
            }
            std::vector<std::vector<size_t>> narrowSlices(wideBands.size() + 1);
            for (size_t ni : narrow) {
                const float cy = 0.5f * (segs[ni].bbox.y0 + segs[ni].bbox.y1);
                size_t bucket = 0;
                while (bucket < wideBands.size() && cy > 0.5f * (wideBands[bucket].y0 + wideBands[bucket].y1)) {
                    ++bucket;
                }
                narrowSlices[bucket].push_back(ni);
            }
            for (size_t bi = 0; bi < wideBands.size(); ++bi) {
                if (!narrowSlices[bi].empty()) {
                    orderSegmentsXYCut(segs, narrowSlices[bi], medH, depth + 1, outBlocks);
                }
                emitSingleColumnLines(segs, wideBands[bi].segsIdx, medH, outBlocks);
            }
            if (!narrowSlices.back().empty()) {
                orderSegmentsXYCut(segs, narrowSlices.back(), medH, depth + 1, outBlocks);
            }
            return;
        }
    }

    // 4. Base case: single column region.
    emitSingleColumnLines(segs, indices, medH, outBlocks);
}

std::string extractAnnotQuote(
    const fz_stext_page* stext,
    const std::vector<fz_rect>& boxes
) {
    if (!stext || boxes.empty()) return {};
    std::string out;
    float prevCy = 0.0f;
    float prevX1 = 0.0f;
    float prevH = 10.0f;
    bool hasPrev = false;
    for (const fz_stext_block* blk = stext->first_block; blk; blk = blk->next) {
        if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
        for (const fz_stext_line* line = blk->u.t.first_line; line; line = line->next) {
            for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                const fz_rect cr = mupdf::ll_fz_rect_from_quad(ch->quad);
                const float cx = 0.5f * (cr.x0 + cr.x1);
                const float cy = 0.5f * (cr.y0 + cr.y1);
                bool inside = false;
                for (const fz_rect& b : boxes) {
                    if (cx >= b.x0 - 1.0f && cx <= b.x1 + 1.0f && cy >= b.y0 - 1.0f && cy <= b.y1 + 1.0f) {
                        inside = true;
                        break;
                    }
                }
                if (!inside) continue;
                const float h = (std::max)(4.0f, cr.y1 - cr.y0);
                if (hasPrev) {
                    if (std::fabs(cy - prevCy) > 0.55f * (std::max)(prevH, h)) {
                        out.push_back('\n');
                    } else if (cr.x0 - prevX1 > 0.25f * (std::max)(prevH, h) &&
                               !out.empty() && out.back() != ' ' && out.back() != '\n') {
                        out.push_back(' ');
                    }
                }
                appendUtf8Codepoint(out, ch->c);
                prevCy = cy;
                prevX1 = cr.x1;
                prevH = h;
                hasPrev = true;
            }
        }
    }
    return trimAscii(std::move(out));
}
} // namespace

extern "C" __declspec(dllexport) int leaflet_pdf_reading_order_text(
    const char* filename,
    int page_index,
    float ax,
    float ay,
    float bx,
    float by,
    char** out_utf8_text
) noexcept {
    if (!filename || page_index < 0 || !out_utf8_text) return 0;
    *out_utf8_text = nullptr;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        if (pdf_document* pdoc = mupdf::ll_pdf_specifics(doc.get())) {
            if (!mupdf::ll_pdf_has_permission(pdoc, FZ_PERMISSION_COPY)) {
                return 0;
            }
        }
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
        fz_stext_options opts{};
        opts.flags = FZ_STEXT_DEHYPHENATE | FZ_STEXT_MEDIABOX_CLIP;
        std::unique_ptr<fz_stext_page, StextDrop> stext(
            mupdf::ll_fz_new_stext_page_from_page(page.get(), &opts));
        if (!stext) return 0;

        const bool wholePage = (ax == bx && ay == by);
        const fz_rect selBox{
            (std::min)(ax, bx) + bounds.x0,
            (std::min)(ay, by) + bounds.y0,
            (std::max)(ax, bx) + bounds.x0,
            (std::max)(ay, by) + bounds.y0
        };

        std::vector<ReadingSeg> segs;
        std::vector<float> heights;
        for (const fz_stext_block* blk = stext->first_block; blk; blk = blk->next) {
            if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
            if (!wholePage && !rectsIntersect(blk->bbox, selBox)) continue;
            for (const fz_stext_line* line = blk->u.t.first_line; line; line = line->next) {
                if (!wholePage && !rectsIntersect(line->bbox, selBox)) continue;
                std::string segStr;
                fz_rect segBox{};
                bool hasSeg = false;
                auto flushSeg = [&]() {
                    if (!hasSeg) return;
                    std::string trimmed = trimAscii(segStr);
                    if (!trimmed.empty()) {
                        const float h = (std::max)(4.0f, segBox.y1 - segBox.y0);
                        heights.push_back(h);
                        segs.push_back(ReadingSeg{segBox, std::move(trimmed), h});
                    }
                    segStr.clear();
                    hasSeg = false;
                };
                for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                    const fz_rect cr = mupdf::ll_fz_rect_from_quad(ch->quad);
                    if (!wholePage && !rectsIntersect(cr, selBox)) continue;
                    const float curH = hasSeg ? (std::max)(4.0f, segBox.y1 - segBox.y0) : (std::max)(4.0f, cr.y1 - cr.y0);
                    const float splitGap = (std::max)(18.0f, 1.8f * curH);
                    if (hasSeg && cr.x0 - segBox.x1 > splitGap) {
                        flushSeg();
                    }
                    if (!hasSeg) {
                        segBox = cr;
                        hasSeg = true;
                    } else {
                        segBox.x0 = (std::min)(segBox.x0, cr.x0);
                        segBox.y0 = (std::min)(segBox.y0, cr.y0);
                        segBox.x1 = (std::max)(segBox.x1, cr.x1);
                        segBox.y1 = (std::max)(segBox.y1, cr.y1);
                    }
                    appendUtf8Codepoint(segStr, ch->c);
                }
                flushSeg();
            }
        }

        if (segs.empty()) {
            *out_utf8_text = dupStringBuffer("");
            return 1;
        }
        float medH = 10.0f;
        if (!heights.empty()) {
            std::sort(heights.begin(), heights.end());
            medH = heights[heights.size() / 2];
        }
        std::vector<size_t> allIdx(segs.size());
        for (size_t i = 0; i < segs.size(); ++i) allIdx[i] = i;
        std::vector<std::string> blocks;
        orderSegmentsXYCut(segs, allIdx, medH, 0, blocks);
        std::string result;
        for (const std::string& b : blocks) {
            if (b.empty()) continue;
            if (!result.empty()) result.append("\n\n");
            result.append(b);
        }
        *out_utf8_text = dupStringBuffer(result);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_page_annots(
    const char* filename,
    int page_index,
    char** out_json_utf8
) noexcept {
    if (!filename || page_index < 0 || !out_json_utf8) return 0;
    *out_json_utf8 = nullptr;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (page_index >= count) return 0;
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), page_index));
        if (!page) return 0;
        const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
        pdf_page* ppage = mupdf::ll_pdf_page_from_fz_page(page.get());
        if (!ppage) {
            *out_json_utf8 = dupStringBuffer("[]");
            return 1;
        }
        std::unique_ptr<fz_stext_page, StextDrop> stext;
        bool stextLoaded = false;

        std::string json = "[";
        bool first = true;
        int emitted = 0;
        for (pdf_annot* a = mupdf::ll_pdf_first_annot(ppage); a && emitted < 2048; a = mupdf::ll_pdf_next_annot(a)) {
            const enum pdf_annot_type type = mupdf::ll_pdf_annot_type(a);
            const char* tname = annotTypeName(type);
            if (!tname) continue;
            pdf_obj* obj = mupdf::ll_pdf_annot_obj(a);
            const int xref = obj ? mupdf::ll_pdf_to_num(obj) : 0;
            const fz_rect r = mupdf::ll_pdf_bound_annot(a);
            const char* contents = nullptr;
            try {
                contents = mupdf::ll_pdf_annot_contents(a);
            } catch (...) {
                contents = nullptr;
            }
            const char* author = nullptr;
            const char* nm = nullptr;
            if (obj) {
                try {
                    if (pdf_obj* tObj = mupdf::ll_pdf_dict_gets(obj, "T")) {
                        author = mupdf::ll_pdf_to_text_string(tObj);
                    }
                } catch (...) {
                    author = nullptr;
                }
                try {
                    if (pdf_obj* nmObj = mupdf::ll_pdf_dict_gets(obj, "NM")) {
                        nm = mupdf::ll_pdf_to_text_string(nmObj);
                    }
                } catch (...) {
                    nm = nullptr;
                }
            }
            std::vector<fz_rect> quadBoxes;
            const bool isMarkup = (type == PDF_ANNOT_HIGHLIGHT ||
                                   type == PDF_ANNOT_UNDERLINE ||
                                   type == PDF_ANNOT_STRIKE_OUT ||
                                   type == PDF_ANNOT_SQUIGGLY);
            if (isMarkup) {
                try {
                    const int qc = mupdf::ll_pdf_annot_quad_point_count(a);
                    for (int qi = 0; qi < qc && qi < 128; ++qi) {
                        quadBoxes.push_back(mupdf::ll_fz_rect_from_quad(mupdf::ll_pdf_annot_quad_point(a, qi)));
                    }
                } catch (...) {
                }
            }
            std::string quote;
            if (isMarkup) {
                if (!stextLoaded) {
                    stextLoaded = true;
                    try {
                        fz_stext_options sopts{};
                        sopts.flags = FZ_STEXT_DEHYPHENATE | FZ_STEXT_MEDIABOX_CLIP;
                        stext.reset(mupdf::ll_fz_new_stext_page_from_page(page.get(), &sopts));
                    } catch (...) {
                        stext.reset();
                    }
                }
                if (stext) {
                    if (!quadBoxes.empty()) {
                        quote = extractAnnotQuote(stext.get(), quadBoxes);
                    } else {
                        quote = extractAnnotQuote(stext.get(), {r});
                    }
                }
            }
            if (!first) json.push_back(',');
            first = false;
            json.append("{\"xref\":");
            json.append(std::to_string(xref));
            json.append(",\"nm\":");
            appendJsonEscaped(json, nm ? nm : "");
            json.append(",\"type\":");
            appendJsonEscaped(json, tname);
            json.append(",\"rect\":");
            appendRectJson(json, r, bounds);
            json.append(",\"quads\":[");
            for (size_t qi = 0; qi < quadBoxes.size(); ++qi) {
                if (qi > 0) json.push_back(',');
                appendRectJson(json, quadBoxes[qi], bounds);
            }
            json.append("],\"contents\":");
            appendJsonEscaped(json, contents ? contents : "");
            json.append(",\"author\":");
            appendJsonEscaped(json, author ? author : "");
            json.append(",\"quote\":");
            appendJsonEscaped(json, quote.c_str());
            try {
                int cn = 0;
                float c[4] = {};
                mupdf::ll_pdf_annot_color(a, &cn, c);
                if (cn > 0) {
                    float rgb[3] = {0.0f, 0.0f, 0.0f};
                    if (cn == 1) {
                        rgb[0] = rgb[1] = rgb[2] = std::clamp(c[0], 0.0f, 1.0f);
                    } else if (cn == 3) {
                        rgb[0] = std::clamp(c[0], 0.0f, 1.0f);
                        rgb[1] = std::clamp(c[1], 0.0f, 1.0f);
                        rgb[2] = std::clamp(c[2], 0.0f, 1.0f);
                    } else if (cn == 4) {
                        const float k = std::clamp(c[3], 0.0f, 1.0f);
                        rgb[0] = std::clamp((1.0f - c[0]) * (1.0f - k), 0.0f, 1.0f);
                        rgb[1] = std::clamp((1.0f - c[1]) * (1.0f - k), 0.0f, 1.0f);
                        rgb[2] = std::clamp((1.0f - c[2]) * (1.0f - k), 0.0f, 1.0f);
                    }
                    json.append(",\"color\":[");
                    json.append(std::to_string(rgb[0]));
                    json.push_back(',');
                    json.append(std::to_string(rgb[1]));
                    json.push_back(',');
                    json.append(std::to_string(rgb[2]));
                    json.push_back(']');
                }
            } catch (...) {}
            try {
                const float bw = mupdf::ll_pdf_annot_border_width(a);
                if (std::isfinite(bw) && bw >= 0.0f) {
                    json.append(",\"width\":");
                    json.append(std::to_string(bw));
                }
            } catch (...) {}
            try {
                float opVal = mupdf::ll_pdf_annot_opacity(a);
                if (std::isfinite(opVal)) {
                    opVal = std::clamp(opVal, 0.0f, 1.0f);
                    json.append(",\"opacity\":");
                    json.append(std::to_string(opVal));
                }
            } catch (...) {}
            json.push_back('}');
            ++emitted;
        }
        json.push_back(']');
        *out_json_utf8 = dupStringBuffer(json);
        return 1;
    } catch (...) {
        return 0;
    }
}

namespace {
struct SearchDocHandle {
    std::unique_ptr<fz_document, DocDrop> doc;
    int pageCount = 0;
};
} // namespace

extern "C" __declspec(dllexport) void* leaflet_pdf_search_open(const char* filename) noexcept {
    if (!filename || filename[0] == '\0') return nullptr;
    try {
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthRawDoc(filename);
        if (!doc) return nullptr;
        if (mupdf::ll_fz_is_document_reflowable(doc.get())) {
            applyReflowLayout(doc.get(), layoutSpecFor(filename));
        }
        const int count = mupdf::ll_fz_count_pages(doc.get());
        auto* h = new SearchDocHandle();
        h->doc = std::move(doc);
        h->pageCount = count;
        return h;
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_search_chunk(
    void* handle,
    const char* query_utf8,
    int start_page,
    int end_page,
    int max_hits,
    char** out_json_utf8
) noexcept {
    if (!handle || !query_utf8 || !out_json_utf8) return 0;
    *out_json_utf8 = nullptr;
    if (query_utf8[0] == '\0' || max_hits <= 0) {
        *out_json_utf8 = dupStringBuffer("[]");
        return 1;
    }
    try {
        auto* h = static_cast<SearchDocHandle*>(handle);
        const int fromP = (std::max)(0, start_page);
        const int toP = (std::min)(h->pageCount, end_page);
        std::string json = "[";
        bool first = true;
        int total = 0;
        const int hitCap = (std::min)(max_hits, 2000);
        for (int p = fromP; p < toP && total < hitCap; ++p) {
            std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(h->doc.get(), p));
            if (!page) continue;
            const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
            std::unique_ptr<fz_stext_page, StextDrop> stext(
                mupdf::ll_fz_new_stext_page_from_page(page.get(), nullptr));
            if (!stext) continue;
            const int pageCap = std::clamp(hitCap - total, 1, 256);
            std::vector<fz_quad> quads(static_cast<size_t>(pageCap));
            std::vector<int> hitMarks(static_cast<size_t>(pageCap), 0);
            const int found = mupdf::ll_fz_search_stext_page(
                stext.get(), query_utf8, hitMarks.data(), quads.data(), pageCap);
            const int n = (found > 0) ? (std::min)(found, pageCap) : 0;
            for (int i = 0; i < n && total < hitCap; ++i) {
                const fz_rect r = mupdf::ll_fz_rect_from_quad(quads[static_cast<size_t>(i)]);
                if (!first) json.push_back(',');
                first = false;
                json.append("{\"p\":");
                json.append(std::to_string(p));
                json.append(",\"r\":[");
                char numBuf[128];
                std::snprintf(
                    numBuf, sizeof(numBuf), "%.2f,%.2f,%.2f,%.2f",
                    r.x0 - bounds.x0, r.y0 - bounds.y0, r.x1 - bounds.x0, r.y1 - bounds.y0);
                json.append(numBuf);
                json.append("]}");
                ++total;
            }
        }
        json.push_back(']');
        *out_json_utf8 = dupStringBuffer(json);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) void leaflet_pdf_search_close(void* handle) noexcept {
    delete static_cast<SearchDocHandle*>(handle);
}

extern "C" __declspec(dllexport) int leaflet_pdf_set_layout(
    const char* filename,
    float width,
    float height,
    float font_size,
    const char* user_css
) noexcept {
    if (!filename || filename[0] == '\0') return 0;
    try {
        LayoutSpec spec;
        spec.width = std::clamp(std::isfinite(width) ? width : 520.0f, 160.0f, 2000.0f);
        spec.height = std::clamp(std::isfinite(height) ? height : 740.0f, 160.0f, 2400.0f);
        spec.fontSize = std::clamp(std::isfinite(font_size) ? font_size : 13.0f, 6.0f, 48.0f);
        spec.userCss = user_css ? std::string(user_css) : std::string();
        spec.cssHash = fnv1aHash(spec.userCss);
        const std::string key = normalizeKey(filename);
        std::lock_guard<std::mutex> lock(gLayoutMu);
        gLayouts[key] = std::move(spec);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) void leaflet_pdf_evict_doc(const char* filename) noexcept {
    if (!filename || filename[0] == '\0') return;
    try {
        const std::string key = normalizeKey(filename);
        {
            std::lock_guard<std::mutex> lock(gReflowCacheMu);
            for (auto it = gReflowCache.begin(); it != gReflowCache.end();) {
                if ((*it)->key == key) {
                    it = gReflowCache.erase(it);
                } else {
                    ++it;
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(gLayoutMu);
            gLayouts.erase(key);
        }
    } catch (...) {
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_is_reflowable(const char* filename) noexcept {
    if (!filename || filename[0] == '\0') return 0;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        return mupdf::ll_fz_is_document_reflowable(doc.get()) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

namespace {
std::string normalizeNoWhitespaceUtf8(fz_stext_page* stext) {
    if (!stext) return {};
    std::string out;
    for (fz_stext_block* b = stext->first_block; b; b = b->next) {
        if (b->type != FZ_STEXT_BLOCK_TEXT) continue;
        for (fz_stext_line* l = b->u.t.first_line; l; l = l->next) {
            for (fz_stext_char* c = l->first_char; c; c = c->next) {
                const int cp = c->c;
                if (cp <= 0x20 || cp == 0xA0 || cp == 0x3000) continue;
                char buf[8];
                const int n = mupdf::ll_fz_runetochar(buf, cp);
                if (n > 0) out.append(buf, static_cast<size_t>(n));
            }
        }
    }
    return out;
}

std::string extractPageAnchorText(fz_document* doc, int pageIndex) {
    if (!doc || pageIndex < 0) return {};
    try {
        std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc, pageIndex));
        if (!page) return {};
        std::unique_ptr<fz_stext_page, StextDrop> stext(
            mupdf::ll_fz_new_stext_page_from_page(page.get(), nullptr));
        std::string norm = normalizeNoWhitespaceUtf8(stext.get());
        // Keep up to 36 UTF-8 code points (skipping nothing) for stable matching.
        size_t bytes = 0;
        int chars = 0;
        while (bytes < norm.size() && chars < 36) {
            const unsigned char ch = static_cast<unsigned char>(norm[bytes]);
            const size_t step = (ch < 0x80) ? 1 : (ch < 0xE0) ? 2 : (ch < 0xF0) ? 3 : 4;
            if (bytes + step > norm.size()) break;
            bytes += step;
            ++chars;
        }
        norm.resize(bytes);
        return (chars >= 4) ? norm : std::string();
    } catch (...) {
        return {};
    }
}

int findAnchorInChapter(fz_document* doc, int chapter, const std::string& anchor, double targetRatio) {
    if (!doc || chapter < 0 || anchor.empty()) return -1;
    try {
        const int chCount = mupdf::ll_fz_count_chapters(doc);
        if (chapter >= chCount) return -1;
        const int chPages = mupdf::ll_fz_count_chapter_pages(doc, chapter);
        const int scanLimit = (std::min)(chPages, 256);
        const double expectedLocal = std::clamp(targetRatio, 0.0, 1.0) * double((std::max)(1, chPages));
        int bestGlobal = -1;
        double bestDist = 1e9;
        for (int p = 0; p < scanLimit; ++p) {
            const fz_location loc{chapter, p};
            const int globalPage = mupdf::ll_fz_page_number_from_location(doc, loc);
            std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc, globalPage));
            if (!page) continue;
            std::unique_ptr<fz_stext_page, StextDrop> stext(
                mupdf::ll_fz_new_stext_page_from_page(page.get(), nullptr));
            const std::string norm = normalizeNoWhitespaceUtf8(stext.get());
            if (norm.find(anchor) != std::string::npos) {
                const double dist = std::fabs(double(p) - expectedLocal);
                if (dist < bestDist) {
                    bestDist = dist;
                    bestGlobal = globalPage;
                }
            }
        }
        return bestGlobal;
    } catch (...) {
    }
    return -1;
}
} // namespace

extern "C" __declspec(dllexport) int leaflet_pdf_relayout(
    const char* filename,
    int current_page,
    float new_w,
    float new_h,
    float new_font_size,
    const char* new_user_css,
    int* out_new_page,
    int* out_page_count,
    double* out_sizes_xy,
    int max_pages
) noexcept {
    if (!filename || filename[0] == '\0' || !out_page_count) return 0;
    *out_page_count = 0;
    if (out_new_page) *out_new_page = 0;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc || !mupdf::ll_fz_is_document_reflowable(doc.get())) return 0;
        const int oldCount = mupdf::ll_fz_count_pages(doc.get());
        const int clampedPage = (oldCount > 0) ? std::clamp(current_page, 0, oldCount - 1) : 0;

        LayoutSpec nextSpec;
        nextSpec.width = std::clamp(std::isfinite(new_w) ? new_w : 520.0f, 160.0f, 2000.0f);
        nextSpec.height = std::clamp(std::isfinite(new_h) ? new_h : 740.0f, 160.0f, 2400.0f);
        nextSpec.fontSize = std::clamp(std::isfinite(new_font_size) ? new_font_size : 13.0f, 6.0f, 48.0f);
        nextSpec.userCss = new_user_css ? std::string(new_user_css) : std::string();
        nextSpec.cssHash = fnv1aHash(nextSpec.userCss);

        const LayoutSpec prevSpec = doc.cached ? doc.cached->spec : layoutSpecFor(filename);
        const bool cssChanged = (prevSpec.cssHash != nextSpec.cssHash || prevSpec.userCss != nextSpec.userCss);

        const fz_location oldLoc = mupdf::ll_fz_location_from_page_number(doc.get(), clampedPage);
        const int oldChapterPages = (oldLoc.chapter >= 0)
            ? mupdf::ll_fz_count_chapter_pages(doc.get(), oldLoc.chapter)
            : 0;
        // fz_style_document rebuilds the HTML box DOM and invalidates fz_bookmark pointers:
        // carry fz_bookmark strictly across layout-only changes, and anchor on chapter text
        // when CSS changes.
        fz_bookmark mark = 0;
        std::string anchor;
        if (!cssChanged) {
            mark = mupdf::ll_fz_make_bookmark(doc.get(), oldLoc);
        } else {
            anchor = extractPageAnchorText(doc.get(), clampedPage);
        }

        applyReflowLayout(doc.get(), nextSpec, cssChanged);
        {
            std::lock_guard<std::mutex> lock(gLayoutMu);
            gLayouts[normalizeKey(filename)] = nextSpec;
        }
        if (doc.cached) {
            doc.cached->spec = nextSpec;
        }

        const int newCount = mupdf::ll_fz_count_pages(doc.get());
        *out_page_count = newCount;
        if (out_new_page && newCount > 0) {
            int resolved = 0;
            if (!cssChanged) {
                const fz_location newLoc = mupdf::ll_fz_lookup_bookmark(doc.get(), mark);
                resolved = mupdf::ll_fz_page_number_from_location(doc.get(), newLoc);
            } else {
                const double ratio = (oldChapterPages > 0)
                    ? (double(oldLoc.page) / double(oldChapterPages))
                    : 0.0;
                const int matched = findAnchorInChapter(doc.get(), oldLoc.chapter, anchor, ratio);
                if (matched >= 0) {
                    resolved = matched;
                } else {
                    const int newChapters = mupdf::ll_fz_count_chapters(doc.get());
                    if (oldLoc.chapter >= 0 && oldLoc.chapter < newChapters && oldChapterPages > 0) {
                        const int newChapterPages = mupdf::ll_fz_count_chapter_pages(doc.get(), oldLoc.chapter);
                        if (newChapterPages > 0) {
                            const int targetInChapter = std::clamp(
                                int(std::lround(ratio * double(newChapterPages))),
                                0,
                                newChapterPages - 1);
                            const fz_location chLoc{oldLoc.chapter, targetInChapter};
                            resolved = mupdf::ll_fz_page_number_from_location(doc.get(), chLoc);
                        }
                    } else if (clampedPage > 0 && oldCount > 1) {
                        const double docRatio = double(clampedPage) / double(oldCount);
                        resolved = int(std::lround(docRatio * double(newCount)));
                    }
                }
            }
            *out_new_page = std::clamp(resolved, 0, newCount - 1);
        }
        const int limit = (out_sizes_xy && max_pages > 0) ? (std::min)(newCount, max_pages) : 0;
        if (limit > 0 && newCount > 0) {
            std::unique_ptr<fz_page, PageDrop> page0(mupdf::ll_fz_load_page(doc.get(), 0));
            const fz_rect r = page0 ? mupdf::ll_fz_bound_page(page0.get()) : fz_rect{0, 0, nextSpec.width, nextSpec.height};
            const double pw = std::max(1.0, double(r.x1) - double(r.x0));
            const double ph = std::max(1.0, double(r.y1) - double(r.y0));
            for (int i = 0; i < limit; ++i) {
                out_sizes_xy[i * 2] = pw;
                out_sizes_xy[i * 2 + 1] = ph;
            }
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_pdf_convert_to_pdf(
    const char* filename,
    const char* out_pdf_path
) noexcept {
    if (!filename || filename[0] == '\0' || !out_pdf_path || out_pdf_path[0] == '\0') return 0;
    try {
        DocLease doc = openAndAuthDoc(filename);
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        if (count <= 0) return 0;
        std::unique_ptr<fz_document_writer, WriterDrop> writer(
            mupdf::ll_fz_new_document_writer(out_pdf_path, "pdf", ""));
        if (!writer) return 0;
        for (int i = 0; i < count; ++i) {
            std::unique_ptr<fz_page, PageDrop> page(mupdf::ll_fz_load_page(doc.get(), i));
            if (!page) return 0;
            const fz_rect bounds = mupdf::ll_fz_bound_page(page.get());
            fz_device* dev = mupdf::ll_fz_begin_page(writer.get(), bounds);
            if (!dev) return 0;
            const fz_matrix identity{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
            mupdf::ll_fz_run_page(page.get(), dev, identity, nullptr);
            mupdf::ll_fz_end_page(writer.get());
        }
        mupdf::ll_fz_close_document_writer(writer.get());
        return 1;
    } catch (...) {
        return 0;
    }
}

namespace {

std::string normalizeZipEntryPath(const char* raw) {
    if (!raw) return {};
    std::string out;
    out.reserve(std::strlen(raw));
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(raw); *p; ++p) {
        out.push_back(*p == '\\' ? '/' : static_cast<char>(*p));
    }
    while (!out.empty() && out.front() == '/') out.erase(out.begin());
    while (out.size() >= 2 && out[0] == '.' && out[1] == '/') out.erase(0, 2);
    return out;
}

bool equalsIgnoreCaseAscii(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace

extern "C" __declspec(dllexport) int leaflet_zip_read_entry(
    const char* archive_path,
    const char* entry_name,
    unsigned char** out_data,
    int* out_size
) noexcept {
    if (!archive_path || archive_path[0] == '\0' || !entry_name || entry_name[0] == '\0' ||
            !out_data || !out_size) {
        return 0;
    }
    *out_data = nullptr;
    *out_size = 0;
    constexpr size_t kMaxEntryBytes = 16u * 1024u * 1024u;
    try {
        std::unique_ptr<fz_archive, ArchiveDrop> arch(mupdf::ll_fz_open_zip_archive(archive_path));
        if (!arch) return 0;

        std::string resolved;
        if (mupdf::ll_fz_has_archive_entry(arch.get(), entry_name)) {
            resolved = entry_name;
        } else {
            const std::string target = normalizeZipEntryPath(entry_name);
            if (!target.empty()) {
                if (mupdf::ll_fz_has_archive_entry(arch.get(), target.c_str())) {
                    resolved = target;
                } else {
                    const int count = std::min(mupdf::ll_fz_count_archive_entries(arch.get()), 4096);
                    for (int i = 0; i < count; ++i) {
                        const char* listed = mupdf::ll_fz_list_archive_entry(arch.get(), i);
                        if (!listed) continue;
                        const std::string norm = normalizeZipEntryPath(listed);
                        if (equalsIgnoreCaseAscii(norm, target)) {
                            resolved = listed;
                            break;
                        }
                    }
                }
            }
        }
        if (resolved.empty()) return 0;

        std::unique_ptr<fz_buffer, BufferDrop> buf(
            mupdf::ll_fz_read_archive_entry(arch.get(), resolved.c_str()));
        if (!buf) return 0;
        unsigned char* data = nullptr;
        const size_t size = mupdf::ll_fz_buffer_storage(buf.get(), &data);
        if (!data || size == 0 || size > kMaxEntryBytes) return 0;

        auto copy = std::make_unique<unsigned char[]>(size);
        std::memcpy(copy.get(), data, size);
        *out_data = copy.release();
        *out_size = static_cast<int>(size);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" __declspec(dllexport) int leaflet_zip_list_entries(
    const char* archive_path,
    char** out_text,
    int* out_size
) noexcept {
    if (!archive_path || archive_path[0] == '\0' || !out_text || !out_size) {
        return 0;
    }
    *out_text = nullptr;
    *out_size = 0;
    constexpr int kMaxEntries = 4096;
    constexpr size_t kMaxTextBytes = 512u * 1024u;
    try {
        std::unique_ptr<fz_archive, ArchiveDrop> arch(mupdf::ll_fz_open_zip_archive(archive_path));
        if (!arch) return 0;
        const int count = std::min(mupdf::ll_fz_count_archive_entries(arch.get()), kMaxEntries);
        std::string text;
        for (int i = 0; i < count; ++i) {
            const char* entry = mupdf::ll_fz_list_archive_entry(arch.get(), i);
            if (!entry || entry[0] == '\0') continue;
            const size_t elen = std::strlen(entry);
            if (text.size() + elen + 1 > kMaxTextBytes) break;
            if (!text.empty()) text.push_back('\n');
            text.append(entry, elen);
        }
        auto copy = std::make_unique<unsigned char[]>(text.size() + 1);
        if (!text.empty()) {
            std::memcpy(copy.get(), text.data(), text.size());
        }
        copy[text.size()] = '\0';
        *out_text = reinterpret_cast<char*>(copy.release());
        *out_size = static_cast<int>(text.size());
        return 1;
    } catch (...) {
        return 0;
    }
}
