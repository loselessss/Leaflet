// MuPDF SDK adapter only. Scope selection and GPU compilation live in Rust.
#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <map>
#include <unordered_map>
#include <mutex>
#include <chrono>

namespace leaflet_scene {
thread_local std::string error;
constexpr size_t budget=512u*1024*1024;
const fz_matrix identity={1,0,0,1,0,0};
constexpr fz_color_params default_params={1,1,0,0};
struct Job;
struct Record {
    uint32_t ink_index=0;
    uint32_t kind=0,flags=0;
    fz_path* path=nullptr; fz_text* text=nullptr; fz_stroke_state* stroke=nullptr;
    fz_image* image=nullptr; fz_shade* shade=nullptr; fz_colorspace* cs=nullptr;
    fz_default_colorspaces* defaults=nullptr; fz_function* function=nullptr;
    fz_matrix matrix=identity,tile_basis=identity; fz_rect area={},scissor={},view={};
    fz_color_params params=default_params;
    float color[FZ_MAX_COLORS]={},alpha=1,xstep=0,ystep=0;
    int isolated=1,knockout=0,blend=0,id=0,doc_id=0,set=0,clear=0;
    bool raster_text=false;
    std::shared_ptr<Job> tile;
    ~Record() {
        mupdf::ll_fz_drop_path(path);mupdf::ll_fz_drop_text(text);
        mupdf::ll_fz_drop_stroke_state(stroke);mupdf::ll_fz_drop_image(image);
        mupdf::ll_fz_drop_shade(shade);mupdf::ll_fz_drop_colorspace(cs);
        mupdf::ll_fz_drop_default_colorspaces(defaults);mupdf::ll_fz_drop_function(function);
    }
};
struct GlyphOutline {Result path;bool even_odd=false;};
struct Job {std::vector<std::unique_ptr<Record>> records;Result metadata;bool failed=false;fz_rect page;
    // A preparation lane borrows the normalized records and the paint state.
    // Its source is pinned by the Rust handle for the lane's entire lifetime.
    const Job* captured_source=nullptr;
    Result ink_page;
    // Private to a preparation lane. Cache only the last profile to bound memory.
    fz_colorspace* lut_space=nullptr;
    unsigned lut_params=0;
    std::vector<unsigned char> cmyk_lut;
    struct PaintState {uint32_t index; const Record* defaults; int flags;};
    std::vector<PaintState> paint_states;
    const auto& read_records() const {return captured_source?captured_source->records:records;}
    const auto& read_paint_states() const {return captured_source?captured_source->paint_states:paint_states;}

    fz_document* owned_document=nullptr;fz_page* owned_page=nullptr;
    std::map<std::pair<fz_font*,int>,GlyphOutline> glyphs;size_t glyph_bytes=0;
    size_t record_limit=1048576;
    fz_cookie cookie={};bool count_only=false,mask_coverage=false;uint64_t score=0,operations=0;
    std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::time_point::max();
    ~Job(){
        records.clear();
        if(owned_document){
            mupdf::ll_fz_drop_page(owned_page);
            mupdf::ll_fz_drop_document(owned_document);
            // This worker owns one page. Release cached decodes before Rust
            // allocates the compiled scene and result buffers.
            mupdf::ll_fz_empty_store();
        }
    }};
struct Device {fz_device super;Job* job;};
std::unique_ptr<Record> placed_record(const Record& source,fz_matrix transform);
template<class T> void put(Result& out,const T& value) {
    if(out.bytes.size()+sizeof(T)>budget) throw std::runtime_error("native scene budget exceeded");
    auto* p=reinterpret_cast<const unsigned char*>(&value);out.bytes.insert(out.bytes.end(),p,p+sizeof(T));
}
void blob(Result& out,const unsigned char* p,size_t n) {
    if(n>budget-out.bytes.size())throw std::runtime_error("native scene budget exceeded");
    out.bytes.insert(out.bytes.end(),p,p+n);
}
void rect(Result& out,fz_rect r) {for(float x:{r.x0,r.y0,r.x1,r.y1})put(out,double(x));}
void matrix(Result& out,fz_matrix m) {for(float x:{m.a,m.b,m.c,m.d,m.e,m.f})put(out,double(x));}
void color(Record& r,fz_colorspace* cs,const float* c,float a,fz_color_params p) {
    r.cs=mupdf::ll_fz_keep_colorspace(cs);r.alpha=a;r.params=p;
    const int n=cs?mupdf::ll_fz_colorspace_n(cs):0;
    if(n<0||n>FZ_MAX_COLORS)throw std::runtime_error("invalid native color");
    if(c)std::copy(c,c+n,r.color);
}
template<class F> void capture(fz_device* d,uint32_t k,F f) noexcept {
    Job& job=*reinterpret_cast<Device*>(d)->job;if(job.failed)return;
    if(job.count_only){if(k<=18){++job.operations;job.score+=(k>=4&&k<=8)||k==13||k==15||k==17?8:k>=9&&k<=11?4:1;}return;}
    try {
        if((job.records.size()&63)==0&&std::chrono::steady_clock::now()>=job.deadline)throw std::runtime_error("GPU scene time budget exceeded");
        if(job.records.size()>=job.record_limit||job.records.size()>256*1024*1024/sizeof(Record))throw std::runtime_error("native command budget exceeded");
        auto r=std::make_unique<Record>();r->kind=k;f(*r);
        job.records.push_back(std::move(r));
    }catch(const std::exception& e){error=e.what();job.failed=true;job.cookie.abort=1;}catch(...){error="native capture failure";job.failed=true;job.cookie.abort=1;}
}
#define CB(name,args,kind,...) static void name args noexcept {capture(d,kind,[&](Record& r){__VA_ARGS__;});}
CB(fill_path,(fz_context*,fz_device* d,const fz_path* p,int eo,fz_matrix m,fz_colorspace* cs,const float* c,float a,fz_color_params cp),0,
    r.path=mupdf::ll_fz_keep_path(p);r.flags=eo;r.matrix=m;color(r,cs,c,a,cp);r.area=mupdf::ll_fz_bound_path(p,nullptr,m))
CB(stroke_path,(fz_context*,fz_device* d,const fz_path* p,const fz_stroke_state* s,fz_matrix m,fz_colorspace* cs,const float* c,float a,fz_color_params cp),1,
    r.path=mupdf::ll_fz_keep_path(p);r.stroke=mupdf::ll_fz_keep_stroke_state(s);r.matrix=m;color(r,cs,c,a,cp);r.area=mupdf::ll_fz_bound_path(p,s,m))
CB(clip_path,(fz_context*,fz_device* d,const fz_path* p,int eo,fz_matrix m,fz_rect sc),2,
    r.path=mupdf::ll_fz_keep_path(p);r.flags=eo;r.matrix=m;r.scissor=sc;r.area=mupdf::ll_fz_bound_path(p,nullptr,m))
CB(clip_stroke_path,(fz_context*,fz_device* d,const fz_path* p,const fz_stroke_state* s,fz_matrix m,fz_rect sc),3,
    r.path=mupdf::ll_fz_keep_path(p);r.stroke=mupdf::ll_fz_keep_stroke_state(s);r.matrix=m;r.scissor=sc;r.area=mupdf::ll_fz_bound_path(p,s,m))
CB(fill_text,(fz_context*,fz_device* d,const fz_text* t,fz_matrix m,fz_colorspace* cs,const float* c,float a,fz_color_params cp),4,
    r.text=mupdf::ll_fz_keep_text(t);r.matrix=m;color(r,cs,c,a,cp);r.area=mupdf::ll_fz_bound_text(t,nullptr,m))
CB(stroke_text,(fz_context*,fz_device* d,const fz_text* t,const fz_stroke_state* s,fz_matrix m,fz_colorspace* cs,const float* c,float a,fz_color_params cp),5,
    r.text=mupdf::ll_fz_keep_text(t);r.stroke=mupdf::ll_fz_keep_stroke_state(s);r.matrix=m;color(r,cs,c,a,cp);r.area=mupdf::ll_fz_bound_text(t,s,m))
CB(clip_text,(fz_context*,fz_device* d,const fz_text* t,fz_matrix m,fz_rect sc),6,
    r.text=mupdf::ll_fz_keep_text(t);r.matrix=m;r.scissor=sc;r.area=mupdf::ll_fz_bound_text(t,nullptr,m))
CB(clip_stroke_text,(fz_context*,fz_device* d,const fz_text* t,const fz_stroke_state* s,fz_matrix m,fz_rect sc),7,
    r.text=mupdf::ll_fz_keep_text(t);r.stroke=mupdf::ll_fz_keep_stroke_state(s);r.matrix=m;r.scissor=sc;r.area=mupdf::ll_fz_bound_text(t,s,m))
CB(fill_shade,(fz_context*,fz_device* d,fz_shade* s,fz_matrix m,float a,fz_color_params cp),8,
    r.shade=mupdf::ll_fz_keep_shade(s);r.matrix=m;r.alpha=a;r.params=cp;r.area=mupdf::ll_fz_bound_shade(s,m))
CB(fill_image,(fz_context*,fz_device* d,fz_image* i,fz_matrix m,float a,fz_color_params cp),9,
    r.image=mupdf::ll_fz_keep_image(i);r.matrix=m;r.alpha=a;r.params=cp;r.area=mupdf::ll_fz_transform_rect(fz_rect{0,0,1,1},m))
CB(fill_image_mask,(fz_context*,fz_device* d,fz_image* i,fz_matrix m,fz_colorspace* cs,const float* c,float a,fz_color_params cp),10,
    r.image=mupdf::ll_fz_keep_image(i);r.matrix=m;color(r,cs,c,a,cp);r.area=mupdf::ll_fz_transform_rect(fz_rect{0,0,1,1},m))
CB(clip_image_mask,(fz_context*,fz_device* d,fz_image* i,fz_matrix m,fz_rect sc),11,
    r.image=mupdf::ll_fz_keep_image(i);r.matrix=m;r.scissor=sc;r.area=mupdf::ll_fz_transform_rect(fz_rect{0,0,1,1},m))
CB(pop_clip,(fz_context*,fz_device* d),12,(void)r)
CB(begin_mask,(fz_context*,fz_device* d,fz_rect a,int lum,fz_colorspace* cs,const float* c,fz_color_params cp),13,
    r.area=a;r.flags=lum;color(r,cs,c,1,cp))
CB(end_mask,(fz_context*,fz_device* d,fz_function* fn),14,r.function=mupdf::ll_fz_keep_function(fn))
CB(begin_group,(fz_context*,fz_device* d,fz_rect a,fz_colorspace* cs,int iso,int ko,int blend,float alpha),15,
    r.area=a;r.cs=mupdf::ll_fz_keep_colorspace(cs);r.isolated=iso;r.knockout=ko;r.blend=blend;r.alpha=alpha;r.flags=uint32_t(iso)|(uint32_t(ko)<<1)|(uint32_t(blend)<<8)|(cs&&mupdf::ll_fz_colorspace_n(cs)==4?16u:0u))
CB(end_group,(fz_context*,fz_device* d),16,(void)r)
static int begin_tile(fz_context*,fz_device* d,fz_rect a,fz_rect v,float xs,float ys,fz_matrix m,int id,int docid) noexcept {
    capture(d,17,[&](Record& r){r.area=mupdf::ll_fz_transform_rect(a,m);r.scissor=a;r.view=v;r.xstep=xs;r.ystep=ys;r.matrix=m;r.id=id;r.doc_id=docid;});return 0;
}
CB(end_tile,(fz_context*,fz_device* d),18,(void)r)
CB(render_flags,(fz_context*,fz_device* d,int set,int clear),19,r.set=set;r.clear=clear)
CB(set_defaults,(fz_context*,fz_device* d,fz_default_colorspaces* cs),20,r.defaults=mupdf::ll_fz_keep_default_colorspaces(cs))
#undef CB
void dispatch(const Record& r,fz_device* d) {
    switch(r.kind) {
    case 0:mupdf::ll_fz_fill_path(d,r.path,int(r.flags),r.matrix,r.cs,r.color,r.alpha,r.params);break;
    case 1:mupdf::ll_fz_stroke_path(d,r.path,r.stroke,r.matrix,r.cs,r.color,r.alpha,r.params);break;
    case 2:mupdf::ll_fz_clip_path(d,r.path,int(r.flags),r.matrix,r.scissor);break;
    case 3:mupdf::ll_fz_clip_stroke_path(d,r.path,r.stroke,r.matrix,r.scissor);break;
    case 4:mupdf::ll_fz_fill_text(d,r.text,r.matrix,r.cs,r.color,r.alpha,r.params);break;
    case 5:mupdf::ll_fz_stroke_text(d,r.text,r.stroke,r.matrix,r.cs,r.color,r.alpha,r.params);break;
    case 6:mupdf::ll_fz_clip_text(d,r.text,r.matrix,r.scissor);break;
    case 7:mupdf::ll_fz_clip_stroke_text(d,r.text,r.stroke,r.matrix,r.scissor);break;
    case 8:mupdf::ll_fz_fill_shade(d,r.shade,r.matrix,r.alpha,r.params);break;
    case 9:mupdf::ll_fz_fill_image(d,r.image,r.matrix,r.alpha,r.params);break;
    case 10:mupdf::ll_fz_fill_image_mask(d,r.image,r.matrix,r.cs,r.color,r.alpha,r.params);break;
    case 11:mupdf::ll_fz_clip_image_mask(d,r.image,r.matrix,r.scissor);break;
    case 12:mupdf::ll_fz_pop_clip(d);break;
    case 13:mupdf::ll_fz_begin_mask(d,r.area,int(r.flags),r.cs,r.color,r.params);break;
    case 14:mupdf::ll_fz_end_mask_tr(d,r.function);break;
    case 15:mupdf::ll_fz_begin_group(d,r.area,r.cs,r.isolated,r.knockout,r.blend,r.alpha);break;
    case 16:mupdf::ll_fz_end_group(d);break;
    case 17:(void)mupdf::ll_fz_begin_tile_tid(d,r.scissor,r.view,r.xstep,r.ystep,r.matrix,r.id,r.doc_id);break;
    case 18:mupdf::ll_fz_end_tile(d);break;
    case 19:mupdf::ll_fz_render_flags(d,r.set,r.clear);break;
    case 20:mupdf::ll_fz_set_default_colorspaces(d,r.defaults);break;
    case 21:
        (void)mupdf::ll_fz_begin_tile_tid(d,r.scissor,r.view,r.xstep,r.ystep,r.matrix,r.id,r.doc_id);
        {const auto placement=mupdf::ll_fz_concat(mupdf::ll_fz_invert_matrix(r.tile_basis),r.matrix);
        for(const auto& child:r.tile->records){auto placed=placed_record(*child,placement);dispatch(*placed,d);}}
        mupdf::ll_fz_end_tile(d);break;
    }
}
void event(Result& out,uint32_t kind,const Result& payload) {
    put(out,kind);put(out,uint64_t(payload.bytes.size()));blob(out,payload.bytes.data(),payload.bytes.size());++out.count;
}
size_t pixmap_payload_size(const fz_pixmap& pixmap) {
    if(pixmap.w<=0||pixmap.h<=0||pixmap.n==0)throw std::runtime_error("invalid native pixmap");
    const size_t row=size_t(pixmap.w)*pixmap.n;
    if(row>size_t(PTRDIFF_MAX)||pixmap.stride<ptrdiff_t(row)||row>budget/size_t(pixmap.h))
        throw std::runtime_error("invalid native pixmap layout");
    return row*size_t(pixmap.h);
}
void append_pixmap(Result& out,const fz_pixmap& pixmap,size_t size) {
    const size_t row=size/size_t(pixmap.h);
    if(pixmap.stride==ptrdiff_t(row)){
        blob(out,pixmap.samples,size);
        return;
    }
    for(int y=0;y<pixmap.h;++y)blob(out,pixmap.samples+y*pixmap.stride,row);
}
void pixmap_event(Result& out,uint32_t kind,const Result& header,const fz_pixmap& pixels,
                  const fz_pixmap* mask=nullptr) {
    const auto pixel_bytes=pixmap_payload_size(pixels);
    const auto mask_bytes=mask?pixmap_payload_size(*mask):0;
    put(out,kind);put(out,uint64_t(header.bytes.size()+pixel_bytes+mask_bytes));
    blob(out,header.bytes.data(),header.bytes.size());
    append_pixmap(out,pixels,pixel_bytes);
    if(mask)append_pixmap(out,*mask,mask_bytes);
    ++out.count;
}
void mask_begin_event(Result& out,fz_rect area,bool luminosity=false,uint32_t background=0) {
    Result p;rect(p,area);put(p,uint32_t(luminosity));put(p,background);event(out,13,p);
}
void mask_end_event(Result& out,fz_function* transfer=nullptr) {
    Result p;put(p,uint32_t(transfer?256:0));
    if(transfer)for(int i=0;i<256;++i){const float input=float(i)/255;float output=0;
        mupdf::ll_fz_eval_function(transfer,&input,1,&output,1);put(p,double(std::clamp(output,0.f,1.f)));}
    event(out,14,p);
}
Result path_bytes(const fz_path* p) {
    Result result;const fz_path_walker walker={move,line,cubic,close,nullptr,nullptr,nullptr,nullptr};
    mupdf::ll_fz_walk_path(p,&walker,&result);if(result.failed)throw std::runtime_error("native path budget");return result;
}
void palette_token(float* rgb,uint32_t id){
    const uint32_t packed=0x800000u|id;
    for(int i=0;i<3;++i)rgb[i]=float((packed>>(16-i*8))&255)/255.f;
}
void path_event(Result& out,const Record& r,const Result& path,fz_matrix m,bool groupable=false,uint64_t reference=UINT64_MAX) {
    Result payload;matrix(payload,m);put(payload,r.flags);put(payload,reference==UINT64_MAX?uint32_t(groupable):2u);
    float rgb[3]={};if(r.ink_index)palette_token(rgb,r.ink_index);else if(r.cs)mupdf::ll_fz_convert_color(r.cs,r.color,mupdf::ll_fz_device_rgb(),rgb,nullptr,r.params);
    for(float x:rgb)put(payload,double(x));put(payload,double(r.alpha));
    if(r.stroke) {
        const auto& s=*r.stroke;for(int x:{int(s.start_cap),int(s.dash_cap),int(s.end_cap),int(s.linejoin)})put(payload,uint32_t(x));
        put(payload,double(s.linewidth));put(payload,double(s.miterlimit));put(payload,double(s.dash_phase));
        if(s.dash_len<0||s.dash_len>4096)throw std::runtime_error("native dash budget");
        put(payload,uint32_t(s.dash_len));for(int i=0;i<s.dash_len;++i)put(payload,double(s.dash_list[i]));
    }
    if(reference!=UINT64_MAX)put(payload,reference);
    else {put(payload,uint64_t(path.bytes.size()));blob(payload,path.bytes.data(),path.bytes.size());}
    event(out,r.kind,payload);
}
struct PixDrop {void operator()(fz_pixmap* p)const{mupdf::ll_fz_drop_pixmap(p);}};
struct DevDrop {void operator()(fz_device* d)const{mupdf::ll_fz_drop_device(d);}};
bool gradient(const fz_shade* s) {
    return s&&s->function&&s->function_stride>=mupdf::ll_fz_colorspace_n(s->colorspace)&&
        (s->type==FZ_LINEAR||(s->type==FZ_RADIAL&&std::abs(s->u.l_or_r.coords[0][2])<=1e-6f&&s->u.l_or_r.coords[1][2]>1e-6f));
}
static void index_paint_states(Job& job) {
    const Record* defaults=nullptr;
    int flags=0;
    for(uint32_t i=0;i<job.records.size();++i){
        const auto& record=*job.records[i];
        if(record.kind==20)defaults=&record;
        else if(record.kind==19)flags=(flags|record.set)&~record.clear;
        else continue;
        job.paint_states.push_back({i,defaults,flags});
    }
}
static void replay_paint_state(const Job& job,uint32_t start,fz_device* device) {
    const auto& states=job.read_paint_states();
    const auto next=std::lower_bound(states.begin(),states.end(),start,
        [](const Job::PaintState& state,uint32_t index){return state.index<index;});
    int flags=0;
    if(next!=states.begin()){
        const auto& state=*(next-1);
        if(state.defaults)dispatch(*state.defaults,device);
        flags=state.flags;
    }
    mupdf::ll_fz_render_flags(device,flags,~flags);
}
// Request mode 2 captures actual mask coverage, including luminosity and transfer.
void raster(Job& job,Result& out,uint32_t start,uint32_t end,uint32_t mode,fz_rect area,double scale) {
    if(!(scale>0&&scale<=64)||!std::isfinite(scale))throw std::runtime_error("invalid raster scale");
    const double aw=std::max(0.,double(area.x1)-area.x0),ah=std::max(0.,double(area.y1)-area.y0);
    if(aw>0&&ah>0)scale=std::min({scale,8190./std::max(aw,ah),std::sqrt(8.*1024*1024/(aw*ah))*.98});
    const fz_matrix transform={float(scale),0,0,float(scale),0,0};
    fz_irect box=mupdf::ll_fz_round_rect(mupdf::ll_fz_transform_rect(area,transform));
    const int64_t w=int64_t(box.x1)-box.x0,h=int64_t(box.y1)-box.y0;
    if(w<=0||h<=0){if(mode==2||mode==3){mask_begin_event(out,area);mask_end_event(out);}return;}
    if(w>32768||h>32768||w*h>16*1024*1024)throw std::runtime_error("native raster budget");
    std::unique_ptr<fz_pixmap,PixDrop> pix(mupdf::ll_fz_new_pixmap_with_bbox(mupdf::ll_fz_device_rgb(),box,nullptr,1));
    mupdf::ll_fz_clear_pixmap(pix.get());
    if(mode==7||mode==8)mupdf::ll_fz_clear_pixmap_with_value(pix.get(),255);
    std::unique_ptr<fz_device,DevDrop> dev(mupdf::ll_fz_new_draw_device(transform,pix.get()));
    // Restore paint state preceding the selected range without replaying its ink.
    replay_paint_state(job,(mode==7?0:start),dev.get());
    for(uint32_t i=mode==7?0:start;i<=end;++i){
        const auto& r=*job.read_records()[i];
        if(mode==8&&r.kind==15&&r.cs)
            mupdf::ll_fz_begin_group(dev.get(),r.area,mupdf::ll_fz_device_rgb(),r.isolated,r.knockout,r.blend,r.alpha);
        else dispatch(r,dev.get());
    }
    if(mode==7){int clips=0;
        for(uint32_t i=0;i<=end;++i){const auto k=job.read_records()[i]->kind;
            if(k==2||k==3||k==6||k==7||k==11||k==13)++clips;else if(k==12)--clips;}
        while(clips-->0)mupdf::ll_fz_pop_clip(dev.get());}
    if(mode==2||mode==3) {
        std::unique_ptr<fz_path,void(*)(const fz_path*)> white(mupdf::ll_fz_new_path(),mupdf::ll_fz_drop_path);
        mupdf::ll_fz_rectto(white.get(),area.x0,area.y0,area.x1,area.y1);const float c[]={1,1,1};
        mupdf::ll_fz_fill_path(dev.get(),white.get(),0,identity,mupdf::ll_fz_device_rgb(),c,1,default_params);
        mupdf::ll_fz_pop_clip(dev.get());
    }
    mupdf::ll_fz_close_device(dev.get());
    if(pix->n!=4||pix->stride<w*4)throw std::runtime_error("native raster layout");
    if(mode==2||mode==3)mask_begin_event(out,area);
    Result p;matrix(p,fz_matrix{float(w/scale),0,0,float(h/scale),float(box.x0/scale),float(box.y0/scale)});
    uint32_t preparation=0;const auto source_kind=job.read_records()[start]->kind;
    // High image-flag bits describe actual preparation, not GPU drawing.
    if(source_kind==8)preparation|=0x100;       // CPU shading bitmap.
    if(source_kind==15)preparation|=0x200;     // CPU composite region.
    if(mode==7||mode==8)preparation|=0x200;
    if(source_kind==17||source_kind==21)preparation|=0x4000; // CPU pattern bitmap.
    if(source_kind>=4&&source_kind<=7)preparation|=0x1000; // Glyph fallback.
    if(mode==2||mode==3||source_kind==13)preparation|=0x400; // Mask coverage.
    if(source_kind==13&&mode==1)preparation|=0x800; // Single image alpha.
    put(p,uint32_t(w));put(p,uint32_t(h));put(p,uint32_t(w*4));put(p,uint32_t(1)|preparation);
    pixmap_event(out,mode==7?23u:9u,p,*pix);
    if(mode==2||mode==3)mask_end_event(out);
}
bool jpeg_rgb(fz_colorspace* cs) {
    auto* rgb=mupdf::ll_fz_device_rgb();if(cs==rgb)return true;
#if FZ_ENABLE_ICC
    // An explicit copy of the engine's sRGB profile is also an identity
    // conversion. Other RGB profiles must retain MuPDF color management.
    return cs&&cs->type==FZ_COLORSPACE_RGB&&(cs->flags&FZ_COLORSPACE_IS_ICC)&&
        (rgb->flags&FZ_COLORSPACE_IS_ICC)&&!std::memcmp(cs->u.icc.md5,rgb->u.icc.md5,16);
#else
    return false;
#endif
}
// Only unmodified, opaque RGB DCT images may bypass MuPDF decoding.
// PDF Decode arrays, masks, CMYK and non-sRGB profiles use the old path.
bool image_mask_clipped(const Job& job,const Record& r,uint32_t start) {
    if(!r.image||!r.image->mask)return false;
    std::vector<const Record*> clips;
    for(uint32_t i=0;i<start;++i){const auto& previous=*job.read_records()[i];
        if(previous.kind==2||previous.kind==3||previous.kind==6||previous.kind==7||previous.kind==11||previous.kind==13)clips.push_back(&previous);
        else if(previous.kind==12&&!clips.empty())clips.pop_back();}
    for(const auto* clip:clips)if(clip->kind==11&&clip->image==r.image->mask){
        const auto& a=clip->matrix;const auto& b=r.matrix;
        if(a.a==b.a&&a.b==b.b&&a.c==b.c&&a.d==b.d&&a.e==b.e&&a.f==b.f)return true;
    }
    return false;
}
bool jpeg_image(Job& job,Result& out,const Record& r,uint32_t start,size_t fallback_bytes,double coverage,uint32_t target_w,uint32_t target_h) {
    const auto* im=r.image;
    if(r.kind!=9||r.alpha!=1||im->n!=3||im->bpc!=8||(im->mask&&!image_mask_clipped(job,r,start))||im->imagemask||im->use_colorkey||im->use_decode||
        !jpeg_rgb(im->colorspace)||im->w<=0||im->h<=0||im->w>8192||im->h>8192||
        uint64_t(im->w)*im->h>16*1024*1024||coverage<.999999)return false;
    const uint64_t decoded=uint64_t(target_w)*target_h*4;
    if(decoded>64*1024*1024||decoded>fallback_bytes)return false;
    auto* compressed=mupdf::ll_fz_compressed_image_buffer(r.image);
    if(!compressed||compressed->params.type!=FZ_IMAGE_JPEG||compressed->params.u.jpeg.color_transform==0)return false;
    unsigned char* bytes=nullptr;const auto size=mupdf::ll_fz_buffer_storage(compressed->buffer,&bytes);
    // Keep the native JPEG path even when a tiny BGRA preview is smaller.
    // The original compressed source remains available for subsequent zooms.
    if(size<4||size>32*1024*1024||bytes[0]!=255||bytes[1]!=216)return false;
    // Reject RGB-coded JPEGs and malformed/mismatched headers before choosing
    // the WIC YCbCr path. WIC and PDF use the same encoded sampling grid.
    bool frame=false;
    for(size_t at=2;at+4<=size;){
        if(bytes[at++]!=255)return false;
        while(at<size&&bytes[at]==255)++at;if(at>=size)return false;
        const auto marker=bytes[at++];if(marker==0xda)break;
        if(marker==0xd9||marker==0||at+2>size)return false;
        const size_t length=size_t(bytes[at])*256+bytes[at+1];if(length<2||length>size-at)return false;
        if(marker==0xc0||marker==0xc2){
            if(length!=17||bytes[at+2]!=8||int(bytes[at+3])*256+bytes[at+4]!=im->h||
                int(bytes[at+5])*256+bytes[at+6]!=im->w||bytes[at+7]!=3||
                bytes[at+8]!=1||bytes[at+11]!=2||bytes[at+14]!=3)return false;
            frame=true;
        }else if(marker==0xee&&length>=14&&!std::memcmp(bytes+at+2,"Adobe",5)&&bytes[at+13]!=1)return false;
        at+=length;
    }
    if(!frame)return false;
    bool defaults_ok=true;
    for(uint32_t i=0;i<start;++i)if(job.read_records()[i]->kind==20){
        auto* cs=mupdf::ll_fz_default_rgb(job.read_records()[i]->defaults);defaults_ok=!cs||jpeg_rgb(cs);}
    if(!defaults_ok)return false;
    Result p;matrix(p,r.matrix);put(p,uint32_t(im->w));put(p,uint32_t(im->h));put(p,target_w);put(p,target_h);put(p,uint64_t(size));blob(p,bytes,size);
    event(out,24,p);return true;
}
// SDK-only image decode/resampling. Rust owns packing and resource deduplication;
// ICC conversion and independent alpha coverage are evaluated by Direct2D.
bool color_image(Job& job,Result& out,const Record& r,uint32_t start,fz_rect local,double tw,double th,int x0,int y0,int x1,int y1) {
    // DX12 uses the image decoder for ICC and coverage before GPU upload.
    static const bool decoder_color = [] {
        char value[2]{};
        size_t length = 0;
        return getenv_s(&length, value, sizeof(value), "LEAFLET_DX12_COLOR_IMPORT") == 0 &&
            length == 2 && value[0] == '1';
    }();
    static const bool gpu_cmyk = [] {
        char value[2]{}; size_t length=0;
        return getenv_s(&length,value,sizeof(value),"LEAFLET_DX12_CMYK")==0 && length==2 && value[0]=='1';
    }();
    if (decoder_color && (!gpu_cmyk || r.image->n!=4 || job.mask_coverage)) return false;
    const uint32_t w=uint32_t(x1-x0),h=uint32_t(y1-y0);
    auto* im=r.image;
    if(r.kind!=9||im->imagemask||im->use_colorkey||im->bpc!=8||im->w<=0||im->h<=0||
        im->w>8192||im->h>8192||uint64_t(im->w)*im->h>16*1024*1024||uint64_t(w)*h>8*1024*1024)return false;
    auto* cs=im->colorspace;
    for(uint32_t i=0;i<start;++i)if(job.read_records()[i]->kind==20&&cs&&(cs->flags&FZ_COLORSPACE_IS_DEVICE)){
        auto* defaults=job.read_records()[i]->defaults;
        auto* effective=cs->type==FZ_COLORSPACE_CMYK?mupdf::ll_fz_default_cmyk(defaults):mupdf::ll_fz_default_rgb(defaults);
        if(effective)cs=effective;
    }
    if(!cs||(cs->type!=FZ_COLORSPACE_RGB&&cs->type!=FZ_COLORSPACE_CMYK)||
        (im->n!=3&&im->n!=4)||cs->n!=im->n)return false;
    auto* mask=im->mask;
    // MuPDF normally emits an explicit clip for an image's attached mask.
    // Preserve that GPU clip and never apply the same mask a second time.
    if(mask&&image_mask_clipped(job,r,start))mask=nullptr;
    if(decoder_color && (mask || cs->type!=FZ_COLORSPACE_CMYK || cs->n!=4))return false;
    if(mask&&(mask->n!=1||mask->mask||mask->use_colorkey||mask->w<=0||mask->h<=0||
        mask->w>8192||mask->h>8192||uint64_t(mask->w)*mask->h>16*1024*1024))return false;
    unsigned char* profile=nullptr;size_t profile_size=0;
#if FZ_ENABLE_ICC
    if(!jpeg_rgb(cs)){
        if(!(cs->flags&FZ_COLORSPACE_IS_ICC)||!cs->u.icc.buffer)return false;
        profile_size=mupdf::ll_fz_buffer_storage(cs->u.icc.buffer,&profile);
        if(profile_size<128||profile_size>4*1024*1024||!std::memcmp(profile+12,"spac",4)||!std::memcmp(profile+12,"nmcl",4))return false;
    }
#endif
    if(im->n==4&&!profile_size&&!decoder_color)return false;
    // Already-supported opaque sRGB JPEGs stay encoded through the pipeline.
    if(!mask&&!profile_size&&!decoder_color)return false;
    const auto decode=[&](fz_image* source){
        fz_irect subset={int(std::floor(std::clamp(double(local.x0),0.,1.)*source->w)),int(std::floor(std::clamp(double(local.y0),0.,1.)*source->h)),
            int(std::ceil(std::clamp(double(local.x1),0.,1.)*source->w)),int(std::ceil(std::clamp(double(local.y1),0.,1.)*source->h))};
        fz_matrix sample={float(tw),0,0,float(th),0,0};
        std::unique_ptr<fz_pixmap,PixDrop> pixels(mupdf::ll_fz_get_pixmap_from_image(source,&subset,&sample,nullptr,nullptr));
        if(!pixels)return pixels;
        const fz_irect clip={x0,y0,x1,y1};
        pixels.reset(mupdf::ll_fz_scale_pixmap(pixels.get(),sample.e,sample.f,sample.a,sample.d,&clip));
        return pixels;
    };
    auto pix=decode(im);
    if(!pix||pix->alpha||pix->n!=im->n)return false;
    if(!pix||pix->w!=int(w)||pix->h!=int(h)||pix->n!=im->n)return false;
    std::unique_ptr<fz_pixmap,PixDrop> coverage;
    if(mask){
        coverage=decode(mask);
        if(!coverage||coverage->n!=1)return false;
        if(!coverage||coverage->w!=int(w)||coverage->h!=int(h))return false;
    }
    if(decoder_color){
        constexpr int side=17*17;
        const unsigned key=unsigned(r.params.ri)+256u*unsigned(r.params.bp);
        if(job.lut_space!=cs || job.lut_params!=key || job.cmyk_lut.empty()){
            std::unique_ptr<fz_pixmap,PixDrop> grid(mupdf::ll_fz_new_pixmap(cs,side,side,nullptr,0));
            if(!grid || grid->n!=4)return false;
            for(int i=0;i<side*side;++i){
                auto* dst=grid->samples+(i/side)*grid->stride+(i%side)*4;
                int v=i;
                for(int k=0;k<4;++k,v/=17)dst[k]=static_cast<unsigned char>(((v%17)*255+8)/16);
            }
            std::unique_ptr<fz_pixmap,PixDrop> rgb(mupdf::ll_fz_convert_pixmap(
                grid.get(),mupdf::ll_fz_device_rgb(),nullptr,nullptr,r.params,0));
            if(!rgb || rgb->n!=3)return false;
            std::vector<unsigned char> table(8+side*side*4);
            std::memcpy(table.data(),"LF4DLUT1",8);
            for(int i=0;i<side*side;++i){
                const auto* src=rgb->samples+(i/side)*rgb->stride+(i%side)*3;
                auto* dst=table.data()+8+i*4;
                dst[0]=src[2];dst[1]=src[1];dst[2]=src[0];dst[3]=255;
            }
            job.cmyk_lut.swap(table);job.lut_space=cs;job.lut_params=key;
        }
        profile=job.cmyk_lut.data();profile_size=job.cmyk_lut.size();
    }
    const fz_matrix crop={float(w/tw),0,0,float(h/th),float(x0/tw),float(y0/th)};
    Result p;matrix(p,mupdf::ll_fz_concat(crop,r.matrix));put(p,double(r.alpha));put(p,uint32_t(im->interpolate)|2u);
    put(p,w);put(p,h);put(p,uint32_t(im->n));put(p,uint32_t(r.params.ri&3));put(p,uint32_t(mask?w:0));put(p,uint32_t(mask?h:0));
    put(p,uint64_t(profile_size));if(profile_size)blob(p,profile,profile_size);
    pixmap_event(out,26,p,*pix,coverage.get());return true;
}
// Images stay in their own sampling grid. Rasterizing a 2x2 source in page
// coordinates would add transparent borders and blur pixels when magnified.
void raster_image(Job& job,Result& out,uint32_t start,uint32_t end,fz_rect area,double density) {
    const Record* image=nullptr;
    for(uint32_t i=start;i<=end;++i)if(job.read_records()[i]->kind==9||job.read_records()[i]->kind==10){image=job.read_records()[i].get();break;}
    if(!image)throw std::runtime_error("image request without image");
    const auto m=image->matrix;
    const auto inverse=mupdf::ll_fz_invert_matrix(m);
    const auto local=mupdf::ll_fz_transform_rect(area,inverse);
    const double span_x=std::clamp(double(local.x1),0.,1.)-std::clamp(double(local.x0),0.,1.);
    const double span_y=std::clamp(double(local.y1),0.,1.)-std::clamp(double(local.y0),0.,1.);
    // Cap the uploaded crop, not the original image. High-zoom visible crops
    // retain their source pixels even for very long or skewed PDF images.
    double tw=std::max(1.,std::min({double(image->image->w),std::ceil(std::hypot(m.a,m.b)*density),8190./std::max(span_x,1e-12)}));
    double th=std::max(1.,std::min({double(image->image->h),std::ceil(std::hypot(m.c,m.d)*density),8190./std::max(span_y,1e-12)}));
    const double desired=(std::max(0.,span_x)*tw+2)*(std::max(0.,span_y)*th+2);
    if(desired>8.*1024*1024){const double factor=std::sqrt(8.*1024*1024/desired)*.98;
        tw=std::max(1.,tw*factor);th=std::max(1.,th*factor);}
    const int x0=int(std::floor(std::clamp(double(local.x0),0.,1.)*tw));
    const int y0=int(std::floor(std::clamp(double(local.y0),0.,1.)*th));
    const int x1=int(std::ceil(std::clamp(double(local.x1),0.,1.)*tw));
    const int y1=int(std::ceil(std::clamp(double(local.y1),0.,1.)*th));
    const int w=x1-x0,h=y1-y0;if(w<=0||h<=0)return;
    if(w>32768||h>32768||int64_t(w)*h>16*1024*1024)throw std::runtime_error("native image budget");
    if(job.mask_coverage&&image->image->n==1&&!image->image->mask&&uint64_t(w)*h<=8*1024*1024){
        auto* source=image->image;
        const fz_irect subset={int(std::floor(std::clamp(double(local.x0),0.,1.)*source->w)),int(std::floor(std::clamp(double(local.y0),0.,1.)*source->h)),
            int(std::ceil(std::clamp(double(local.x1),0.,1.)*source->w)),int(std::ceil(std::clamp(double(local.y1),0.,1.)*source->h))};
        fz_matrix sample={float(tw),0,0,float(th),0,0};
        std::unique_ptr<fz_pixmap,PixDrop> pixels(mupdf::ll_fz_get_pixmap_from_image(source,&subset,&sample,nullptr,nullptr));
        const fz_irect clip={x0,y0,x1,y1};
        if(pixels&&pixels->n==1)pixels.reset(mupdf::ll_fz_scale_pixmap(pixels.get(),sample.e,sample.f,sample.a,sample.d,&clip));
        if(pixels&&pixels->n==1&&pixels->w==w&&pixels->h==h){
            const fz_matrix crop={float(w/tw),0,0,float(h/th),float(x0/tw),float(y0/th)};
            Result p;matrix(p,mupdf::ll_fz_concat(crop,m));put(p,uint32_t(w));put(p,uint32_t(h));put(p,uint32_t(source->interpolate));
            pixmap_event(out,27,p,*pixels);return;
        }
    }
    if(start==end){
        const bool complete=area.x0<=image->area.x0&&area.y0<=image->area.y0&&area.x1>=image->area.x1&&area.y1>=image->area.y1;
        if(complete){
            if(jpeg_image(job,out,*image,start,size_t(w)*h*4,std::max(0.,span_x)*std::max(0.,span_y),uint32_t(std::ceil(tw)),uint32_t(std::ceil(th))))return;
        }
        if(color_image(job,out,*image,start,local,tw,th,x0,y0,x1,y1))return;
    }
    const fz_matrix scale={float(tw),0,0,float(th),0,0};
    std::unique_ptr<fz_pixmap,PixDrop> pix(mupdf::ll_fz_new_pixmap_with_bbox(mupdf::ll_fz_device_rgb(),fz_irect{x0,y0,x1,y1},nullptr,1));
    mupdf::ll_fz_clear_pixmap(pix.get());
    std::unique_ptr<fz_device,DevDrop> dev(mupdf::ll_fz_new_draw_device(mupdf::ll_fz_concat(inverse,scale),pix.get()));
    replay_paint_state(job,start,dev.get());
    for(uint32_t i=start;i<=end;++i)dispatch(*job.read_records()[i],dev.get());
    mupdf::ll_fz_close_device(dev.get());
    if(pix->n!=4)throw std::runtime_error("native image layout");
    const fz_matrix crop={float(w/tw),0,0,float(h/th),float(x0/tw),float(y0/th)};
    Result p;matrix(p,mupdf::ll_fz_concat(crop,m));put(p,uint32_t(w));put(p,uint32_t(h));put(p,uint32_t(w*4));
    uint32_t preparation=image->kind==10?0x2000u:0u;
    if(end>start)preparation|=0xc00; // Image alpha fusion and mask coverage.
    put(p,uint32_t(image->image->interpolate)|(image->kind==9&&image->image->bpc>1?2u:0u)|preparation);
    pixmap_event(out,9,p,*pix);
}
GlyphOutline type3_outline(Job& job,fz_font* font,int gid);
struct ShadeMesh {const Record* record;Job* job;Result vertices;bool failed=false;};
static void mesh_prepare(fz_context*,void* opaque,fz_vertex* vertex,const float* colors) noexcept {
    auto& state=*static_cast<ShadeMesh*>(opaque);
    try {const auto& r=*state.record;const auto& shade=*r.shade;const float* source=colors;
        if(shade.function_stride&&shade.function){float t=colors[0];
            if(shade.type>=4&&shade.type<=7){const float span=shade.u.m.c1[0]-shade.u.m.c0[0];if(span!=0)t=(t-shade.u.m.c0[0])/span;}
            vertex->c[4]=std::clamp(t,0.f,1.f);const int i=std::clamp(int(t*255+.5f),0,255);source=shade.function+i*shade.function_stride;}
        float rgb[3]={};mupdf::ll_fz_convert_color(shade.colorspace,source,mupdf::ll_fz_device_rgb(),rgb,nullptr,r.params);
        for(int i=0;i<3;++i)vertex->c[i]=std::clamp(rgb[i],0.f,1.f);vertex->c[3]=r.alpha;
    }catch(...){state.failed=true;}
}
static void mesh_triangle(fz_context*,void* opaque,fz_vertex* a,fz_vertex* b,fz_vertex* c) noexcept {
    auto& state=*static_cast<ShadeMesh*>(opaque);if(state.failed)return;
    try {if(state.vertices.count>=65536||std::chrono::steady_clock::now()>=state.job->deadline)throw std::runtime_error("mesh budget");
        for(const auto* v:{a,b,c}){put(state.vertices,v->p.x);put(state.vertices,v->p.y);for(int i=0;i<4;++i)put(state.vertices,v->c[i]);}
        ++state.vertices.count;
    }catch(...){state.failed=true;}
}
fz_vertex mesh_midpoint(ShadeMesh& state,const fz_vertex& a,const fz_vertex& b) {
    fz_vertex v{};v.p={.5f*(a.p.x+b.p.x),.5f*(a.p.y+b.p.y)};v.c[4]=.5f*(a.c[4]+b.c[4]);
    const auto& r=*state.record;const int index=std::clamp(int(v.c[4]*255+.5f),0,255);
    mupdf::ll_fz_convert_color(r.shade->colorspace,r.shade->function+index*r.shade->function_stride,
        mupdf::ll_fz_device_rgb(),v.c,nullptr,r.params);
    for(int i=0;i<3;++i)v.c[i]=std::clamp(v.c[i],0.f,1.f);v.c[3]=r.alpha;return v;
}
void mesh_subdivide(ShadeMesh& state,fz_vertex& a,fz_vertex& b,fz_vertex& c,int depth) {
    if(state.failed)return;
    auto ab=mesh_midpoint(state,a,b),bc=mesh_midpoint(state,b,c),ca=mesh_midpoint(state,c,a);
    const auto nonlinear=[](const fz_vertex& x,const fz_vertex& y,const fz_vertex& mid){
        for(int i=0;i<3;++i)if(std::abs(mid.c[i]-.5f*(x.c[i]+y.c[i]))>2.f/255)return true;return false;};
    const float range=std::max({a.c[4],b.c[4],c.c[4]})-std::min({a.c[4],b.c[4],c.c[4]});
    if(depth<7&&((depth<2&&range>1.f/64)||nonlinear(a,b,ab)||nonlinear(b,c,bc)||nonlinear(c,a,ca))){
        mesh_subdivide(state,a,ab,ca,depth+1);mesh_subdivide(state,ab,b,bc,depth+1);
        mesh_subdivide(state,ca,bc,c,depth+1);mesh_subdivide(state,ab,bc,ca,depth+1);
    }else mesh_triangle(nullptr,&state,&a,&b,&c);
}
static void mesh_adaptive_triangle(fz_context*,void* opaque,fz_vertex* a,fz_vertex* b,fz_vertex* c) noexcept {
    auto& state=*static_cast<ShadeMesh*>(opaque);if(state.failed)return;
    try{if(state.record->shade->function_stride)mesh_subdivide(state,*a,*b,*c,0);
        else mesh_triangle(nullptr,opaque,a,b,c);}catch(...){state.failed=true;}
}
// Outline addresses are stable in the captured/job maps. Only indices leave this batch.
using GlyphTable=std::unordered_map<const GlyphOutline*,uint64_t>;
void materialize(Job& job,Result& out,const Record& r,fz_rect area,double scale,GlyphTable* table=nullptr) {
    if(r.kind==21){
        Result body;const auto inverse=mupdf::ll_fz_invert_matrix(r.tile_basis);
        const auto fallback=[&](){
            const auto found=std::find_if(job.read_records().begin(),job.read_records().end(),[&](const auto& record){return record.get()==&r;});
            if(found==job.read_records().end())throw std::runtime_error("missing pattern record");
            const auto index=uint32_t(found-job.read_records().begin());raster(job,out,index,index,1,area,scale);
        };
        // Templates are restricted to independent vector primitives. Keep
        // their original records for exact CPU escape, emit local coordinates.
        // Pattern templates contain only independent paths and shades. A
        // local view keeps their materialization state off the shared job.
        Job pattern;
        pattern.captured_source=r.tile.get();
        pattern.deadline=job.deadline;
        for(const auto& source:pattern.read_records()){
            Record placed;placed.kind=source->kind;placed.flags=source->flags;
            placed.path=mupdf::ll_fz_keep_path(source->path);placed.shade=mupdf::ll_fz_keep_shade(source->shade);
            placed.stroke=mupdf::ll_fz_keep_stroke_state(source->stroke);placed.cs=mupdf::ll_fz_keep_colorspace(source->cs);
            placed.defaults=mupdf::ll_fz_keep_default_colorspaces(source->defaults);
            placed.matrix=mupdf::ll_fz_concat(source->matrix,inverse);placed.scissor=mupdf::ll_fz_transform_rect(source->scissor,inverse);
            placed.area=mupdf::ll_fz_transform_rect(source->area,inverse);placed.alpha=source->alpha;placed.params=source->params;
            placed.set=source->set;placed.clear=source->clear;std::copy(source->color,source->color+FZ_MAX_COLORS,placed.color);
            try{materialize(pattern,body,placed,r.view,scale);}
            catch(const std::runtime_error& e){
                if(!std::strcmp(e.what(),"native mesh budget exceeded")||!std::strcmp(e.what(),"native scene budget exceeded")){fallback();return;}
                throw;
            }
            if(body.bytes.size()>16*1024*1024){fallback();return;}
        }
        Result p;matrix(p,r.matrix);rect(p,r.scissor);rect(p,r.view);put(p,double(std::abs(r.xstep)));put(p,double(std::abs(r.ystep)));
        put(p,uint64_t(body.bytes.size()));if(!body.bytes.empty())blob(p,body.bytes.data(),body.bytes.size());event(out,25,p);return;
    }
    if(r.kind==8&&!gradient(r.shade)) {
        // Function shadings may arrive as an unnecessarily dense sampling grid.
        // Resample its native values, retaining a bounded vector mesh.
        fz_shade sampled=*r.shade;std::vector<float> values;
        if(sampled.type==FZ_FUNCTION_BASED&&(sampled.u.f.xdivs>64||sampled.u.f.ydivs>64)) {
            const auto source=sampled.u.f;const int nx=std::min(source.xdivs,64),ny=std::min(source.ydivs,64);
            const int channels=mupdf::ll_fz_colorspace_n(sampled.colorspace);values.reserve(size_t(nx+1)*(ny+1)*channels);
            for(int y=0;y<=ny;++y)for(int x=0;x<=nx;++x){
                const double sx=double(x)*source.xdivs/nx,sy=double(y)*source.ydivs/ny;
                const int x0=int(sx),y0=int(sy),x1=std::min(x0+1,source.xdivs),y1=std::min(y0+1,source.ydivs);
                const float fx=float(sx-x0),fy=float(sy-y0);
                for(int c=0;c<channels;++c){const auto at=[&](int px,int py){return source.fn_vals[(size_t(py)*(source.xdivs+1)+px)*channels+c];};
                    values.push_back((1-fy)*((1-fx)*at(x0,y0)+fx*at(x1,y0))+fy*((1-fx)*at(x0,y1)+fx*at(x1,y1)));}}
            sampled.u.f.xdivs=nx;sampled.u.f.ydivs=ny;sampled.u.f.fn_vals=values.data();
        }
        ShadeMesh mesh{&r,&job,{},false};mupdf::ll_fz_process_shade(&sampled,mupdf::ll_fz_concat(sampled.matrix,r.matrix),area,mesh_prepare,mesh_adaptive_triangle,&mesh);
        if(mesh.failed){if(std::chrono::steady_clock::now()>=job.deadline)throw std::runtime_error("GPU scene time budget exceeded");
            throw std::runtime_error("native mesh budget exceeded");}
        if(!mesh.vertices.bytes.empty()){Result p;put(p,uint64_t(mesh.vertices.bytes.size()));blob(p,mesh.vertices.bytes.data(),mesh.vertices.bytes.size());event(out,21,p);}return;
    }
    if(r.kind==13){float rgb[3]={};if(r.cs)mupdf::ll_fz_convert_color(r.cs,r.color,mupdf::ll_fz_device_rgb(),rgb,nullptr,r.params);
        uint32_t bg=0;if(r.flags){bg=0xff000000;for(int i=0;i<3;++i)bg|=uint32_t(std::clamp(int(rgb[i]*255+.5f),0,255))<<(16-8*i);}
        mask_begin_event(out,area,r.flags!=0,bg);return;}
    if(r.kind==14){mask_end_event(out,r.function);return;}
    if(r.kind==11){mask_begin_event(out,area);Job mask;mask.mask_coverage=true;
        auto paint=std::make_unique<Record>();paint->kind=10;paint->image=mupdf::ll_fz_keep_image(r.image);paint->matrix=r.matrix;
        paint->cs=mupdf::ll_fz_keep_colorspace(mupdf::ll_fz_device_rgb());paint->color[0]=paint->color[1]=paint->color[2]=1;paint->params=r.params;
        mask.records.push_back(std::move(paint));raster_image(mask,out,0,0,area,scale);mask_end_event(out);return;}
    if(r.kind==8&&gradient(r.shade)) {
        const auto& s=*r.shade;Result p;put(p,uint32_t(s.type));matrix(p,mupdf::ll_fz_concat(s.matrix,r.matrix));rect(p,area);
        for(const auto& circle:s.u.l_or_r.coords)for(float x:circle)put(p,double(x));
        put(p,uint32_t(s.u.l_or_r.extend[0]));put(p,uint32_t(s.u.l_or_r.extend[1]));
        for(int i=0;i<256;++i) {
            float rgb[3]={};if(r.ink_index)palette_token(rgb,r.ink_index+i);else mupdf::ll_fz_convert_color(s.colorspace,s.function+i*s.function_stride,mupdf::ll_fz_device_rgb(),rgb,nullptr,r.params);
            for(float x:rgb)put(p,double(x));put(p,double(r.alpha));
        }
        event(out,8,p);return;
    }
    if(r.kind<=3){path_event(out,r,path_bytes(r.path),r.matrix);return;}
    if(r.kind>=4&&r.kind<=7) {
        if(r.raster_text)throw std::runtime_error("font has no vector outline");
        // Clip outlines are merged in page space; fills retain reusable glyph space.
        struct Glyph {const GlyphOutline* outline;fz_matrix m;};std::vector<Glyph> glyphs;
        for(auto* s=r.text->head;s;s=s->next)for(int i=0;i<s->len;++i) {
            auto item=s->items[i];if(item.gid==-1)continue;
            int gid=item.gid<0?mupdf::ll_fz_encode_character(s->font,item.ucs):item.gid;
            // Type3 stroke/clip text has different coverage semantics. Keep its
            // existing capture path, including when a filled glyph is cached.
            if(s->font->t3procs&&r.kind!=4)throw std::runtime_error("font has no vector outline");
            const auto key=std::make_pair(s->font,gid);
            const GlyphOutline* cached=nullptr;
            if(job.captured_source){
                const auto found=job.captured_source->glyphs.find(key);
                if(found!=job.captured_source->glyphs.end())cached=&found->second;
            }
            auto local=job.glyphs.find(key);
            if(!cached&&local==job.glyphs.end()) {
                std::unique_ptr<fz_path,void(*)(const fz_path*)> p(mupdf::ll_fz_outline_glyph(s->font,gid,identity),mupdf::ll_fz_drop_path);
                GlyphOutline outline;
                if(p)outline.path=path_bytes(p.get());
                else outline=type3_outline(job,s->font,gid);
                job.glyph_bytes+=outline.path.bytes.size();
                if(job.glyph_bytes>256*1024*1024)throw std::runtime_error("native glyph budget exceeded");
                local=job.glyphs.emplace(key,std::move(outline)).first;
            }
            auto m=s->trm;m.e=item.x;m.f=item.y;glyphs.push_back({cached?cached:&local->second,r.kind==4?mupdf::ll_fz_concat(m,r.matrix):m});
        }
        if(r.kind==4)for(const auto& glyph:glyphs) {
            // A borrowed temporary record must not drop the original resources.
            Record paint;paint.ink_index=r.ink_index;paint.kind=0;paint.flags=uint32_t(glyph.outline->even_odd);
            paint.alpha=r.alpha;paint.params=r.params;paint.cs=mupdf::ll_fz_keep_colorspace(r.cs);
            std::copy(r.color,r.color+FZ_MAX_COLORS,paint.color);
            uint64_t reference=UINT64_MAX;
            if(table&&!glyph.outline->path.bytes.empty()){
                auto [it,first]=table->try_emplace(glyph.outline,table->size());
                if(!first)reference=it->second;
            }
            path_event(out,paint,glyph.outline->path,glyph.m,true,reference);
        } else {
            Result merged;
            for(const auto& glyph:glyphs) {
                const auto& b=glyph.outline->path.bytes;size_t at=0;
                while(at<b.size()) {auto tag=b[at++];merged.bytes.push_back(tag);const int n=tag==3?6:tag==4?0:2;
                    for(int j=0;j<n;j+=2){double x,y;std::memcpy(&x,b.data()+at,8);std::memcpy(&y,b.data()+at+8,8);at+=16;
                        const auto& m=glyph.m;put(merged,double(x*m.a+y*m.c+m.e));put(merged,double(x*m.b+y*m.d+m.f));}
                }
            }
            Record paint;paint.ink_index=r.ink_index;paint.kind=r.kind==5?1u:r.kind==7?3u:2u;
            paint.stroke=mupdf::ll_fz_keep_stroke_state(r.stroke);paint.cs=mupdf::ll_fz_keep_colorspace(r.cs);
            paint.alpha=r.alpha;paint.params=r.params;std::copy(r.color,r.color+FZ_MAX_COLORS,paint.color);
            path_event(out,paint,merged,r.matrix);
        }
        return;
    }
    Result p;
    if(r.kind==15){put(p,double(r.alpha));put(p,uint32_t(r.blend)|((r.cs&&mupdf::ll_fz_colorspace_n(r.cs)==4)?256u:0u));put(p,uint32_t(r.isolated));put(p,uint32_t(r.knockout));}
    if(r.kind==12||r.kind==15||r.kind==16)event(out,r.kind,p);
    else if(r.kind!=19&&r.kind!=20)throw std::runtime_error("unplanned native primitive");
}
template<class T> T read(const unsigned char*& p,const unsigned char* end) {
    if(size_t(end-p)<sizeof(T))throw std::runtime_error("truncated native request");T v;std::memcpy(&v,p,sizeof(T));p+=sizeof(T);return v;
}
} // namespace

static fz_device* leaflet_scene_device(leaflet_scene::Job& job) {
    using namespace leaflet_scene;
    auto* dev=reinterpret_cast<Device*>(mupdf::ll_fz_new_device_of_size(int(sizeof(Device))));dev->job=&job;
    dev->super.fill_path=fill_path;dev->super.stroke_path=stroke_path;dev->super.clip_path=clip_path;dev->super.clip_stroke_path=clip_stroke_path;
    dev->super.fill_text=fill_text;dev->super.stroke_text=stroke_text;dev->super.clip_text=clip_text;dev->super.clip_stroke_text=clip_stroke_text;
    dev->super.fill_shade=fill_shade;dev->super.fill_image=fill_image;dev->super.fill_image_mask=fill_image_mask;dev->super.clip_image_mask=clip_image_mask;
    dev->super.pop_clip=pop_clip;dev->super.begin_mask=begin_mask;dev->super.end_mask=end_mask;dev->super.begin_group=begin_group;dev->super.end_group=end_group;
    dev->super.begin_tile=begin_tile;dev->super.end_tile=end_tile;dev->super.render_flags=render_flags;dev->super.set_default_colorspaces=set_defaults;
    return &dev->super;
}

namespace leaflet_scene {
std::unique_ptr<Record> placed_record(const Record& source,fz_matrix transform) {
    auto r=std::make_unique<Record>();r->kind=source.kind;r->flags=source.flags;
    r->path=mupdf::ll_fz_keep_path(source.path);r->text=mupdf::ll_fz_keep_text(source.text);
    r->stroke=mupdf::ll_fz_keep_stroke_state(source.stroke);r->image=mupdf::ll_fz_keep_image(source.image);
    r->shade=mupdf::ll_fz_keep_shade(source.shade);r->cs=mupdf::ll_fz_keep_colorspace(source.cs);
    r->defaults=mupdf::ll_fz_keep_default_colorspaces(source.defaults);r->function=mupdf::ll_fz_keep_function(source.function);
    r->matrix=mupdf::ll_fz_concat(source.matrix,transform);r->area=mupdf::ll_fz_transform_rect(source.area,transform);
    r->scissor=(source.kind==17||source.kind==21)?source.scissor:mupdf::ll_fz_transform_rect(source.scissor,transform);r->view=source.view;
    r->tile=source.tile;r->tile_basis=source.tile_basis;r->params=source.params;std::copy(source.color,source.color+FZ_MAX_COLORS,r->color);
    r->alpha=source.alpha;r->xstep=source.xstep;r->ystep=source.ystep;r->isolated=source.isolated;
    r->knockout=source.knockout;r->blend=source.blend;r->id=source.id;r->doc_id=source.doc_id;r->set=source.set;r->clear=source.clear;r->raster_text=source.raster_text;
    return r;
}
void normalize_records(Job& job,int depth=0) {
    if(depth>8)throw std::runtime_error("nested glyph/pattern budget exceeded");
    std::vector<std::unique_ptr<Record>> expanded;expanded.reserve(job.records.size());
    const auto expansion_limit=std::max<size_t>(100000,job.records.size());
    const auto append=[&](std::unique_ptr<Record> record){
        if(std::chrono::steady_clock::now()>=job.deadline)throw std::runtime_error("GPU scene time budget exceeded");
        if(expanded.size()>=expansion_limit)throw std::runtime_error("native expansion budget exceeded");
        expanded.push_back(std::move(record));};
    for(size_t index=0;index<job.records.size();++index) {
        auto& record=*job.records[index];
        if(record.kind==4) {
            bool type3=false;for(auto* s=record.text->head;s;s=s->next)if(s->font->t3procs)type3=true;
            if(type3) {
                bool complex=false;
                for(auto* s=record.text->head;s&&!complex;s=s->next)if(s->font->t3procs)for(int i=0;i<s->len;++i){
                    const int gid=s->items[i].gid;if(gid==-1)continue;const auto key=std::make_pair(s->font,gid);
                    if(job.glyphs.find(key)!=job.glyphs.end())continue;
                    try{auto outline=type3_outline(job,s->font,gid);job.glyph_bytes+=outline.path.bytes.size();
                        if(job.glyph_bytes>256*1024*1024)throw std::runtime_error("native glyph budget exceeded");
                        job.glyphs.emplace(key,std::move(outline));}
                    catch(const std::runtime_error& e){if(std::strcmp(e.what(),"font has no vector outline"))throw;complex=true;break;}}
                // Keep the compact outline/instancing path for ordinary Type3
                // fonts; expand programs only when they need more operations.
                if(!complex){append(std::move(job.records[index]));continue;}
                for(auto* s=record.text->head;s;s=s->next)for(int i=0;i<s->len;++i) {
                    const auto& item=s->items[i];if(item.gid==-1)continue;
                    auto local=s->trm;local.e=item.x;local.f=item.y;
                    const auto position=mupdf::ll_fz_concat(local,record.matrix);
                    const auto append_text=[&](bool raster){
                        auto glyph=std::make_unique<Record>();glyph->kind=4;glyph->text=mupdf::ll_fz_new_text();
                        mupdf::ll_fz_show_glyph(glyph->text,s->font,local,item.gid,item.ucs,s->wmode,0,FZ_BIDI_NEUTRAL,FZ_LANG_UNSET);
                        glyph->matrix=record.matrix;color(*glyph,record.cs,record.color,record.alpha,record.params);
                        glyph->raster_text=raster;glyph->area=mupdf::ll_fz_bound_text(glyph->text,nullptr,glyph->matrix);append(std::move(glyph));};
                    if(s->font->t3procs&&item.gid>=0&&item.gid<256) {
                        mupdf::ll_fz_prepare_t3_glyph(s->font,item.gid);
                        Job glyph;glyph.deadline=job.deadline;glyph.record_limit=4096;
                        std::unique_ptr<fz_device,DevDrop> device(leaflet_scene_device(glyph));
                        mupdf::ll_fz_run_t3_glyph(s->font,item.gid,identity,device.get());mupdf::ll_fz_close_device(device.get());
                        if(glyph.failed){
                            if(std::chrono::steady_clock::now()>=job.deadline)throw std::runtime_error("GPU scene time budget exceeded");
                            append_text(true);continue;}
                        try{normalize_records(glyph,depth+1);}
                        catch(const std::runtime_error& e){
                            if(std::strcmp(e.what(),"nested glyph/pattern budget exceeded")&&
                               std::strcmp(e.what(),"native expansion budget exceeded"))throw;
                            append_text(true);continue;}
                        const bool uncolored=(s->font->t3flags[item.gid]&FZ_DEVFLAG_COLOR)==0;
                        if(record.alpha<1.f&&!glyph.records.empty()) {auto group=std::make_unique<Record>();group->kind=15;group->alpha=record.alpha;
                            group->area=mupdf::ll_fz_bound_text(record.text,nullptr,record.matrix);append(std::move(group));}
                        for(const auto& child:glyph.records) {
                            auto placed=placed_record(*child,position);
                            if(uncolored&&(placed->kind==0||placed->kind==1||placed->kind==4||placed->kind==5||placed->kind==10)) {
                                mupdf::ll_fz_drop_colorspace(placed->cs);placed->cs=mupdf::ll_fz_keep_colorspace(record.cs);
                                std::copy(record.color,record.color+FZ_MAX_COLORS,placed->color);placed->params=record.params;}
                            append(std::move(placed));
                        }
                        if(record.alpha<1.f&&!glyph.records.empty()){auto group=std::make_unique<Record>();group->kind=16;append(std::move(group));}
                    } else append_text(false);
                }
                continue;
            }
        }
        if(record.kind==17) {
            size_t end=index+1;int nesting=1;
            for(;end<job.records.size();++end){if(job.records[end]->kind==17)++nesting;else if(job.records[end]->kind==18&&--nesting==0)break;}
            if(end==job.records.size())throw std::runtime_error("unclosed native tile");
            if(depth>=8){
                // Keep the complete tile program for the bounded raster planner
                // instead of rejecting the whole page on deep vector expansion.
                for(size_t child=index;child<=end;++child)append(std::move(job.records[child]));
                index=end;continue;
            }
            const double xs=std::abs(record.xstep),ys=std::abs(record.ystep);
            if(xs>1e-6&&ys>1e-6) {
                const auto& a=record.scissor;const auto& v=record.view;
                const auto ix0=std::floor((a.x0-v.x1)/xs)+1,ix1=std::ceil((a.x1-v.x0)/xs);
                const auto iy0=std::floor((a.y0-v.y1)/ys)+1,iy1=std::ceil((a.y1-v.y0)/ys);
                const double cells=std::max(0.,ix1-ix0)*std::max(0.,iy1-iy0);
                const bool independent=end-index<=4097&&std::all_of(job.records.begin()+index+1,job.records.begin()+end,
                    [](const auto& r){return r->kind<=3||r->kind==8||r->kind==12||r->kind==19||r->kind==20;});
                const bool ink=std::any_of(job.records.begin()+index+1,job.records.begin()+end,[](const auto& r){return r->kind==0||r->kind==1||r->kind==8;});
                if(cells>=2&&independent&&ink&&v.x1>v.x0&&v.y1>v.y0&&xs>=v.x1-v.x0&&ys>=v.y1-v.y0&&
                    std::abs(record.matrix.a*record.matrix.d-record.matrix.b*record.matrix.c)>1e-12){
                    auto tile=std::make_shared<Job>();tile->deadline=job.deadline;tile->page=v;
                    for(size_t child=index+1;child<end;++child)tile->records.push_back(placed_record(*job.records[child],identity));
                    auto pattern=placed_record(record,identity);pattern->kind=21;pattern->tile_basis=record.matrix;pattern->tile=std::move(tile);
                    append(std::move(pattern));index=end;continue;
                }
                if(cells<=4096&&cells*double(end-index+2)+double(expanded.size())<100000) {
                    const auto clip=[&](fz_rect bounds,fz_matrix matrix){auto r=std::make_unique<Record>();r->kind=2;r->matrix=matrix;r->area=mupdf::ll_fz_transform_rect(bounds,matrix);
                        r->path=mupdf::ll_fz_new_path();mupdf::ll_fz_rectto(r->path,bounds.x0,bounds.y0,bounds.x1,bounds.y1);append(std::move(r));};
                    const auto pop=[&](){auto r=std::make_unique<Record>();r->kind=12;append(std::move(r));};
                    clip(a,record.matrix);
                    for(double y=iy0;y<iy1;++y)for(double x=ix0;x<ix1;++x) {
                        const float dx=float(x*xs),dy=float(y*ys);const fz_matrix shift={1,0,0,1,dx*record.matrix.a+dy*record.matrix.c,dx*record.matrix.b+dy*record.matrix.d};
                        Job tile;tile.deadline=job.deadline;
                        for(size_t child=index+1;child<end;++child)tile.records.push_back(placed_record(*job.records[child],shift));
                        normalize_records(tile,depth+1);clip(v,mupdf::ll_fz_concat(record.matrix,shift));
                        for(auto& child:tile.records)append(std::move(child));pop();
                    }
                    pop();index=end;continue;
                }
            }
        }
        append(std::move(job.records[index]));
    }
    job.records=std::move(expanded);
}
GlyphOutline type3_outline(Job& job,fz_font* font,int gid) {
    if(!font->t3procs||gid<0||gid>=256)throw std::runtime_error("font has no vector outline");
    mupdf::ll_fz_prepare_t3_glyph(font,gid);
    const auto flags=font->t3flags[gid];
    // A masked glyph inherits the enclosing text color. Colored glyphs and
    // graphics-state-dependent programs must retain MuPDF's raster handling.
    if(!(flags&FZ_DEVFLAG_MASK)||(flags&(FZ_DEVFLAG_COLOR|FZ_DEVFLAG_UNCACHEABLE)))
        throw std::runtime_error("font has no vector outline");
    Job captured;captured.deadline=job.deadline;captured.record_limit=32;
    std::unique_ptr<fz_device,DevDrop> device(leaflet_scene_device(captured));
    mupdf::ll_fz_run_t3_glyph(font,gid,identity,device.get());
    mupdf::ll_fz_close_device(device.get());
    if(captured.failed) {
        if(error=="GPU scene time budget exceeded")throw std::runtime_error(error);
        throw std::runtime_error("font has no vector outline");
    }
    const Record* fill=nullptr;
    for(const auto& record:captured.records) {
        if(record->kind==19||record->kind==20)continue;
        // One complete fill preserves its holes and winding rule. Do not merge
        // independently painted paths: overlaps and opacity could change.
        if(record->kind!=0||record->alpha!=1.f||fill)
            throw std::runtime_error("font has no vector outline");
        fill=record.get();
    }
    GlyphOutline result;
    if(fill) {
        // Walk packed display-list paths directly; never mutate/clone their
        // internal storage. Apply the Type3 font matrix to our owned bytes.
        result.path=path_bytes(fill->path);result.even_odd=fill->flags!=0;
        auto& bytes=result.path.bytes;size_t at=0;
        while(at<bytes.size()) {
            const auto tag=bytes[at++];const int n=tag==3?6:tag==4?0:2;
            for(int j=0;j<n;j+=2) {
                double x,y;std::memcpy(&x,bytes.data()+at,8);std::memcpy(&y,bytes.data()+at+8,8);
                const auto& m=fill->matrix;const double tx=x*m.a+y*m.c+m.e,ty=x*m.b+y*m.d+m.f;
                std::memcpy(bytes.data()+at,&tx,8);std::memcpy(bytes.data()+at+8,&ty,8);at+=16;
            }
        }
    }
    return result;
}
} // namespace leaflet_scene

extern "C" __declspec(dllexport) int leaflet_scene_probe(fz_page* page,uint64_t* score,uint64_t* operations) noexcept {
    using namespace leaflet_scene;
    try {if(!page||!score||!operations)return 0;Job job;job.count_only=true;
        std::unique_ptr<fz_device,DevDrop> dev(leaflet_scene_device(job));
        mupdf::ll_fz_run_page(page,dev.get(),identity,&job.cookie);mupdf::ll_fz_close_device(dev.get());
        *score=job.score;*operations=job.operations;return 1;
    }catch(...){return 0;}
}

extern "C" __declspec(dllexport) void leaflet_scene_drop(leaflet_scene::Job* job) noexcept {delete job;}
extern "C" __declspec(dllexport) uint32_t leaflet_scene_abi() noexcept{return 5;}
namespace leaflet_scene {
static void prepare_ink_page(Job& job,fz_page* page){
    char flag[2]{};size_t n=0;
    if(getenv_s(&n,flag,2,"LEAFLET_CMYK_PAGE") || n!=2 || flag[0]!='1')return;
    if(!getenv_s(&n,flag,2,"LEAFLET_DX12_TILES") && n==2 && flag[0]=='0')return;
    auto* pdf=mupdf::ll_pdf_page_from_fz_page(page);
    if(!pdf)return;
    auto* group=mupdf::ll_pdf_dict_gets(pdf->obj,"Group");
    const auto* name=group?mupdf::ll_pdf_to_name(mupdf::ll_pdf_dict_gets(group,"CS")):nullptr;
    char force[2]{};
    const bool forced = !getenv_s(&n,force,2,"LEAFLET_FORCE_CMYK") && n==2 && force[0]=='1';
    if(!forced && (!name || std::strcmp(name,"DeviceCMYK")))return;
    auto* cmyk=mupdf::ll_fz_device_cmyk();
    auto* rgb=mupdf::ll_fz_device_rgb();
    Result data;
    blob(data,reinterpret_cast<const unsigned char*>("LFINKP01"),8);
    // C is the fastest axis, followed by M,Y,K. RGB uses R,G,B.
    for(int channels:{4,3}){
        const int width=289,height=channels==4?289:17;
        std::unique_ptr<fz_pixmap,PixDrop> grid(mupdf::ll_fz_new_pixmap(channels==4?cmyk:rgb,width,height,nullptr,0));
        if(!grid || grid->n!=channels)return;
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            auto* dst=grid->samples+y*grid->stride+x*channels;
            int value=y*width+x;
            for(int k=0;k<channels;++k,value/=17)dst[k]=static_cast<unsigned char>(((value%17)*255+8)/16);
        }
        std::unique_ptr<fz_pixmap,PixDrop> output(mupdf::ll_fz_convert_pixmap(grid.get(),channels==4?rgb:cmyk,nullptr,nullptr,default_params,0));
        if(!output || output->n!=7-channels)return;
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            const auto* src=output->samples+y*output->stride+x*output->n;
            if(channels==4)put(data,uint32_t(0xff000000u|(src[0]<<16)|(src[1]<<8)|src[2]));
            else blob(data,src,4);
        }
    }
    uint32_t id=1;
    for(auto& ptr:job.records){
        auto& r=*ptr;
        const bool shades=r.kind==8 && gradient(r.shade);
        if(!shades && r.kind!=0 && r.kind!=1 && r.kind!=4 && r.kind!=5)continue;
        auto* cs=shades?r.shade->colorspace:r.cs;
        if(!cs)continue;
        r.ink_index=id;
        for(int j=0;j<(shades?256:1);++j){
            const float* src=shades?r.shade->function+j*r.shade->function_stride:r.color;
            float mapped[FZ_MAX_COLORS]={};
            if(cs!=cmyk){mupdf::ll_fz_convert_color(cs,src,cmyk,mapped,nullptr,r.params);src=mapped;}
            for(int k=0;k<4;++k)put(data,static_cast<uint8_t>(std::clamp(src[k],0.f,1.f)*255+.5f));
            ++id;
            if(data.bytes.size()>4*1024*1024)throw std::runtime_error("CMYK page palette limit");
        }
    }
    job.ink_page=std::move(data);
}
}
extern "C" __declspec(dllexport) leaflet_scene::Job* leaflet_scene_collect(fz_page* page,double timeout,const unsigned char** data,size_t* size) noexcept {
    using namespace leaflet_scene;
    try {
        if(!page||!data||!size)return nullptr;
        auto job=std::make_unique<Job>();job->page=mupdf::ll_fz_bound_page(page);
        if(!std::isfinite(timeout))return nullptr;
        if(timeout>=0)job->deadline=std::chrono::steady_clock::now()+std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(std::min(timeout,3600.)));
        std::unique_ptr<fz_device,DevDrop> device(leaflet_scene_device(*job));
        // Direct page execution: retained resources survive until this job is dropped.
        mupdf::ll_fz_run_page(page,device.get(),identity,&job->cookie);mupdf::ll_fz_close_device(device.get());
        if(job->failed)return nullptr;
        normalize_records(*job);
        prepare_ink_page(*job,page);
        index_paint_states(*job);
        for(const auto& r:job->records){put(job->metadata,r->kind);
            const uint32_t flags=r->raster_text?0x80000000u:r->image?(uint32_t(std::min(r->image->w,65535))|(uint32_t(std::min(r->image->h,65535))<<16)):
                r->shade?(gradient(r->shade)?uint32_t(r->shade->type):4u):r->flags;
            put(job->metadata,flags);rect(job->metadata,r->area);put(job->metadata,double(r->alpha));}
        *data=job->metadata.bytes.data();*size=job->metadata.bytes.size();return job.release();
    }catch(const std::exception& e){error=e.what();return nullptr;}catch(...){error="native collection failure";return nullptr;}
}
extern "C" __declspec(dllexport) Result* leaflet_scene_materialize(leaflet_scene::Job* job,const unsigned char* requests,size_t length,const unsigned char** data,size_t* size) noexcept {
    using namespace leaflet_scene;
    try {
        if(!job||!requests||!data||!size||length%56||length>budget)return nullptr;
        auto out=std::make_unique<Result>();const auto* p=requests;const auto* end=p+length;
        GlyphTable glyph_table;
        size_t flag_size=0;char flag[2]={};
        const bool compact=!(getenv_s(&flag_size,flag,2,"LEAFLET_GLYPH_REFS")==0 && flag_size==2 && flag[0]=='0');
        const auto& palette=(job->captured_source?job->captured_source:job)->ink_page;
        if(!palette.bytes.empty()){event(*out,28,palette);}
        while(p<end) {
            if(std::chrono::steady_clock::now()>=job->deadline)throw std::runtime_error("GPU scene time budget exceeded");
            const auto mode=read<uint32_t>(p,end),start=read<uint32_t>(p,end),last=read<uint32_t>(p,end);(void)read<uint32_t>(p,end);
            const double x0=read<double>(p,end),y0=read<double>(p,end),x1=read<double>(p,end),y1=read<double>(p,end),scale=read<double>(p,end);
            if(start>last||last>=job->read_records().size()||mode>8||mode==4)throw std::runtime_error("invalid native request");
            if(mode==5||mode==6)raster_image(*job,*out,start,last,fz_rect{float(x0),float(y0),float(x1),float(y1)},scale);
            else if(mode)raster(*job,*out,start,last,mode,fz_rect{float(x0),float(y0),float(x1),float(y1)},scale);
            else {
                const auto& r=*job->read_records()[start];
                try {materialize(*job,*out,r,fz_rect{float(x0),float(y0),float(x1),float(y1)},scale,compact?&glyph_table:nullptr);}
                catch(const std::runtime_error& e) {
                    if(r.kind==8&&!std::strcmp(e.what(),"native mesh budget exceeded")) {
                        const double pixels=std::max(1.,(x1-x0)*(y1-y0));
                        raster(*job,*out,start,start,1,fz_rect{float(x0),float(y0),float(x1),float(y1)},std::min(scale,std::sqrt(4*1024*1024/pixels)*.98));continue;}
                    if((r.kind<4||r.kind>7)||std::strcmp(e.what(),"font has no vector outline"))throw;
                    raster(*job,*out,start,start,r.kind>=6?3u:1u,fz_rect{float(x0),float(y0),float(x1),float(y1)},scale);
                }
            }
        }
        *data=out->bytes.data();*size=out->bytes.size();return out.release();
    }catch(const std::exception& e){error=e.what();return nullptr;}catch(...){error="native materialization failure";return nullptr;}
}
extern "C" __declspec(dllexport) const char* leaflet_scene_error() noexcept{return leaflet_scene::error.c_str();}

// Standalone reader worker input. All SDK ownership remains on this thread.
extern "C" __declspec(dllexport) leaflet_scene::Job* leaflet_scene_open_with_password(
    const char* filename,const char* password,int page_index,double timeout,
    double* bounds,const unsigned char** data,size_t* size) noexcept {
    using namespace leaflet_scene;
    fz_document* doc=nullptr;fz_page* page=nullptr;
    try {
        const auto started=std::chrono::steady_clock::now();
        if(!filename||!bounds||page_index<0)return nullptr;
        mupdf::ll_fz_register_document_handlers();mupdf::ll_fz_set_aa_level(8);
        doc=mupdf::ll_fz_open_document(filename);
        if(mupdf::ll_fz_needs_password(doc)){
            const bool authed=
                (password&&password[0]!='\0'&&mupdf::ll_fz_authenticate_password(doc,password))||
                mupdf::ll_fz_authenticate_password(doc,"");
            if(!authed)throw std::runtime_error("password required for worker input");
        }
        page=mupdf::ll_fz_load_page(doc,page_index);
        const auto r=mupdf::ll_fz_bound_page(page);
        const double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
        auto* job=leaflet_scene_collect(page,timeout<0?timeout:std::max(0.,timeout-elapsed),data,size);
        if(!job){mupdf::ll_fz_drop_page(page);mupdf::ll_fz_drop_document(doc);return nullptr;}
        job->owned_page=page;job->owned_document=doc;
        bounds[0]=r.x0;bounds[1]=r.y0;bounds[2]=r.x1;bounds[3]=r.y1;
        return job;
    }catch(const std::exception& e){error=e.what();}catch(...){error="native PDF open failure";}
    mupdf::ll_fz_drop_page(page);mupdf::ll_fz_drop_document(doc);return nullptr;
}

extern "C" __declspec(dllexport) leaflet_scene::Job* leaflet_scene_open(const char* filename,int page_index,double timeout,
    double* bounds,const unsigned char** data,size_t* size) noexcept {
    return leaflet_scene_open_with_password(filename,nullptr,page_index,timeout,bounds,data,size);
}

// Each lane only allocates its mutable preparation state.
static std::unique_ptr<leaflet_scene::Job> clone_scene_lane(const leaflet_scene::Job& source) {
    auto lane=std::make_unique<leaflet_scene::Job>();
    lane->captured_source=&source;
    lane->deadline=source.deadline;
    lane->glyph_bytes=source.glyph_bytes;
    return lane;
}
extern "C" __declspec(dllexport) leaflet_scene::Job* leaflet_scene_clone_lane(const leaflet_scene::Job* source) noexcept {
    try {return source?clone_scene_lane(*source).release():nullptr;}
    catch(const std::exception& e){leaflet_scene::error=e.what();return nullptr;}
    catch(...){leaflet_scene::error="native lane clone failure";return nullptr;}
}

#if FZ_ENABLE_ICC
// The SDK publishes an ICC link after constructing it. Serialize the two
// preflight paths so they cannot both build the same cold link.
static std::mutex raster_color_initialization;
#endif

// Use synthetic samples so common default-profile links can be prepared
// while the foreground page is still being collected.
extern "C" __declspec(dllexport) void leaflet_scene_warm_default_raster_color() noexcept {
#if FZ_ENABLE_ICC
    using namespace leaflet_scene;
    try {
        std::lock_guard<std::mutex> lock(raster_color_initialization);
        auto* cmyk = mupdf::ll_fz_device_cmyk();
        auto* rgb = mupdf::ll_fz_device_rgb();
        if (!cmyk || !rgb) return;
        std::unique_ptr<fz_pixmap,PixDrop> sample(mupdf::ll_fz_new_pixmap(cmyk,1,1,nullptr,0));
        mupdf::ll_fz_clear_pixmap(sample.get());
        const float zero[4] = {0.f,0.f,0.f,0.f};
        float out_rgb[FZ_MAX_COLORS] = {};
        for (uint8_t ri : {uint8_t(FZ_RI_RELATIVE_COLORIMETRIC), uint8_t(FZ_RI_PERCEPTUAL)}) {
            for (uint8_t bp : {uint8_t(0), uint8_t(1)}) {
                const fz_color_params cp{ri,bp,0,0};
                mupdf::ll_fz_convert_color(cmyk,zero,rgb,out_rgb,nullptr,cp);
                std::unique_ptr<fz_pixmap,PixDrop> converted(mupdf::ll_fz_convert_pixmap(
                    sample.get(),rgb,nullptr,nullptr,cp,1));
            }
        }
    }catch(...){
        // The document's raster preflight can still prepare the actual link.
    }
#endif
}

// Prepare shared color transforms without changing any paint operation.
// The Rust coordinator delays parallel lane execution until this bounded preflight completes.
extern "C" __declspec(dllexport) void leaflet_scene_warm_raster_color(
    const leaflet_scene::Job* job,const unsigned char* requests,size_t length) noexcept {
#if FZ_ENABLE_ICC
    using namespace leaflet_scene;
    try {
        if(!job||!requests||length%56||length>budget)return;
        const auto& records=job->read_records();
        const auto& states=job->read_paint_states();
        struct WarmKey {
            const fz_colorspace* src;
            const fz_colorspace* dst;
            const fz_default_colorspaces* defaults;
            uint8_t ri;
            uint8_t bp;
        };
        std::vector<WarmKey> warmed;
        warmed.reserve(32);
        const auto warm_pair = [&](fz_colorspace* src, fz_colorspace* dst,
                                   fz_default_colorspaces* defaults, fz_color_params cp) {
            if (!src || !dst || src == dst || warmed.size() >= 32) return;
            if (src->type == FZ_COLORSPACE_NONE || src->type == FZ_COLORSPACE_INDEXED) return;
            for (const auto& k : warmed) {
                if (k.src == src && k.dst == dst && k.defaults == defaults &&
                    k.ri == cp.ri && k.bp == cp.bp) {
                    return;
                }
            }
            warmed.push_back({src, dst, defaults, cp.ri, cp.bp});
            if (std::chrono::steady_clock::now() >= job->deadline) return;
            std::lock_guard<std::mutex> lock(raster_color_initialization);
            if (std::chrono::steady_clock::now() >= job->deadline) return;
            const int n = mupdf::ll_fz_colorspace_n(src);
            fz_colorspace* effective_src = src;
            if (defaults && (src->flags & FZ_COLORSPACE_IS_DEVICE)) {
                if (src->type == FZ_COLORSPACE_CMYK) {
                    if (auto* def_cmyk = mupdf::ll_fz_default_cmyk(defaults)) effective_src = def_cmyk;
                } else if (src->type == FZ_COLORSPACE_RGB) {
                    if (auto* def_rgb = mupdf::ll_fz_default_rgb(defaults)) effective_src = def_rgb;
                }
            }
            if (n > 0 && n <= FZ_MAX_COLORS && mupdf::ll_fz_colorspace_n(effective_src) == n) {
                const float zero[FZ_MAX_COLORS] = {};
                float out_color[FZ_MAX_COLORS] = {};
                try {
                    mupdf::ll_fz_convert_color(effective_src, zero, dst, out_color, nullptr, cp);
                } catch (...) {}
            }
            if (src->type == FZ_COLORSPACE_GRAY || src->type == FZ_COLORSPACE_RGB ||
                src->type == FZ_COLORSPACE_CMYK || src->type == FZ_COLORSPACE_LAB) {
                try {
                    std::unique_ptr<fz_pixmap, PixDrop> sample(
                        mupdf::ll_fz_new_pixmap(src, 1, 1, nullptr, 0));
                    if (sample) {
                        mupdf::ll_fz_clear_pixmap(sample.get());
                        std::unique_ptr<fz_pixmap, PixDrop> converted(
                            mupdf::ll_fz_convert_pixmap(sample.get(), dst, nullptr, defaults, cp, 1));
                    }
                } catch (...) {}
            }
        };
        const auto defaults_before = [&](uint32_t index) -> fz_default_colorspaces* {
            const auto state = std::lower_bound(states.begin(), states.end(), index,
                [](const Job::PaintState& entry, uint32_t target_idx) { return entry.index < target_idx; });
            return (state != states.begin() && (state - 1)->defaults) ? (state - 1)->defaults->defaults : nullptr;
        };
        const auto warm_record_colors = [&](const Record& record, fz_colorspace* target,
                                            fz_default_colorspaces* defaults) {
            if (record.cs) {
                warm_pair(record.cs, target, defaults, record.params);
            }
            if (record.image && record.image->colorspace) {
                warm_pair(record.image->colorspace, target, defaults, record.params);
            }
            if (record.shade && record.shade->colorspace) {
                warm_pair(record.shade->colorspace, target, defaults, record.params);
            }
        };
        const auto* request=requests;
        const auto* finish=requests+length;
        auto* device_rgb = mupdf::ll_fz_device_rgb();
        while(request<finish && warmed.size() < 32){
            const auto* next=request+56;
            const auto mode=read<uint32_t>(request,next);
            const auto start=read<uint32_t>(request,next);
            const auto end=read<uint32_t>(request,next);
            request=next;
            if(start>end||end>=records.size())continue;
            auto* defaults=defaults_before(start);
            if (mode == 0) {
                warm_record_colors(*records[start], device_rgb, defaults);
                continue;
            }
            std::vector<fz_colorspace*> colorspaces{device_rgb};
            for(uint32_t i=start;i<=end && warmed.size() < 32;++i){
                if((i&63)==0&&std::chrono::steady_clock::now()>=job->deadline)return;
                const auto& record=*records[i];
                if(record.kind==20){defaults=record.defaults;continue;}
                if(record.kind==15){
                    auto* cs=record.cs?record.cs:colorspaces.back();
                    if(record.cs&&defaults&&cs->type==FZ_COLORSPACE_RGB&&(cs->flags&FZ_COLORSPACE_IS_DEVICE))
                        cs=mupdf::ll_fz_default_rgb(defaults);
                    colorspaces.push_back(cs);
                    continue;
                }
                if(record.kind==16){
                    if(colorspaces.size()==1)break;
                    colorspaces.pop_back();
                    continue;
                }
                // The soft-mask draw target has independent color state.
                if(record.kind==13||record.kind==17||record.kind==21)break;
                auto* target=colorspaces.back();
                if(!target||target->type!=FZ_COLORSPACE_RGB) target = device_rgb;
                warm_record_colors(record, target, defaults);
            }
        }
    }catch(...){
        // Rendering still performs the authoritative conversion on a cache miss.
    }
#else
    (void)job;(void)requests;(void)length;
#endif
}
