// Built against the exact headers/import library shipped with PyMuPDF.
#pragma warning(push)
#pragma warning(disable: 4100 4611) // Warnings in upstream inline headers only.
#include "mupdf/functions.h"
#pragma warning(pop)
#include <cstdint>
#include <cstdio>
#include <cstring>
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

std::unique_ptr<fz_document, DocDrop> openAndAuthDoc(const char* filename, bool* outNeedsPassword = nullptr) {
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename, &needsPw);
        if (needsPw) {
            if (out_needs_password) *out_needs_password = 1;
            return 1;
        }
        if (!doc) return 0;
        const int count = mupdf::ll_fz_count_pages(doc.get());
        *out_page_count = count;
        const int limit = (out_sizes_xy && max_pages > 0) ? (std::min)(count, max_pages) : 0;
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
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
        int hitMark = 0;
        const int found = mupdf::ll_fz_search_stext_page(
            stext.get(), query_utf8, &hitMark, quads.data(), cap);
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
        if (!doc) return 0;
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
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
    case PDF_ANNOT_FREE_TEXT: return "freetext";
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
        if (!doc) return 0;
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
        if (!doc) return 0;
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

        struct BlockText {
            fz_rect bbox;
            std::string text;
        };
        std::vector<BlockText> blocks;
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
                        blocks.push_back(BlockText{segBox, std::move(trimmed)});
                    }
                    segStr.clear();
                    hasSeg = false;
                };
                for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                    const fz_rect cr = mupdf::ll_fz_rect_from_quad(ch->quad);
                    if (!wholePage && !rectsIntersect(cr, selBox)) continue;
                    // Split wide horizontal gaps (> 24pt) into separate column segments.
                    if (hasSeg && cr.x0 - segBox.x1 > 24.0f) {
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

        // Group segments into columns by X-overlap (gap > 12pt starts a new column).
        std::vector<size_t> order(blocks.size());
        for (size_t i = 0; i < blocks.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t lhs, size_t rhs) {
            return blocks[lhs].bbox.x0 < blocks[rhs].bbox.x0;
        });
        struct Column {
            float x0 = 0.0f;
            float x1 = 0.0f;
            std::vector<size_t> indices;
        };
        std::vector<Column> columns;
        for (size_t idx : order) {
            const fz_rect& r = blocks[idx].bbox;
            bool placed = false;
            for (Column& col : columns) {
                const float overlap = (std::min)(col.x1, r.x1) - (std::max)(col.x0, r.x0);
                if (overlap >= -12.0f && ((overlap > 0.0f) || (r.x0 - col.x1 <= 12.0f))) {
                    col.x0 = (std::min)(col.x0, r.x0);
                    col.x1 = (std::max)(col.x1, r.x1);
                    col.indices.push_back(idx);
                    placed = true;
                    break;
                }
            }
            if (!placed) {
                columns.push_back(Column{r.x0, r.x1, {idx}});
            }
        }
        std::sort(columns.begin(), columns.end(), [](const Column& a, const Column& b) {
            return a.x0 < b.x0;
        });
        std::string result;
        for (Column& col : columns) {
            std::sort(col.indices.begin(), col.indices.end(), [&](size_t lhs, size_t rhs) {
                const float dy = blocks[lhs].bbox.y0 - blocks[rhs].bbox.y0;
                if (std::fabs(dy) > 2.0f) return dy < 0.0f;
                return blocks[lhs].bbox.x0 < blocks[rhs].bbox.x0;
            });
            std::string colStr;
            for (size_t idx : col.indices) {
                if (!colStr.empty()) colStr.push_back('\n');
                colStr.append(blocks[idx].text);
            }
            if (!colStr.empty()) {
                if (!result.empty()) result.append("\n\n");
                result.append(colStr);
            }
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
        std::unique_ptr<fz_document, DocDrop> doc = openAndAuthDoc(filename);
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
            if (!first) json.push_back(',');
            first = false;
            json.append("{\"xref\":");
            json.append(std::to_string(xref));
            json.append(",\"type\":");
            appendJsonEscaped(json, tname);
            json.append(",\"rect\":");
            appendRectJson(json, r, bounds);
            json.append(",\"quads\":[");
            const bool hasQuads = (type == PDF_ANNOT_HIGHLIGHT ||
                                   type == PDF_ANNOT_UNDERLINE ||
                                   type == PDF_ANNOT_STRIKE_OUT);
            if (hasQuads) {
                try {
                    const int qc = mupdf::ll_pdf_annot_quad_point_count(a);
                    for (int qi = 0; qi < qc && qi < 128; ++qi) {
                        if (qi > 0) json.push_back(',');
                        const fz_rect qr = mupdf::ll_fz_rect_from_quad(mupdf::ll_pdf_annot_quad_point(a, qi));
                        appendRectJson(json, qr, bounds);
                    }
                } catch (...) {
                }
            }
            json.append("],\"contents\":");
            appendJsonEscaped(json, contents ? contents : "");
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
