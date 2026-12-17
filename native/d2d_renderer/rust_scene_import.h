// Thin, checked LFSC v4 upload adapter. Scene policy and validation live in Rust.
#include <array>
#include <map>
#include <optional>
#include <stdexcept>
namespace leaflet_rust_upload {
struct Reader {
    const uint8_t* p;size_t left;
    const uint8_t* take(size_t size){if(size>left)throw std::runtime_error("truncated scene");auto* value=p;p+=size;left-=size;return value;}
    template<class T>T value(){T result;std::memcpy(&result,take(sizeof(T)),sizeof(T));return result;}
    bool boolean(){auto v=value<uint8_t>();if(v>1)throw std::runtime_error("invalid bool");return v!=0;}
    size_t count(size_t limit){auto v=value<uint64_t>();if(v>limit)throw std::runtime_error("scene count limit");return static_cast<size_t>(v);}
    float number(){const auto result=static_cast<float>(value<double>());if(!std::isfinite(result))throw std::runtime_error("non-finite GPU value");return result;}
};
using UnpackImage=uint32_t (*)(const uint8_t*,size_t,uint8_t*,size_t);
struct Resource {
    uint32_t kind=0,w=0,h=0,stride=0,target_w=0,target_h=0,channels=0,intent=0;
    std::optional<uint32_t> profile,mask;std::array<float,4> view{};std::array<float,2> step{};
    const uint8_t* bytes=nullptr;size_t size=0, pixel_bytes=0;
};
// Each early bitmap is produced on a separate context of the same D2D device.
struct StagedResources {
    struct Entry {uint32_t width,height,stride;size_t size;std::unique_ptr<Surface::Bitmap> bitmap;};
    Surface* target;
    Surface worker;
    std::map<uint32_t,Entry> bitmaps;
    struct StagedPath {size_t size;std::unique_ptr<Surface::Path> value;};
    std::map<std::pair<uint32_t,bool>,StagedPath> paths;
    Surface::Path* take_path(uint32_t id,bool even,size_t size) {
        const auto found=paths.find({id,even});
        if(found==paths.end()||found->second.size!=size)return nullptr;
        auto* path=found->second.value.release();paths.erase(found);path->owner=target;return path;
    }
    size_t remaining=32*1024*1024;
    explicit StagedResources(Surface* surface):target(surface){}
    using GroupKey=std::vector<uint8_t>;
    std::map<GroupKey,std::unique_ptr<Surface::Path>> groups;
    static GroupKey group_key(const std::vector<uint32_t>& ids,
        const std::vector<SpdfD2DTransform>& matrices, bool even){
        static_assert(sizeof(SpdfD2DTransform)==6*sizeof(float),"geometry transform layout");
        GroupKey result(sizeof(uint32_t)*ids.size()+sizeof(SpdfD2DTransform)*matrices.size()+1);
        result[0]=static_cast<uint8_t>(even);
        std::memcpy(result.data()+1,ids.data(),sizeof(uint32_t)*ids.size());
        std::memcpy(result.data()+1+sizeof(uint32_t)*ids.size(),matrices.data(),sizeof(SpdfD2DTransform)*matrices.size());
        return result;
    }
    Surface::Path* take_group(const GroupKey& key){
        const auto found=groups.find(key);
        if(found==groups.end())return nullptr;
        auto* path=found->second.release();groups.erase(found);path->owner=target;return path;
    }
    Surface::Bitmap* take(uint32_t index,const Resource& resource){
        auto found=bitmaps.find(index);
        if(found==bitmaps.end())return nullptr;
        const auto& entry=found->second;
        if(entry.width!=resource.w||entry.height!=resource.h||entry.stride!=resource.stride||entry.size!=resource.size)return nullptr;
        auto* bitmap=found->second.bitmap.release();bitmaps.erase(found);bitmap->owner=target;return bitmap;
    }
};
struct Program {
    void* surface;UnpackImage unpack;StagedResources* staged;std::vector<Resource> resources;
    std::vector<void*> paths,bitmaps,styles;
    std::map<uint32_t,ComPtr<ID2D1ColorContext>> profiles;
    std::map<uint32_t,std::shared_ptr<const std::vector<uint8_t>>> cmyk_tables;
    std::map<uint32_t,std::unique_ptr<Surface::Pattern>> patterns;
    std::map<std::pair<uint32_t,bool>,Surface::Path*> path_index;
    std::map<uint32_t,void*> image_index;
    std::vector<SpdfD2DSceneCommand> commands;
    std::vector<std::vector<SpdfD2DGradientStop>> stops;
    std::vector<std::vector<float>> tables;
    explicit Program(void* s,UnpackImage decode=nullptr,StagedResources* preloaded=nullptr):surface(s),unpack(decode),staged(preloaded){}
    ~Program(){for(auto p:paths)spdf_d2d_destroy_path(p);for(auto p:bitmaps)spdf_d2d_destroy_bitmap(p);for(auto p:styles)spdf_d2d_destroy_stroke_style(p);}
    static void check(int32_t hr){if(hr<0)throw std::runtime_error("native resource creation failed");}
    const Resource& get(uint32_t index,uint32_t kind){if(index>=resources.size()||resources[index].kind!=kind)throw std::runtime_error("invalid resource");return resources[index];}
    Surface::Path* path(uint32_t index,bool even,bool prepare_fill=false){
        auto* owner=static_cast<Surface*>(surface);
        const auto key=std::make_pair(index,even);
        auto found=path_index.find(key);
        if(found!=path_index.end()){
            if(prepare_fill&&!(owner->hardware_accelerated()&&dx12_backend_available())&&owner->d2d_context())owner->realize_path(found->second);
            return found->second;
        }
        const auto& resource=get(index,0);
        if(staged){if(auto* early=staged->take_path(index,even,resource.size)){
            paths.push_back(early);path_index[key]=early;return early;
        }}
        Reader reader{resource.bytes,resource.size};std::vector<SpdfD2DPathCommand> list;
        while(reader.left){if(list.size()>=1048576)throw std::runtime_error("path segment limit");SpdfD2DPathCommand command{};command.type=reader.value<uint8_t>();
            const size_t n=command.type==1||command.type==2?2:command.type==3?6:command.type==4?0:99;
            if(n==99)throw std::runtime_error("invalid path tag");for(size_t i=0;i<n;++i)command.points[i]=reader.number();list.push_back(command);
        }
        // Clips, gradients and group members use the original geometry. Only
        // a standalone solid fill consumes its tessellated representation (skipped on DX12-primary surfaces).
        Surface::Path* result=nullptr;
        const bool realize=prepare_fill&&!(owner->hardware_accelerated()&&dx12_backend_available())&&owner->d2d_context();
        const bool lazy=owner->dx12_lazy_d2d();
        check(owner->create_path(list.data(),static_cast<uint32_t>(list.size()),even,&result,realize,lazy));
        paths.push_back(result);path_index[key]=result;return result;
    }
    void set_pixel_size(Resource& resource,uint64_t size) const {
        if(size==0||size>128*1024*1024||resource.size==0||
            resource.size>size||(resource.size!=size&&!unpack))
            throw std::runtime_error("invalid pixel payload");
        resource.pixel_bytes=static_cast<size_t>(size);
    }
    const uint8_t* pixels(const Resource& resource,std::vector<uint8_t>& scratch) const {
        if(resource.size==resource.pixel_bytes)return resource.bytes;
        scratch.resize(resource.pixel_bytes);
        if(!unpack(resource.bytes,resource.size,scratch.data(),scratch.size()))
            throw std::runtime_error("invalid compressed pixels");
        return scratch.data();
    }
    void* bitmap(uint32_t index){auto found=image_index.find(index);if(found!=image_index.end())return found->second;
        if(index>=resources.size())throw std::runtime_error("invalid image index");
        const auto& resource=resources[index];void* result=nullptr;
        std::vector<uint8_t> scratch;
        auto* owner=static_cast<Surface*>(surface);
        if(resource.kind==1){
            if(staged)result=staged->take(index,resource);
            if(!result){
                const auto* raw=pixels(resource,scratch);
                if(owner->dx12_lazy_d2d()){
                    check(owner->create_bitmap(raw,resource.w,resource.h,resource.stride,reinterpret_cast<Surface::Bitmap**>(&result),true));
                }else{
                    check(spdf_d2d_create_bitmap(surface,raw,resource.w,resource.h,resource.stride,&result));
                }
            }
        }
        else if(resource.kind==3)check(static_cast<Surface*>(surface)->create_jpeg(resource.bytes,resource.size,resource.w,resource.h,resource.target_w,resource.target_h,reinterpret_cast<Surface::Bitmap**>(&result)));
        else if(resource.kind==5)check(static_cast<Surface*>(surface)->create_mask_image(pixels(resource,scratch),resource.w,resource.h,reinterpret_cast<Surface::Bitmap**>(&result)));
        else if(resource.kind==6 && dx12_only()){
            if(resource.channels!=4 || !resource.profile || resource.mask ||
               resource.pixel_bytes!=uint64_t(resource.w)*resource.h*4)
                throw std::runtime_error("invalid DX12 CMYK image");
            const auto id=*resource.profile;
            const auto& p=get(id,4);
            if(p.size!=8+17*17*17*17*4 || std::memcmp(p.bytes,"LF4DLUT1",8))
                throw std::runtime_error("invalid CMYK table");
            auto& table=cmyk_tables[id];
            if(!table)table=std::make_shared<const std::vector<uint8_t>>(p.bytes+8,p.bytes+p.size);
            auto cpu=std::make_shared<Surface::CpuBitmap>();
            cpu->width=resource.w;cpu->height=resource.h;cpu->cmyk_lut=table;
            const auto* raw=pixels(resource,scratch);
            cpu->bgra.assign(raw,raw+resource.pixel_bytes);
            auto bitmap=std::make_unique<Surface::Bitmap>();
            bitmap->owner=owner;
            bitmap->cpu_bitmap=std::move(cpu);
            result=bitmap.release();
        }
        else if(resource.kind==6){
            if(FAILED(owner->ensure_d2d_offscreen()))throw std::runtime_error("d2d unavailable for color image");
            ID2D1ColorContext* profile=nullptr;
            if(resource.profile){const auto id=*resource.profile;const auto& p=get(id,4);
                auto& context=profiles[id];if(!context)check(static_cast<Surface*>(surface)->create_profile(p.bytes,static_cast<UINT>(p.size),&context));profile=context.Get();}
            const Resource* mask=resource.mask?&get(*resource.mask,5):nullptr;
            std::vector<uint8_t> mask_scratch;
            const auto* color_pixels=pixels(resource,scratch);
            const auto* mask_pixels=mask?pixels(*mask,mask_scratch):nullptr;
            check(static_cast<Surface*>(surface)->create_color_image(color_pixels,resource.w,resource.h,resource.channels,profile,
                mask_pixels,mask?mask->w:0,mask?mask->h:0,resource.intent,reinterpret_cast<Surface::Bitmap**>(&result)));
        }
        else throw std::runtime_error("invalid image resource");
        bitmaps.push_back(result);image_index[index]=result;return result;
    }
    void* pattern(uint32_t index){
        auto found=patterns.find(index);if(found!=patterns.end())return found->second.get();
        const auto& r=get(index,7);Reader reader{r.bytes,r.size};
        if(std::memcmp(reader.take(8),"LFSC\x04\0\0\0",8))throw std::runtime_error("invalid pattern packet");
        Program nested(surface);nested.load(reader,1,1,false);
        // Pattern templates never contain image resources or nested patterns.
        for(const auto& resource:nested.resources)if(resource.kind!=0&&resource.kind!=2)throw std::runtime_error("unsafe pattern resource");
        void* raw=nullptr;check(spdf_d2d_create_scene(surface,nested.commands.data(),static_cast<uint32_t>(nested.commands.size()),&raw));
        std::unique_ptr<Scene> scene(static_cast<Scene*>(raw));std::unique_ptr<Surface::Pattern> created;
        const auto view=D2D1::RectF(r.view[0],r.view[1],r.view[2],r.view[3]);
        const auto cell=D2D1::RectF(r.view[0],r.view[1],r.view[0]+r.step[0],r.view[1]+r.step[1]);
        check(static_cast<Surface*>(surface)->record_pattern(scene.get(),view,cell,created));
        auto* result=created.get();patterns[index]=std::move(created);return result;
    }
    void* style(Reader& reader){if(!reader.boolean())return nullptr;
        const auto start=reader.value<uint32_t>(),dash=reader.value<uint32_t>(),end=reader.value<uint32_t>(),join=reader.value<uint32_t>();
        const auto miter=reader.number(),phase=reader.number();const auto count=reader.count(4096);std::vector<float> dashes(count);for(auto& value:dashes)value=reader.number();
        void* result=nullptr;check(spdf_d2d_create_stroke_style(surface,start,dash,end,join,miter,phase,dashes.data(),static_cast<uint32_t>(count),&result));
        styles.push_back(result);return result;
    }
    void gradient(Reader& reader,SpdfD2DSceneCommand& command){
        const auto count=reader.count(65536);stops.emplace_back(count);for(auto& stop:stops.back()){stop.position=reader.number();stop.argb=reader.value<uint32_t>();}
        command.data=stops.back().data();command.data_count=static_cast<uint32_t>(count);
    }
    void load(Reader& reader,float width,float height,bool clear_page=true){
        const auto count=reader.count(1048576);resources.reserve(count);size_t total=0,images=0;
        for(size_t i=0;i<count;++i){Resource resource;resource.kind=reader.value<uint32_t>();if(resource.kind>7)throw std::runtime_error("invalid resource type");
            if(!clear_page&&resource.kind!=0&&resource.kind!=2)throw std::runtime_error("unsafe pattern resource");
            resource.size=reader.count(256*1024*1024);resource.bytes=reader.take(resource.size);
            total+=resource.size;if(total>256*1024*1024)throw std::runtime_error("resource budget");
            if(resource.kind==1){resource.w=reader.value<uint32_t>();resource.h=reader.value<uint32_t>();resource.stride=reader.value<uint32_t>();
                if(resource.w==0||resource.h==0||uint64_t(resource.w)*4>resource.stride)throw std::runtime_error("invalid image");
                set_pixel_size(resource,uint64_t(resource.h)*resource.stride);
                images+=resource.pixel_bytes;if(images>128*1024*1024)throw std::runtime_error("image budget");}
            if(resource.kind==3){resource.w=reader.value<uint32_t>();resource.h=reader.value<uint32_t>();
                resource.target_w=reader.value<uint32_t>();resource.target_h=reader.value<uint32_t>();
                if(!resource.w||!resource.h||resource.w>8192||resource.h>8192||uint64_t(resource.w)*resource.h>16*1024*1024||
                    !resource.target_w||!resource.target_h||resource.target_w>resource.w||resource.target_h>resource.h||
                    resource.size<4||resource.size>32*1024*1024||resource.bytes[0]!=255||resource.bytes[1]!=216)throw std::runtime_error("invalid JPEG");
                images+=size_t(resource.target_w)*resource.target_h*4;if(images>128*1024*1024)throw std::runtime_error("image budget");}
            if(resource.kind==4&&(resource.size<128||resource.size>4*1024*1024))throw std::runtime_error("invalid profile size");
            if(resource.kind==5){resource.w=reader.value<uint32_t>();resource.h=reader.value<uint32_t>();
                if(!resource.w||!resource.h||resource.w>8192||resource.h>8192||uint64_t(resource.w)*resource.h>8*1024*1024)throw std::runtime_error("invalid image mask");
                set_pixel_size(resource,uint64_t(resource.w)*resource.h);
                images+=resource.pixel_bytes*4;}
            if(resource.kind==6){resource.w=reader.value<uint32_t>();resource.h=reader.value<uint32_t>();resource.channels=reader.value<uint32_t>();
                if(reader.boolean())resource.profile=reader.value<uint32_t>();if(reader.boolean())resource.mask=reader.value<uint32_t>();resource.intent=reader.value<uint32_t>();
                if(!resource.w||!resource.h||resource.w>8192||resource.h>8192||uint64_t(resource.w)*resource.h>8*1024*1024||
                    (resource.channels!=3&&resource.channels!=4)||
                    (resource.channels==4&&!resource.profile)||resource.intent>3)throw std::runtime_error("invalid color image");
                set_pixel_size(resource,uint64_t(resource.w)*resource.h*4);
                images+=resource.pixel_bytes;}
            if(resource.kind==7){for(auto& v:resource.view)v=reader.number();for(auto& v:resource.step)v=reader.number();
                if(resource.size<8||resource.size>32*1024*1024||resource.view[2]<=resource.view[0]||resource.view[3]<=resource.view[1]||
                    resource.step[0]<resource.view[2]-resource.view[0]||resource.step[1]<resource.view[3]-resource.view[1])throw std::runtime_error("invalid pattern");}
            if(images>128*1024*1024)throw std::runtime_error("image budget");
            resources.push_back(resource);
        }
        if(clear_page){SpdfD2DSceneCommand clear{};
            for(const auto& resource:resources)if(resource.kind==4 && resource.size>=8 && !std::memcmp(resource.bytes,"LFINKP01",8)){
                if(!dx12_only() || clear.data || resource.size<8+(83521+4913)*4 || (resource.size&3))throw std::runtime_error("bad page palette");
                clear.data=resource.bytes+8;
                clear.data_count=static_cast<uint32_t>(resource.size-8);
            }
            clear.type=1;clear.values[2]=width;clear.values[3]=height;clear.uint_values[0]=0xffffffff;commands.push_back(clear);}
        const auto length=reader.count(1048576);commands.reserve(length*2+1);
        for(size_t i=0;i<length;++i){
            SpdfD2DSceneCommand command{};const auto operation=reader.value<uint32_t>();std::optional<uint32_t> stroke_color;uint32_t clip_id=0;bool clip_even=false;std::vector<void*> extra_groups;
            switch(operation){
            case 0:{const auto id=reader.value<uint32_t>();const bool fill=reader.boolean();if(fill)command.uint_values[0]=reader.value<uint32_t>();
                if(reader.boolean())stroke_color=reader.value<uint32_t>();command.values[0]=reader.number();command.stroke_style=style(reader);
                const bool even=reader.boolean();reader.boolean();reader.boolean();reader.boolean();command.resource=path(id,even,fill);command.type=fill?15u:0u;break;}
            case 1:{clip_id=reader.value<uint32_t>();clip_even=reader.boolean();command.type=8;break;}
            case 2:{const auto id=reader.value<uint32_t>();const auto thickness=reader.number();auto* stroke_style=style(reader);void* expanded=nullptr;
                check(spdf_d2d_create_stroked_path(surface,path(id,false),thickness,stroke_style,&expanded));paths.push_back(expanded);command.resource=expanded;command.type=8;break;}
            case 3:{command.resource=bitmap(reader.value<uint32_t>());command.type=14;command.values[2]=1;command.values[3]=1;command.values[4]=reader.number();command.uint_values[0]=reader.boolean()?1u:0u;break;}
            case 4:case 5:{const auto id=reader.value<uint32_t>();command.type=operation==4?17u:18u;const size_t n=operation==4?4:6;
                for(size_t j=0;j<n;++j)command.values[j]=reader.number();gradient(reader,command);const bool even=reader.boolean();command.resource=path(id,even);break;}
            case 6:{command.type=6;command.values[0]=reader.number();command.uint_values[0]=reader.value<uint32_t>();const bool isolated=reader.boolean(),knockout=reader.boolean();command.uint_values[1]=(knockout?1u:0u)|(isolated?0u:2u);break;}
            case 7:command.type=7;break;
            case 8:command.type=12;for(size_t j=0;j<4;++j)command.values[j]=reader.number();command.uint_values[0]=reader.boolean()?1u:0u;command.uint_values[1]=reader.value<uint32_t>();break;
            case 9:{command.type=13;const auto n=reader.count(65536);tables.emplace_back(n);for(auto& value:tables.back())value=reader.number();command.data=tables.back().data();command.data_count=static_cast<uint32_t>(n);break;}
            case 10:command.type=9;break;
            case 11:{const auto n=reader.count(1048576);std::vector<void*> sources(n);std::vector<SpdfD2DTransform> matrices(n);
                std::vector<uint32_t> indices(n);for(size_t j=0;j<n;++j){indices[j]=reader.value<uint32_t>();std::array<float,6> values{};for(auto& v:values)v=reader.number();std::memcpy(&matrices[j],values.data(),sizeof(matrices[j]));}
                command.uint_values[0]=reader.value<uint32_t>();const bool even=reader.boolean();
                void* group=nullptr;
                if(staged&&n>=8&&n<=8192){
                    for(const auto id:indices)get(id,0);
                    group=staged->take_group(StagedResources::group_key(indices,matrices,even));
                }
                if(!group){
                    auto* owner=static_cast<Surface*>(surface);
                    size_t total_segments=0;
                    for(size_t j=0;j<n;++j){
                        auto* sp=path(indices[j],even);
                        sources[j]=sp;
                        if(sp && sp->tile_path)total_segments+=sp->tile_path->size();
                    }
                    if(dx12_only() && (command.uint_values[0]>>24)==255 && total_segments>524288){
                        size_t start=0;
                        while(start<n){
                            size_t chunk_segs=0;
                            size_t end=start;
                            while(end<n){
                                auto* sp=static_cast<Surface::Path*>(sources[end]);
                                const size_t segs=sp && sp->tile_path ? sp->tile_path->size() : 0;
                                if(end>start && chunk_segs+segs>262144)break;
                                chunk_segs+=segs;
                                ++end;
                            }
                            void* chunk_group=nullptr;
                            check(owner->create_geometry_group(
                                reinterpret_cast<Surface::Path* const*>(sources.data()+start),
                                matrices.data()+start,static_cast<uint32_t>(end-start),even,
                                reinterpret_cast<Surface::Path**>(&chunk_group),owner->dx12_lazy_d2d()));
                            if(!group){group=chunk_group;}
                            else{paths.push_back(chunk_group);extra_groups.push_back(chunk_group);}
                            start=end;
                        }
                    }else{
                        check(owner->create_geometry_group(
                            reinterpret_cast<Surface::Path* const*>(sources.data()),
                            matrices.data(),static_cast<uint32_t>(n),even,
                            reinterpret_cast<Surface::Path**>(&group),owner->dx12_lazy_d2d()));
                    }
                }
                paths.push_back(group);command.resource=group;command.type=15;break;}
            case 12:{command.resource=bitmap(reader.value<uint32_t>());command.type=22;command.values[2]=1;command.values[3]=1;
                command.uint_values[0]=reader.boolean()?1u:0u;break;}
            case 13:{const auto& mesh=get(reader.value<uint32_t>(),2);if(mesh.size%72||mesh.size>65536*72)throw std::runtime_error("mesh size");
                command.type=21;command.data=mesh.bytes;command.data_count=static_cast<uint32_t>(mesh.size/4);
                Reader vertices{mesh.bytes,mesh.size};bool first=true;
                while(vertices.left){const auto x=vertices.value<float>(),y=vertices.value<float>();vertices.take(16);
                    if(!std::isfinite(x)||!std::isfinite(y))throw std::runtime_error("mesh bounds");
                    if(first){command.values[0]=command.values[2]=x;command.values[1]=command.values[3]=y;first=false;}
                    else{command.values[0]=(std::min)(command.values[0],x);command.values[1]=(std::min)(command.values[1],y);
                         command.values[2]=(std::max)(command.values[2],x);command.values[3]=(std::max)(command.values[3],y);}}
                break;}
            case 14:command.type=23;break;
            case 15:command.type=24;break;
            case 16:command.resource=pattern(reader.value<uint32_t>());command.type=25;for(size_t j=0;j<4;++j)command.values[j]=reader.number();break;
            default:throw std::runtime_error("invalid operation");
            }
            std::array<float,6> matrix{};for(auto& value:matrix)value=reader.number();command.flags=1;
            static_assert(sizeof(command.transform)==sizeof(matrix),"transform ABI");std::memcpy(&command.transform,matrix.data(),sizeof(matrix));
            if(reader.boolean())reader.take(4*sizeof(double));if(reader.boolean())reader.value<uint32_t>();if(reader.boolean())reader.value<uint32_t>();reader.value<uint32_t>();
            const auto opcode=reader.value<uint32_t>();
            const bool axis=reader.boolean();std::array<float,4> rect{};if(axis)for(auto& value:rect)value=reader.number();
            if(operation==1||operation==2){if(opcode!=2&&opcode!=8&&!(operation==1&&opcode==19&&axis))throw std::runtime_error("invalid clip opcode");command.type=opcode;
                if(operation==1){if(opcode==19){for(size_t j=0;j<4;++j)command.values[j]=rect[j];}else{command.resource=path(clip_id,clip_even);}}}
            if(operation==6||operation==7||operation==10){
                const bool valid=operation==6?(opcode==4||opcode==6):operation==7?(opcode==5||opcode==7):(opcode==3||opcode==9||opcode==20);
                if(!valid)throw std::runtime_error("invalid scope opcode");command.type=opcode;
            }
            if(command.type){
                commands.push_back(command);
                for(void* extra:extra_groups){command.resource=extra;commands.push_back(command);}
            }
            if(stroke_color){command.type=16;command.uint_values[0]=*stroke_color;commands.push_back(command);}
        }
        if(reader.value<uint64_t>()!=total||reader.value<uint64_t>()!=images)throw std::runtime_error("invalid resource totals");
        if(reader.left)throw std::runtime_error("trailing scene bytes");
    }
};
}

static int32_t import_rust_scene(
    void* surface,const void* bytes,size_t size,float width,float height,void** output,
    leaflet_rust_upload::UnpackImage unpack,leaflet_rust_upload::StagedResources* staged) noexcept {
    if(!surface||!bytes||!output||size<8||size>512*1024*1024||!std::isfinite(width)||!std::isfinite(height)||width<=0||height<=0)return static_cast<int32_t>(E_INVALIDARG);
    *output=nullptr;
    if(staged&&staged->target!=surface)return E_INVALIDARG;
    try {
        leaflet_rust_upload::Reader reader{static_cast<const uint8_t*>(bytes),size};
        if(std::memcmp(reader.take(8),"LFSC\x04\0\0\0",8)!=0)return static_cast<int32_t>(E_INVALIDARG);
        leaflet_rust_upload::Program program(surface,unpack,staged);program.load(reader,width,height);
        return spdf_d2d_create_scene(surface,program.commands.data(),static_cast<uint32_t>(program.commands.size()),output);
    } catch(const std::exception& e){
        if(GetEnvironmentVariableW(L"LEAFLET_DX12_TRACE",nullptr,0))
            std::fprintf(stderr,"import_rust_scene failed: %s\n",e.what());
        return static_cast<int32_t>(E_INVALIDARG);
    } catch(...){return static_cast<int32_t>(E_INVALIDARG);}
}

extern "C" __declspec(dllexport) int32_t spdf_d2d_import_packed_rust_scene(
    void* surface,const void* bytes,size_t size,float width,float height,void** output,
    leaflet_rust_upload::UnpackImage unpack) noexcept {
    return import_rust_scene(surface,bytes,size,width,height,output,unpack,nullptr);
}

extern "C" __declspec(dllexport) int32_t spdf_d2d_import_rust_scene(
    void* surface,const void* bytes,size_t size,float width,float height,void** output) noexcept {
    return spdf_d2d_import_packed_rust_scene(surface,bytes,size,width,height,output,nullptr);
}

extern "C" __declspec(dllexport) int32_t spdf_d2d_begin_staged_upload(void* target,void** output) noexcept {
    if(!target||!output)return E_INVALIDARG;
    *output=nullptr;
    try{
        auto stage=std::make_unique<leaflet_rust_upload::StagedResources>(static_cast<Surface*>(target));
        const auto result=stage->worker.initialize_worker(*stage->target,1,1);
        if(FAILED(result))return result;
        *output=stage.release();return S_OK;
    }catch(...){return E_OUTOFMEMORY;}
}
extern "C" __declspec(dllexport) int32_t spdf_d2d_stage_bitmap(
    void* handle,uint32_t id,uint32_t width,uint32_t height,uint32_t stride,
    const uint8_t* bytes,size_t size,leaflet_rust_upload::UnpackImage unpack) noexcept {
    if(!handle||!bytes||!width||!height||uint64_t(width)*4>stride||size==0)return E_INVALIDARG;
    try{
        auto& stage=*static_cast<leaflet_rust_upload::StagedResources*>(handle);
        const auto expected=uint64_t(height)*stride;
        if(expected>stage.remaining||size>expected||stage.bitmaps.count(id))return E_INVALIDARG;
        std::vector<uint8_t> raw;
        if(size!=expected){
            if(!unpack)return E_INVALIDARG;
            raw.resize(size_t(expected));if(!unpack(bytes,size,raw.data(),raw.size()))return E_INVALIDARG;
            bytes=raw.data();
        }
        void* object=nullptr;
        auto result=stage.worker.create_bitmap(bytes,width,height,stride,
            reinterpret_cast<Surface::Bitmap**>(&object),stage.worker.dx12_lazy_d2d());
        if(FAILED(result))return result;
        auto bitmap=std::unique_ptr<Surface::Bitmap>(static_cast<Surface::Bitmap*>(object));
        stage.bitmaps.emplace(id,leaflet_rust_upload::StagedResources::Entry{width,height,stride,size,std::move(bitmap)});
        stage.remaining-=size_t(expected);return S_OK;
    }catch(...){return E_OUTOFMEMORY;}
}
extern "C" __declspec(dllexport) int32_t spdf_d2d_stage_path(
    void* handle,uint32_t id,uint32_t even,const uint8_t* bytes,size_t size) noexcept {
    if(!handle||!bytes||!size||even>1)return E_INVALIDARG;
    try{
        auto& stage=*static_cast<leaflet_rust_upload::StagedResources*>(handle);
        if(size>stage.remaining/4||stage.paths.size()>=4096||stage.paths.count({id,even!=0}))return E_INVALIDARG;
        leaflet_rust_upload::Program reader(&stage.worker);
        leaflet_rust_upload::Resource resource{};
        resource.bytes=bytes;resource.size=size;
        reader.resources.push_back(resource);
        auto* path=reader.path(0,even!=0,true);
        reader.paths.clear();
        stage.paths.emplace(std::make_pair(id,even!=0),leaflet_rust_upload::StagedResources::StagedPath{size,std::unique_ptr<Surface::Path>(path)});
        stage.remaining-=size*4;return S_OK;
    }catch(...){return E_INVALIDARG;}
}
extern "C" __declspec(dllexport) int32_t spdf_d2d_stage_group(
    void* handle,uint32_t even,const uint8_t* bytes,size_t size) noexcept {
    if(!handle||!bytes||even>1||size%52||size/52<8||size/52>8192)return E_INVALIDARG;
    try{
        auto& stage=*static_cast<leaflet_rust_upload::StagedResources*>(handle);
        const auto count=size/52;
        if(count>stage.remaining/256||stage.groups.size()>=128)return S_FALSE;
        std::vector<void*> sources(count);
        std::vector<uint32_t> ids(count);
        std::vector<SpdfD2DTransform> matrices(count);
        leaflet_rust_upload::Reader reader{bytes,size};
        for(size_t i=0;i<count;++i){
            const auto id=reader.value<uint32_t>();ids[i]=id;
            const auto found=stage.paths.find({id,even!=0});
            if(found==stage.paths.end())return S_FALSE;
            sources[i]=found->second.value.get();
            std::array<float,6> matrix{};
            for(auto& value:matrix)value=reader.number();
            std::memcpy(&matrices[i],matrix.data(),sizeof(matrices[i]));
        }
        auto key=stage.group_key(ids,matrices,even!=0);
        if(stage.groups.count(key))return S_FALSE;
        void* raw=nullptr;
        const auto result=stage.worker.create_geometry_group(
            reinterpret_cast<Surface::Path* const*>(sources.data()),matrices.data(),
            static_cast<uint32_t>(count),even!=0,
            reinterpret_cast<Surface::Path**>(&raw),stage.worker.dx12_lazy_d2d());
        if(FAILED(result))return result;
        stage.groups.emplace(std::move(key),std::unique_ptr<Surface::Path>(static_cast<Surface::Path*>(raw)));
        stage.remaining-=count*256;return S_OK;
    }catch(...){return E_INVALIDARG;}
}
extern "C" __declspec(dllexport) int32_t spdf_d2d_import_staged_rust_scene(
    void* surface,const void* bytes,size_t size,float width,float height,void** output,
    leaflet_rust_upload::UnpackImage unpack,void* handle) noexcept {
    if(!handle)return E_INVALIDARG;
    return import_rust_scene(surface,bytes,size,width,height,output,unpack,
        static_cast<leaflet_rust_upload::StagedResources*>(handle));
}
extern "C" __declspec(dllexport) void spdf_d2d_end_staged_upload(void* handle) noexcept {
    delete static_cast<leaflet_rust_upload::StagedResources*>(handle);
}
