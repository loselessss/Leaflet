#define SPDF_D2D_EXPORTS
#include "spdf_d2d.h"

#include <algorithm>
#include <stdexcept>
#include <array>
#include <cmath>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <iterator>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include <d2d1_1.h>
#include <d2d1_2.h>
#include <d2d1_3.h>
#include <d2d1effects.h>
#include <d2d1effects_2.h>
#include <d3d11_1.h>
#include <chrono>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <wincodec.h>

using Microsoft::WRL::ComPtr;

#include "mask_lerp_effect.h"
#include "power_mode.h"
#include "d3d12_shared.h"
#include "d3d12_compositor.h"

namespace {

constexpr D2D1_BLEND_MODE pdf_blend_modes[] = {
    D2D1_BLEND_MODE_MULTIPLY, // mode zero is handled above
    D2D1_BLEND_MODE_MULTIPLY, D2D1_BLEND_MODE_SCREEN,
    D2D1_BLEND_MODE_OVERLAY, D2D1_BLEND_MODE_DARKEN,
    D2D1_BLEND_MODE_LIGHTEN, D2D1_BLEND_MODE_COLOR_DODGE,
    D2D1_BLEND_MODE_COLOR_BURN, D2D1_BLEND_MODE_HARD_LIGHT,
    D2D1_BLEND_MODE_SOFT_LIGHT, D2D1_BLEND_MODE_DIFFERENCE,
    D2D1_BLEND_MODE_EXCLUSION, D2D1_BLEND_MODE_HUE,
    D2D1_BLEND_MODE_SATURATION, D2D1_BLEND_MODE_COLOR,
    D2D1_BLEND_MODE_LUMINOSITY};

constexpr UINT SCRATCH_STORAGE_MAX_ARRAY_SLICES = 128;
constexpr std::size_t SCRATCH_STORAGE_MAX_SLOTS = 256;
// Targets are writable inputs; plain slices are copy destinations sampled at close.
struct ScratchStorageNeed {
    UINT32 width = 0, height = 0;
    UINT targets = 0, plain = 0, uses = 0;
};
struct Scene;
struct SharpJob;
struct SharpQueue;

std::atomic_uint32_t blocked_d2d_accesses{0};
std::atomic_uint32_t blocked_dx12_accesses{0};

bool dx12_only() noexcept {
    static const bool strict = [] {
        wchar_t flag[2]{};
        return GetEnvironmentVariableW(L"LEAFLET_DX12_TILES", flag, 2) != 1 || flag[0] != L'0';
    }();
    return strict;
}

struct StrokeParams {
    float width = 0, miter = 10, phase = 0;
    unsigned caps_join = 0;
    std::shared_ptr<const std::vector<float>> pattern;
};

enum class TileBackendPolicy { d2d, automatic, draw_calls, prefer_dx12 };

TileBackendPolicy tile_backend_policy() noexcept {
    static const auto policy = [] {
        wchar_t value[12]{};
        const auto length = GetEnvironmentVariableW(L"LEAFLET_DX12_TILES", value, std::size(value));
        if (length == 1 && value[0] == L'0') return TileBackendPolicy::d2d;
        if (length == 6 && std::wcscmp(value, L"prefer") == 0) return TileBackendPolicy::prefer_dx12;
        if (length == 4 && std::wcscmp(value, L"auto") == 0) return TileBackendPolicy::automatic;
        return TileBackendPolicy::draw_calls;
    }();
    return policy;
}
bool dx12_backend_available() noexcept;
bool attach_dx12_shared_device(const leaflet_d3d12::SharedD3D12Handles& handles) noexcept;
void sync_dx12_vram_bytes(leaflet_d3d12::SharedD3D12Context& ctx) noexcept;

// Display-only quality policy. Normal vectors still use the display's density.
constexpr float GROUP_RASTER_DENSITY = 0.75f;
constexpr float GROUP_RASTER_SCALE_LIMIT = 2.0f;

HRESULT create_d3d_device(
    D3D_DRIVER_TYPE driver_type,
    ComPtr<ID3D11Device>& device,
    D3D_FEATURE_LEVEL& selected_level) noexcept {
    constexpr D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    ComPtr<ID3D11DeviceContext> immediate_context;
    auto result = D3D11CreateDevice(
        nullptr,
        driver_type,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels,
        static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION,
        &device,
        &selected_level,
        &immediate_context);
    if (result == E_INVALIDARG) {
        // Windows 7 without the 11.1 runtime rejects 11_1 in the list.
        result = D3D11CreateDevice(
            nullptr,
            driver_type,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels + 1,
            static_cast<UINT>(std::size(levels) - 1),
            D3D11_SDK_VERSION,
            &device,
            &selected_level,
            &immediate_context);
    }
    return result;
}

void reset_info(SpdfD2DInfo* info) noexcept {
    if (info == nullptr) {
        return;
    }
    const auto caller_size = info->struct_size;
    std::memset(info, 0, std::min<std::size_t>(caller_size, sizeof(SpdfD2DInfo)));
    info->struct_size = sizeof(SpdfD2DInfo);
    info->abi_version = SPDF_D2D_ABI_VERSION;
}

void set_adapter_name(ID3D11Device* device, SpdfD2DInfo* info) noexcept {
    if (device == nullptr || info == nullptr) {
        return;
    }
    ComPtr<IDXGIDevice> dxgi_device;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device)))) {
        return;
    }
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi_device->GetAdapter(&adapter))) {
        return;
    }
    DXGI_ADAPTER_DESC description{};
    if (FAILED(adapter->GetDesc(&description))) {
        return;
    }
    wcsncpy_s(
        info->adapter_name,
        SPDF_D2D_ADAPTER_NAME_LENGTH,
        description.Description,
        _TRUNCATE);
}

void document_night_color(const unsigned char* input, unsigned char* mapped) noexcept {
    const auto low=(std::min)({input[0],input[1],input[2]});
    const auto high=(std::max)({input[0],input[1],input[2]});
    static const auto gray=[] {
        std::array<unsigned char,256> values{};
        for(std::size_t index=0;index<values.size();++index)
            values[index]=static_cast<unsigned char>(std::lround(
                (.12+.76*std::pow(1.-static_cast<double>(index)/255.,.8))*255.));
        return values;
    }();
    if(high==low){mapped[0]=mapped[1]=mapped[2]=gray[low];return;}
    const auto luminance=(.2126*input[2]+.7152*input[1]+.0722*input[0])/255.;
    const auto target=.12+.76*std::pow((std::max)(0.,1.-luminance),.8);
    const auto white=low/255.;
    const auto ink=(std::max)(1.-white,1e-6);
    auto colored=(std::clamp)(((high-low)/255./ink-.06)/.19,0.,1.);
    colored=colored*colored*(3.-2.*colored);
    for(int channel=0;channel<3;++channel) {
        const auto value=input[channel]/255.;
        const auto transformed=target>=luminance
            ? value+(1.-value)*(target-luminance)/(std::max)(1.-luminance,1e-6)
            : value*target/(std::max)(luminance,1e-6);
        // Colored ink was antialiased against white paper. Replace that white
        // contribution rather than retaining a bright fringe on dark paper.
        const auto color=(std::min)(1.,(value-white)/ink*1.3)*ink+white*.12;
        mapped[channel]=static_cast<unsigned char>(std::lround(
            (std::clamp)(transformed+(color-transformed)*colored,0.,1.)*255.));
    }
}

const std::array<unsigned char,33*33*33*4>& document_night_cube() noexcept {
    static const auto cube=[] {
        std::array<unsigned char,33*33*33*4> bytes{};
        std::size_t offset=0;
        for(unsigned int red=0;red<33;++red)for(unsigned int green=0;green<33;++green)
            for(unsigned int blue=0;blue<33;++blue) {
                const unsigned char input[]={static_cast<unsigned char>((blue*255+16)/32),
                    static_cast<unsigned char>((green*255+16)/32),static_cast<unsigned char>((red*255+16)/32)};
                unsigned char mapped[3];document_night_color(input,mapped);
                bytes[offset++]=mapped[2];bytes[offset++]=mapped[1];
                bytes[offset++]=mapped[0];bytes[offset++]=255;
            }
        return bytes;
    }();
    return cube;
}

bool can_draw_clip_geometry(const D2D1_MATRIX_3X2_F& transform,
                            D2D1_PRIMITIVE_BLEND blend) noexcept {
    // COPY/knockout parents must preserve the original clearing extent.
    if (blend != D2D1_PRIMITIVE_BLEND_SOURCE_OVER) return false;
    auto inverse = *D2D1::Matrix3x2F::ReinterpretBaseType(&transform);
    return inverse.Invert() && std::isfinite(inverse._11) && std::isfinite(inverse._12) &&
           std::isfinite(inverse._21) && std::isfinite(inverse._22) &&
           std::isfinite(inverse._31) && std::isfinite(inverse._32);
}

class Surface {
public:
    ~Surface();
    HRESULT video_memory(std::uint64_t* budget, std::uint64_t* usage) noexcept {
        if (!budget || !usage) return E_INVALIDARG;
        *budget = 0; *usage = 0;
        ComPtr<IDXGIAdapter3> adapter3 = d3d12_ ? d3d12_->adapter3 : nullptr;
        HRESULT result = adapter3 ? S_OK : E_FAIL;
        if (!adapter3) {
            ComPtr<IDXGIAdapter> adapter;
            result = dxgi_device_ ? dxgi_device_->GetAdapter(&adapter) : E_FAIL;
            if (SUCCEEDED(result)) result = adapter.As(&adapter3);
        }
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(result)) result = adapter3->QueryVideoMemoryInfo(
            0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
        if (SUCCEEDED(result)) { *budget = info.Budget; *usage = info.CurrentUsage; }
        return result;
    }
    D2D1_SIZE_U storage_target_size() const noexcept { return target_->GetPixelSize(); }
    float storage_dpi() const noexcept { return dpi_; }
    bool prepare_storage(const std::vector<ScratchStorageNeed> &needs) noexcept {
        storage_.clear();
        storage_bytes_ = 0;
        const auto limit = scratch_limit();
        try {
            for (const auto &need : needs) {
                if (cancelled()) {
                    storage_.clear();
                    storage_bytes_ = 0;
                    return false;
                }
                const UINT count = need.targets + need.plain;
                const auto bytes = static_cast<std::uint64_t>(need.width) * need.height * 4 * count;
                if (!count || count > SCRATCH_STORAGE_MAX_ARRAY_SLICES || !bytes ||
                    storage_bytes_ + bytes > limit ||
                    storage_.size() + count > SCRATCH_STORAGE_MAX_SLOTS)
                    continue;
                // Reserve room before allocating so the old scratch pool and
                // planned storage share the existing byte budget.
                trim_scratch(limit - storage_bytes_ - bytes);
                // A saved backdrop is sampled while initializing a capture.
                // Keep shader inputs and render targets in separate textures.
                const auto begin = storage_.size();
                auto result = allocate_storage_slices(need, need.targets, D2D1_BITMAP_OPTIONS_TARGET);
                if (SUCCEEDED(result)) result = allocate_storage_slices(
                    need, need.plain, D2D1_BITMAP_OPTIONS_NONE);
                if (FAILED(result)) {
                    storage_.resize(begin);
                    continue;
                }
                storage_bytes_ += bytes;
            }
            trim_scratch(scratch_limit());
            return !storage_.empty();
        } catch (...) {
            storage_.clear();
            storage_bytes_ = 0;
            return false;
        }
    }
    struct JpegImage {
        // WIC streams borrow this memory. It must outlive every decoder/source.
        std::vector<unsigned char> bytes;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<ID2D1ImageSourceFromWic> source;
        UINT width=0,height=0;
    };
    struct ImagePlanes {
        ComPtr<ID2D1Bitmap1> colors,mask;
        ComPtr<ID2D1ColorContext> profile,destination;
        UINT width=0,height=0,intent=0;
    };
    struct CpuBitmap {
        UINT width = 0;
        UINT height = 0;
        std::vector<std::uint8_t> bgra;
        // When present the four bytes are straight CMYK, never premultiplied.
        std::shared_ptr<const std::vector<uint8_t>> cmyk_lut;
    };
    struct Bitmap {
        Surface* owner;
        ComPtr<ID2D1Bitmap1> resource;
        std::shared_ptr<JpegImage> jpeg{};
        std::shared_ptr<const ImagePlanes> planes{};
        ComPtr<ID2D1Effect> color_effect{},mask_effect{};
        ComPtr<ID2D1Image> image{};
        std::shared_ptr<const CpuBitmap> cpu_bitmap{};
        mutable std::shared_ptr<leaflet_d3d12::Dx12Texture> dx12_texture{};
    };
    struct PatternData {
        ComPtr<ID2D1CommandList> source;
        D2D1_RECT_F cell{};
        std::shared_ptr<const CpuBitmap> cpu_bitmap;
    };
    struct Pattern {Surface* owner=nullptr;std::shared_ptr<const PatternData> data;ComPtr<ID2D1ImageBrush> brush;};
    HRESULT bind_pattern(const std::shared_ptr<const PatternData>& data,std::unique_ptr<Pattern>& output) noexcept {
        try {auto created=std::make_unique<Pattern>();created->owner=this;created->data=data;
            const auto props=D2D1::ImageBrushProperties(data->cell,D2D1_EXTEND_MODE_WRAP,D2D1_EXTEND_MODE_WRAP,D2D1_INTERPOLATION_MODE_LINEAR);
            // Image brushes anchor their source rectangle at the brush origin.
            // PDF cells keep their BBox origin in pattern space instead.
            const auto brush_props=D2D1::BrushProperties(1.f,D2D1::Matrix3x2F::Translation(data->cell.left,data->cell.top));
            const auto result=d2d_context_->CreateImageBrush(data->source.Get(),props,brush_props,&created->brush);
            if(SUCCEEDED(result))output=std::move(created);return result;
        }catch(...){return E_OUTOFMEMORY;}
    }
    HRESULT draw_pattern(Pattern* pattern,const D2D1_RECT_F& area) noexcept {
        if(!drawing_||!pattern||pattern->owner!=this||!pattern->brush)return E_INVALIDARG;
        d2d_context_->FillRectangle(area,pattern->brush.Get());return S_OK;
    }
    HRESULT record_pattern(void* scene,const D2D1_RECT_F& view,const D2D1_RECT_F& cell,std::unique_ptr<Pattern>& output) noexcept;

    struct Path {
        Surface* owner;
        ComPtr<ID2D1Geometry> resource;
        ComPtr<ID2D1GeometryRealization> fill_realization;
        bool rectangle = false;
        StrokeParams stroke;
        std::shared_ptr<const std::vector<SpdfD2DPathCommand>> tile_path;
        bool even_odd = false;
    };

    struct StrokeStyle {
        Surface* owner;
        ComPtr<ID2D1StrokeStyle1> resource;
        StrokeParams stroke;
        bool hairline = false;
        bool has_dashes = false;
        float dash_offset = 0.0f;
        std::shared_ptr<const std::vector<float>> dashes;
    };
    struct Mesh {Surface* owner;ComPtr<ID2D1GradientMesh> resource;};

    HRESULT create_mesh(const std::vector<float>& values,std::unique_ptr<Mesh>& mesh) noexcept {
        if(values.empty()||values.size()%18||values.size()>65536*18)return E_INVALIDARG;
        ComPtr<ID2D1DeviceContext2> context;auto result=d2d_context_.As(&context);if(FAILED(result))return result;
        try {std::vector<D2D1_GRADIENT_MESH_PATCH> patches;patches.reserve(values.size()/18);
            for(size_t i=0;i<values.size();i+=18){const auto* a=values.data()+i;const auto* b=a+6;const auto* c=b+6;
                D2D1_GRADIENT_MESH_PATCH patch{};D2D1_POINT_2F points[16];
                for(int y=0;y<4;++y)for(int x=0;x<4;++x){const float u=float(x)/3,v=float(y)/3;
                    points[y*4+x]=D2D1::Point2F((1-v)*((1-u)*a[0]+u*b[0])+v*c[0],(1-v)*((1-u)*a[1]+u*b[1])+v*c[1]);}
                std::memcpy(&patch.point00,points,sizeof(points));
                patch.color00=D2D1::ColorF(a[2],a[3],a[4],a[5]);patch.color03=D2D1::ColorF(b[2],b[3],b[4],b[5]);
                patch.color30=patch.color33=D2D1::ColorF(c[2],c[3],c[4],c[5]);
                patch.topEdgeMode=patch.leftEdgeMode=patch.bottomEdgeMode=patch.rightEdgeMode=D2D1_PATCH_EDGE_MODE_ALIASED;
                patches.push_back(patch);}
            auto created=std::make_unique<Mesh>();created->owner=this;
            result=context->CreateGradientMesh(patches.data(),static_cast<UINT32>(patches.size()),&created->resource);
            if(SUCCEEDED(result))mesh=std::move(created);return result;
        }catch(...){return E_OUTOFMEMORY;}
    }
    HRESULT draw_mesh(Mesh* mesh) noexcept {
        if(!drawing_||!mesh||mesh->owner!=this)return E_INVALIDARG;
        ComPtr<ID2D1DeviceContext2> context;const auto result=d2d_context_.As(&context);
        if(SUCCEEDED(result))context->DrawGradientMesh(mesh->resource.Get());return result;
    }
    HRESULT draw_backdrop_bitmap(Bitmap* bitmap,bool interpolate) noexcept {
        if(!drawing_||!bitmap||bitmap->owner!=this)return E_INVALIDARG;
        const auto size=bitmap->resource->GetSize();
        D2D1_MATRIX_3X2_F current;d2d_context_->GetTransform(&current);
        const auto transform=D2D1::Matrix3x2F::Scale(1/size.width,1/size.height)* *D2D1::Matrix3x2F::ReinterpretBaseType(&current);
        const auto origin=D2D1::Point2F(0,0);
        d2d_context_->SetTransform(transform);d2d_context_->DrawImage(bitmap->resource.Get(),&origin,nullptr,
            interpolate?D2D1_INTERPOLATION_MODE_LINEAR:D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,D2D1_COMPOSITE_MODE_SOURCE_COPY);
        d2d_context_->SetTransform(current);return S_OK;
    }

    HRESULT initialize(
        HWND hwnd,
        std::uint32_t width,
        std::uint32_t height,
        float dpi,
        SpdfD2DInfo* info) noexcept {
        D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_10_0;
        HRESULT result = S_OK;
        dpi_ = dpi > 0 ? dpi : 96.0f;

        if (dx12_backend_available() && leaflet_d3d12::dx12_present_enabled()) {
            d3d12_ = leaflet_d3d12::SharedD3D12Context::create_hardware();
        }
        if (d3d12_) {
            result = d3d12_->dxgi_factory.As(&dxgi_factory_);
            if (SUCCEEDED(result)) {
                DXGI_SWAP_CHAIN_DESC1 description{};
                description.Width = std::max<std::uint32_t>(1, width);
                description.Height = std::max<std::uint32_t>(1, height);
                description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                description.SampleDesc.Count = 1;
                description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                description.BufferCount = SWAP_BUFFER_COUNT;
                description.Scaling = DXGI_SCALING_STRETCH;
                description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
                result = dxgi_factory_->CreateSwapChainForHwnd(
                    d3d12_->graphics_queue.Get(), hwnd, &description, nullptr, nullptr, &swap_chain_);
                if (SUCCEEDED(result)) {
                    result = swap_chain_.As(&swap_chain3_);
                }
                if (SUCCEEDED(result)) {
                    dxgi_factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
                    try {
                        compositor_ = std::make_unique<leaflet_d3d12::Dx12Compositor>();
                        result = compositor_->initialize(
                            d3d12_, swap_chain3_.Get(), description.Width, description.Height);
                        if (SUCCEEDED(result)) compositor_->register_window(hwnd);
                    } catch (...) {
                        result = E_OUTOFMEMORY;
                    }
                }
            }
            if (SUCCEEDED(result) && attach_dx12_shared_device(d3d12_->handles())) {
                dx12_native_ = true;
                driver_ = SPDF_D2D_DRIVER_HARDWARE;
                feature_level_ = d3d12_->feature_level;
                if (info != nullptr) {
                    info->driver = driver_;
                    info->feature_level = static_cast<std::uint32_t>(feature_level_);
                    wcsncpy_s(info->adapter_name, SPDF_D2D_ADAPTER_NAME_LENGTH,
                        d3d12_->adapter_name, _TRUNCATE);
                }
                return S_OK;
            }
            // Fall back cleanly to legacy pure D3D11 + D2D if DX12 SwapChain setup failed.
            compositor_.reset();
            swap_chain3_.Reset();
            swap_chain_.Reset();
            dxgi_factory_.Reset();
            d2d_factory_.Reset();
            d3d12_.reset();
        }

        if (dx12_only()) return DXGI_ERROR_UNSUPPORTED;
        result = create_d3d_device(
            D3D_DRIVER_TYPE_HARDWARE, d3d_device_, feature_level);
        if (SUCCEEDED(result)) {
            driver_ = SPDF_D2D_DRIVER_HARDWARE;
        } else {
            result = create_d3d_device(D3D_DRIVER_TYPE_WARP, d3d_device_, feature_level);
            if (FAILED(result)) {
                return result;
            }
            driver_ = SPDF_D2D_DRIVER_WARP;
        }

        result = d3d_device_.As(&dxgi_device_);
        if (FAILED(result)) {
            return result;
        }
        ComPtr<IDXGIAdapter> adapter;
        result = dxgi_device_->GetAdapter(&adapter);
        if (FAILED(result)) {
            return result;
        }
        result = adapter->GetParent(IID_PPV_ARGS(&dxgi_factory_));
        if (FAILED(result)) {
            return result;
        }
        feature_level_ = feature_level;

        D2D1_FACTORY_OPTIONS options{};
        result = D2D1CreateFactory(
            D2D1_FACTORY_TYPE_MULTI_THREADED,
            __uuidof(ID2D1Factory1),
            &options,
            reinterpret_cast<void**>(d2d_factory_.GetAddressOf()));
        if (FAILED(result)) {
            return result;
        }
        mask_lerp_available_ = SUCCEEDED(MaskLerpEffect::Register(d2d_factory_.Get()));
        const auto backdrop_effect=BackdropSourceEffect::Register(d2d_factory_.Get());
        if(FAILED(backdrop_effect))return backdrop_effect;
        result = d2d_factory_->CreateDevice(dxgi_device_.Get(), &d2d_device_);
        if (FAILED(result)) {
            return result;
        }
        result = d2d_device_->CreateDeviceContext(
            D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2d_context_);
        if (FAILED(result)) {
            return result;
        }
        configure_antialiasing();
        d2d_factory_.As(&multithread_);
        // Geometry realizations cache tessellation for repeated zoom/pan frames.
        // They are optional and FillGeometry remains the compatibility path.
        d2d_context_.As(&d2d_context1_);
        d2d_context_.As(&d2d_context6_);
        result = DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite_factory_.GetAddressOf()));
        if (FAILED(result)) {
            return result;
        }
        {
            std::lock_guard<std::mutex> lock(shared_d2d_->mutex);
            shared_d2d_->d2d_factory = d2d_factory_;
            shared_d2d_->d3d_device = d3d_device_;
            shared_d2d_->dxgi_device = dxgi_device_;
            shared_d2d_->d2d_device = d2d_device_;
            shared_d2d_->multithread = multithread_;
            shared_d2d_->dwrite_factory = dwrite_factory_;
            shared_d2d_->mask_lerp_available = mask_lerp_available_;
        }

        DXGI_SWAP_CHAIN_DESC1 description{};
        description.Width = std::max<std::uint32_t>(1, width);
        description.Height = std::max<std::uint32_t>(1, height);
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        description.BufferCount = SWAP_BUFFER_COUNT;
        description.Scaling = DXGI_SCALING_STRETCH;
        description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        result = dxgi_factory_->CreateSwapChainForHwnd(
            d3d_device_.Get(), hwnd, &description, nullptr, nullptr, &swap_chain_);
        if (FAILED(result)) {
            return result;
        }
        dxgi_factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        result = create_target();
        if (SUCCEEDED(result) && info != nullptr) {
            info->driver = driver_;
            info->feature_level = static_cast<std::uint32_t>(feature_level_);
            set_adapter_name(d3d_device_.Get(), info);
        }
        return result;
    }

    HRESULT resize(std::uint32_t width, std::uint32_t height, float dpi) noexcept {
        if (!swap_chain_ || drawing_ || width == 0 || height == 0) {
            return E_INVALIDARG;
        }
        trim_scratch(0);
        if (dx12_native_ && compositor_) {
            d2d_offscreen_target_.Reset();
            d2d_offscreen_read_.Reset();
            compositor_->release_back_buffers();
            const auto result = swap_chain_->ResizeBuffers(
                0, width, height, DXGI_FORMAT_UNKNOWN, 0);
            if (FAILED(result)) {
                return result;
            }
            dpi_ = dpi > 0 ? dpi : dpi_;
            if (d2d_context_) d2d_context_->SetDpi(dpi_, dpi_);
            return compositor_->recreate_back_buffers(swap_chain3_.Get(), width, height);
        }
        release_swap_targets();
        if (multithread_) multithread_->Enter();
        const auto result = swap_chain_->ResizeBuffers(
            0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (multithread_) multithread_->Leave();
        if (FAILED(result)) {
            return result;
        }
        dpi_ = dpi > 0 ? dpi : dpi_;
        return create_target();
    }

    HRESULT clear(std::uint32_t argb) noexcept {
        if ((!d2d_context_ && !(dx12_native_ && compositor_)) ||
                (!target_ && !(dx12_native_ && compositor_)) || !swap_chain_) {
            return E_UNEXPECTED;
        }
        auto result = begin_frame(argb);
        if (FAILED(result)) {
            return result;
        }
        return end_frame();
    }

    HRESULT begin_frame(std::uint32_t argb) noexcept {
        if (drawing_ || layer_depth_ != 0 || axis_clip_depth_ != 0 ||
                !mask_captures_.empty() || !composite_captures_.empty()) {
            return E_UNEXPECTED;
        }
        if (dx12_native_ && !worker_context_ && compositor_) {
            if (!scene_rasters_.empty()) trim_scene_rasters();
            frame_clear_argb_ = argb;
            current_transform_ = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
            d2d_frame_active_ = false;
            const auto hr = compositor_->begin_frame(swap_chain3_.Get(), argb);
            if (FAILED(hr)) return hr;
            drawing_ = true;
            return S_OK;
        }
        if (!d2d_context_ || !target_) {
            return E_UNEXPECTED;
        }
        if (!scene_rasters_.empty()) trim_scene_rasters();
        const auto alpha = static_cast<float>((argb >> 24) & 0xff) / 255.0f;
        const auto red = static_cast<float>((argb >> 16) & 0xff) / 255.0f;
        const auto green = static_cast<float>((argb >> 8) & 0xff) / 255.0f;
        const auto blue = static_cast<float>(argb & 0xff) / 255.0f;
        d2d_context_->BeginDraw();
        drawing_ = true;
        configure_antialiasing();
        d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
        d2d_context_->Clear(D2D1::ColorF(red, green, blue, alpha));
        return S_OK;
    }

    HRESULT set_transform(
        float m11,
        float m12,
        float m21,
        float m22,
        float dx,
        float dy) noexcept {
        if (!drawing_) {
            return E_UNEXPECTED;
        }
        current_transform_ = {m11, m12, m21, m22, dx, dy};
        if (dx12_frame_direct()) {
            return S_OK;
        }
        if (!d2d_context_) {
            return E_UNEXPECTED;
        }
        for (const auto& capture : composite_captures_) {
            if (capture.cropped) {
                dx -= capture.destination_origin.x;
                dy -= capture.destination_origin.y;
            }
        }
        d2d_context_->SetTransform(D2D1::Matrix3x2F(
            m11, m12, m21, m22, dx, dy));
        return S_OK;
    }

    void ensure_luminosity_lut() noexcept {
        if (luminosity_lut_ || !d2d_context_ || !luminosity_lut_rgba_ || luminosity_lut_edge_ < 2) {
            return;
        }
        ComPtr<ID2D1DeviceContext2> ctx2;
        if (SUCCEEDED(d2d_context_.As(&ctx2))) {
            const UINT32 e = luminosity_lut_edge_;
            const std::uint32_t extents[] = {e, e, e};
            const std::uint32_t strides[] = {e * 4, e * e * 4};
            ctx2->CreateLookupTable3D(D2D1_BUFFER_PRECISION_8BPC_UNORM,
                extents, luminosity_lut_rgba_->data(),
                static_cast<UINT32>(luminosity_lut_rgba_->size()), strides, &luminosity_lut_);
        }
    }

    // Factory creation is separate from D3D11 device creation. Geometry-only
    // compatibility requests must not allocate a second graphics device.
    HRESULT ensure_factory_locked() noexcept {
        if (dx12_only()) { ++blocked_d2d_accesses; return DXGI_ERROR_UNSUPPORTED; }
        if (!shared_d2d_->d2d_factory) {
            D2D1_FACTORY_OPTIONS options{};
            const auto result = D2D1CreateFactory(
                D2D1_FACTORY_TYPE_MULTI_THREADED,
                __uuidof(ID2D1Factory1),
                &options,
                reinterpret_cast<void**>(shared_d2d_->d2d_factory.GetAddressOf()));
            if (FAILED(result)) return result;
        }
        d2d_factory_ = shared_d2d_->d2d_factory;
        return S_OK;
    }

    HRESULT ensure_geometry_factory() noexcept {
        if (d2d_factory_) return S_OK;
        std::lock_guard<std::mutex> lock(shared_d2d_->mutex);
        return ensure_factory_locked();
    }

    unsigned backend_resources() noexcept {
        std::lock_guard<std::mutex> lock(shared_d2d_->mutex);
        return (dx12_native_ ? 1u : 0u) |
            (shared_d2d_->d2d_factory ? 2u : 0u) |
            (shared_d2d_->d2d_device ? 4u : 0u);
    }

    HRESULT ensure_d2d_offscreen() noexcept {
        if (dx12_only()) { ++blocked_d2d_accesses; return DXGI_ERROR_UNSUPPORTED; }
        if (d2d_context_) return S_OK;
        std::lock_guard<std::mutex> lock(shared_d2d_->mutex);
        if (d2d_context_) return S_OK;
        HRESULT result = S_OK;
        if (d2d_factory_ && !shared_d2d_->d2d_factory) shared_d2d_->d2d_factory = d2d_factory_;
        if (d3d_device_ && !shared_d2d_->d3d_device) shared_d2d_->d3d_device = d3d_device_;
        if (dxgi_device_ && !shared_d2d_->dxgi_device) shared_d2d_->dxgi_device = dxgi_device_;
        if (d2d_device_ && !shared_d2d_->d2d_device) shared_d2d_->d2d_device = d2d_device_;
        if (multithread_ && !shared_d2d_->multithread) shared_d2d_->multithread = multithread_;
        if (dwrite_factory_ && !shared_d2d_->dwrite_factory) shared_d2d_->dwrite_factory = dwrite_factory_;
        if (mask_lerp_available_) shared_d2d_->mask_lerp_available = true;
        result = ensure_factory_locked();
        if (FAILED(result)) return result;
        if (!shared_d2d_->d3d_device) {
            D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_10_0;
            result = create_d3d_device(D3D_DRIVER_TYPE_HARDWARE, shared_d2d_->d3d_device, fl);
            if (FAILED(result)) {
                result = create_d3d_device(D3D_DRIVER_TYPE_WARP, shared_d2d_->d3d_device, fl);
            }
            if (FAILED(result)) return result;
            result = shared_d2d_->d3d_device.As(&shared_d2d_->dxgi_device);
            if (FAILED(result)) return result;
        }
        shared_d2d_->mask_lerp_available = shared_d2d_->mask_lerp_available
            || SUCCEEDED(MaskLerpEffect::Register(shared_d2d_->d2d_factory.Get()));
        const auto backdrop_effect = BackdropSourceEffect::Register(shared_d2d_->d2d_factory.Get());
        if (FAILED(backdrop_effect)) return backdrop_effect;
        if (!shared_d2d_->d2d_device) {
            result = shared_d2d_->d2d_factory->CreateDevice(
                shared_d2d_->dxgi_device.Get(), &shared_d2d_->d2d_device);
            if (FAILED(result)) return result;
        }
        if (!shared_d2d_->multithread) {
            shared_d2d_->d2d_factory.As(&shared_d2d_->multithread);
        }
        if (!shared_d2d_->dwrite_factory) {
            result = DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(shared_d2d_->dwrite_factory.GetAddressOf()));
            if (FAILED(result)) return result;
        }
        d2d_factory_ = shared_d2d_->d2d_factory;
        d3d_device_ = shared_d2d_->d3d_device;
        dxgi_device_ = shared_d2d_->dxgi_device;
        d2d_device_ = shared_d2d_->d2d_device;
        multithread_ = shared_d2d_->multithread;
        dwrite_factory_ = shared_d2d_->dwrite_factory;
        mask_lerp_available_ = shared_d2d_->mask_lerp_available;
        result = d2d_device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2d_context_);
        if (FAILED(result)) return result;
        d2d_context_->SetDpi(dpi_, dpi_);
        configure_antialiasing();
        d2d_context_.As(&d2d_context1_);
        d2d_context_.As(&d2d_context6_);
        ensure_luminosity_lut();
        return S_OK;
    }

    HRESULT ensure_bitmap_dx12(Bitmap* bmp) noexcept {
        if (!bmp || bmp->owner != this) return E_INVALIDARG;
        if (bmp->dx12_texture && bmp->dx12_texture->resource) return S_OK;
        if (!compositor_ || !bmp->cpu_bitmap) return E_FAIL;
        return compositor_->upload_texture_2d(
            bmp->cpu_bitmap->bgra.data(),
            bmp->cpu_bitmap->width,
            bmp->cpu_bitmap->height,
            bmp->cpu_bitmap->width * 4,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            bmp->dx12_texture);
    }

    HRESULT ensure_bitmap_d2d(Bitmap* bmp) noexcept {
        if (!bmp || bmp->owner != this) return E_INVALIDARG;
        if (bmp->resource || bmp->jpeg || bmp->image) return S_OK;
        if (!bmp->cpu_bitmap) return E_INVALIDARG;
        if (FAILED(ensure_d2d_offscreen())) return E_FAIL;
        return create_d2d_bitmap_from_cpu(*bmp->cpu_bitmap, &bmp->resource);
    }

    HRESULT create_d2d_bitmap_from_cpu(const CpuBitmap& cpu, ID2D1Bitmap1** out) const noexcept {
        if (!d2d_context_ || !out || cpu.width == 0 || cpu.height == 0 ||
                cpu.bgra.size() < static_cast<std::size_t>(cpu.width) * 4 * cpu.height) {
            return E_INVALIDARG;
        }
        const auto properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f,
            96.0f);
        return d2d_context_->CreateBitmap(
            D2D1::SizeU(cpu.width, cpu.height),
            cpu.bgra.data(),
            cpu.width * 4,
            &properties,
            out);
    }

    HRESULT create_bitmap(
        const void* pixels,
        std::uint32_t width,
        std::uint32_t height,
        std::uint32_t stride,
        Bitmap** bitmap,
        bool lazy_d2d = false) noexcept {
        if ((!d2d_context_ && !dx12_native_) || pixels == nullptr || width == 0 || height == 0 ||
                stride < width * 4 || bitmap == nullptr) {
            return E_INVALIDARG;
        }
        *bitmap = nullptr;
        auto result_bitmap = new (std::nothrow) Bitmap{this, nullptr};
        if (result_bitmap == nullptr) {
            return E_OUTOFMEMORY;
        }
        const auto raw_bytes = static_cast<std::uint64_t>(width) * height * 4;
        const bool want_cpu = raw_bytes <= (dx12_native_ ? 128ULL : 32ULL) * 1024 * 1024;
        const bool defer_com = ((lazy_d2d && dx12_lazy_d2d()) || dx12_native_) && want_cpu;
        if (!defer_com) {
            if (FAILED(ensure_d2d_offscreen())) {
                delete result_bitmap;
                return E_FAIL;
            }
            const auto properties = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(
                    DXGI_FORMAT_B8G8R8A8_UNORM,
                    D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f,
                96.0f);
            const auto result = d2d_context_->CreateBitmap(
                D2D1::SizeU(width, height),
                pixels,
                stride,
                &properties,
                &result_bitmap->resource);
            if (FAILED(result)) {
                delete result_bitmap;
                return result;
            }
        }
        if ((defer_com || dx12_backend_available()) && want_cpu) {
            try {
                auto cpu = std::make_shared<CpuBitmap>();
                cpu->width = width;
                cpu->height = height;
                const auto row_bytes = static_cast<std::size_t>(width) * 4;
                cpu->bgra.resize(row_bytes * height);
                const auto* src_bytes = static_cast<const std::uint8_t*>(pixels);
                for (UINT r = 0; r < height; ++r) {
                    std::memcpy(cpu->bgra.data() + static_cast<std::size_t>(r) * row_bytes,
                                src_bytes + static_cast<std::size_t>(r) * stride, row_bytes);
                }
                result_bitmap->cpu_bitmap = std::move(cpu);
            } catch (const std::bad_alloc&) {
                if (defer_com) {
                    delete result_bitmap;
                    return E_OUTOFMEMORY;
                }
            }
        }
        *bitmap = result_bitmap;
        return S_OK;
    }

    HRESULT create_jpeg(const unsigned char* bytes,size_t size,UINT width,UINT height,UINT target_w,UINT target_h,Bitmap** bitmap) noexcept {
        if(!bytes||!bitmap||size<4||size>32*1024*1024||!width||!height||width>8192||height>8192||
            uint64_t(width)*height>16*1024*1024||!target_w||!target_h||target_w>width||target_h>height)return E_INVALIDARG;
        *bitmap=nullptr;
        // WIC is free-threaded. Keep this thread's COM initialization alive for
        // the lifetime of its sources (Qt may already have initialized STA).
        struct Apartment {HRESULT result=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
            ~Apartment(){if(SUCCEEDED(result))CoUninitialize();}};
        thread_local Apartment apartment;
        if(FAILED(apartment.result)&&apartment.result!=RPC_E_CHANGED_MODE)return apartment.result;
        try {
            auto jpeg=std::make_shared<JpegImage>();jpeg->bytes.assign(bytes,bytes+size);
            jpeg->width=target_w;jpeg->height=target_h;
            ComPtr<IWICImagingFactory2> factory;
            auto result=CoCreateInstance(CLSID_WICImagingFactory2,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory));
            if(SUCCEEDED(result))result=factory->CreateStream(&jpeg->stream);
            if(SUCCEEDED(result))result=jpeg->stream->InitializeFromMemory(jpeg->bytes.data(),static_cast<DWORD>(size));
            if(SUCCEEDED(result))result=factory->CreateDecoderFromStream(jpeg->stream.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&jpeg->decoder);
            if(SUCCEEDED(result))result=jpeg->decoder->GetFrame(0,&jpeg->frame);
            UINT w=0,h=0;if(SUCCEEDED(result))result=jpeg->frame->GetSize(&w,&h);
            if(FAILED(result))return result;if(w!=width||h!=height)return E_INVALIDARG;
            ComPtr<IWICBitmapSource> source;result=jpeg->frame.As(&source);
            ComPtr<IWICBitmapScaler> scaler;
            if(SUCCEEDED(result)&&(target_w!=width||target_h!=height)){
                result=factory->CreateBitmapScaler(&scaler);
                if(SUCCEEDED(result))result=scaler->Initialize(source.Get(),target_w,target_h,WICBitmapInterpolationModeFant);
                if(SUCCEEDED(result))result=scaler.As(&source);
            }
            if(FAILED(result))return result;
            auto created=std::make_unique<Bitmap>();created->owner=this;
            if ((dx12_backend_available() || dx12_native_) &&
                    std::uint64_t(target_w) * target_h * 4 <= 64ULL * 1024 * 1024) {
                ComPtr<IWICFormatConverter> pbgra;
                if (SUCCEEDED(factory->CreateFormatConverter(&pbgra)) &&
                        SUCCEEDED(pbgra->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
                            WICBitmapDitherTypeNone, nullptr, 0., WICBitmapPaletteTypeCustom))) {
                    auto cpu = std::make_shared<CpuBitmap>();
                    cpu->width = target_w;
                    cpu->height = target_h;
                    const UINT row_bytes = target_w * 4;
                    const UINT total_bytes = row_bytes * target_h;
                    cpu->bgra.resize(total_bytes);
                    if (SUCCEEDED(pbgra->CopyPixels(nullptr, row_bytes, total_bytes, cpu->bgra.data()))) {
                        created->cpu_bitmap = std::move(cpu);
                    }
                }
            }
            if (dx12_native_ && created->cpu_bitmap && !d2d_context_) {
                *bitmap = created.release();
                return S_OK;
            }
            if (FAILED(ensure_d2d_offscreen())) return E_FAIL;
            ComPtr<ID2D1DeviceContext2> context;
            result=d2d_context_.As(&context);
            if(SUCCEEDED(result))result=context->CreateImageSourceFromWic(source.Get(),
                D2D1_IMAGE_SOURCE_LOADING_OPTIONS_RELEASE_SOURCE,D2D1_ALPHA_MODE_IGNORE,&jpeg->source);
            if(SUCCEEDED(result)){
                // The screen image is fully cached. Drop WIC CPU buffers and
                // the temporary encoded copy; immutable GPU planes are shared.
                source.Reset();scaler.Reset();jpeg->frame.Reset();jpeg->decoder.Reset();jpeg->stream.Reset();
                std::vector<unsigned char>().swap(jpeg->bytes);created->jpeg=std::move(jpeg);
            }
            else {
                // Older/unsupported drivers keep the page on the GPU by using
                // WIC's ordinary BGRA upload, without another lossy encoding.
                ComPtr<IWICFormatConverter> converter;result=factory->CreateFormatConverter(&converter);
                if(SUCCEEDED(result))result=converter->Initialize(source.Get(),GUID_WICPixelFormat32bppPBGRA,
                    WICBitmapDitherTypeNone,nullptr,0.,WICBitmapPaletteTypeCustom);
                const auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
                if(SUCCEEDED(result))result=d2d_context_->CreateBitmapFromWicBitmap(converter.Get(),&props,&created->resource);
            }
            if(SUCCEEDED(result))*bitmap=created.release();return result;
        }catch(...){return E_OUTOFMEMORY;}
    }

    HRESULT create_profile(const unsigned char* bytes,UINT size,ID2D1ColorContext** context) noexcept {
        if(!bytes||!context||size<128||size>4*1024*1024)return E_INVALIDARG;
        if(FAILED(ensure_d2d_offscreen()))return E_FAIL;
        try {
            const std::string key(reinterpret_cast<const char*>(bytes),size);
            auto found=source_profiles_.find(key);if(found!=source_profiles_.end())return found->second.CopyTo(context);
            if(source_profiles_.size()>=8){source_profiles_.clear();color_effects_.clear();}
            ComPtr<ID2D1ColorContext> created;const auto result=d2d_context_->CreateColorContext(D2D1_COLOR_SPACE_CUSTOM,bytes,size,&created);
            if(SUCCEEDED(result)){source_profiles_.emplace(key,created);return created.CopyTo(context);}return result;
        }catch(...){return E_OUTOFMEMORY;}
    }
    HRESULT upload_context() noexcept {
        if(upload_context_)return S_OK;
        if(FAILED(ensure_d2d_offscreen()))return E_FAIL;
        const auto result=d2d_device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&upload_context_);
        if(SUCCEEDED(result))upload_context_->SetDpi(96,96);return result;
    }
    HRESULT create_mask_image(const unsigned char* bytes,UINT width,UINT height,Bitmap** bitmap) noexcept {
        if(!bytes||!bitmap||!width||!height||uint64_t(width)*height>8*1024*1024)return E_INVALIDARG;*bitmap=nullptr;
        try {auto created=std::make_unique<Bitmap>();created->owner=this;
            if ((dx12_backend_available() || dx12_native_) &&
                    std::uint64_t(width) * height * 4 <= 32ULL * 1024 * 1024) {
                auto cpu = std::make_shared<CpuBitmap>();
                cpu->width = width;
                cpu->height = height;
                const auto px_count = static_cast<std::size_t>(width) * height;
                cpu->bgra.resize(px_count * 4);
                for (std::size_t i = 0; i < px_count; ++i) {
                    const auto a = bytes[i];
                    cpu->bgra[i * 4 + 0] = a;
                    cpu->bgra[i * 4 + 1] = a;
                    cpu->bgra[i * 4 + 2] = a;
                    cpu->bgra[i * 4 + 3] = a;
                }
                created->cpu_bitmap = std::move(cpu);
            }
            if (dx12_native_ && created->cpu_bitmap && !d2d_context_) {
                *bitmap = created.release();
                return S_OK;
            }
            if (FAILED(ensure_d2d_offscreen())) return E_FAIL;
            const auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
            ComPtr<ID2D1Bitmap1> source;
            auto result=d2d_context_->CreateBitmap(D2D1::SizeU(width,height),bytes,width,props,&source);
            if(SUCCEEDED(result))result=upload_context();
            const auto target_props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
            if(SUCCEEDED(result))result=upload_context_->CreateBitmap(D2D1::SizeU(width,height),nullptr,0,target_props,&created->resource);
            ComPtr<ID2D1SolidColorBrush> white;
            if(SUCCEEDED(result))result=upload_context_->CreateSolidColorBrush(D2D1::ColorF(1,1,1,1),&white);
            if(SUCCEEDED(result)){
                const auto area=D2D1::RectF(0,0,float(width),float(height));
                upload_context_->SetTarget(created->resource.Get());upload_context_->BeginDraw();upload_context_->Clear(D2D1::ColorF(0,0.f));
                upload_context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                upload_context_->FillOpacityMask(source.Get(),white.Get(),&area,nullptr);
                result=upload_context_->EndDraw();upload_context_->SetTarget(nullptr);
            }
            if(SUCCEEDED(result))*bitmap=created.release();return result;
        }catch(...){return E_OUTOFMEMORY;}
    }
    HRESULT bind_color_image(const std::shared_ptr<const ImagePlanes>& planes,Bitmap** bitmap) noexcept {
        if(!planes||!bitmap)return E_INVALIDARG;*bitmap=nullptr;
        try {
            auto created=std::make_unique<Bitmap>();created->owner=this;created->planes=planes;
            HRESULT result=S_OK;ComPtr<ID2D1Image> image=planes->colors;
            if(planes->profile){
                for(const auto& cached:color_effects_)if(cached.source.Get()==planes->profile.Get()&&cached.intent==planes->intent){created->color_effect=cached.effect;break;}
                const bool fresh=!created->color_effect;
                if(fresh)result=d2d_context_->CreateEffect(CLSID_D2D1ColorManagement,&created->color_effect);
                if(SUCCEEDED(result)){
                    auto* effect=created->color_effect.Get();effect->SetInput(0,image.Get());
                    if(fresh)result=effect->SetValue(D2D1_COLORMANAGEMENT_PROP_SOURCE_COLOR_CONTEXT,planes->profile.Get());
                    if(SUCCEEDED(result)&&fresh)result=effect->SetValue(D2D1_COLORMANAGEMENT_PROP_DESTINATION_COLOR_CONTEXT,planes->destination.Get());
                    if(SUCCEEDED(result)&&fresh)result=effect->SetValue(D2D1_COLORMANAGEMENT_PROP_ALPHA_MODE,D2D1_COLORMANAGEMENT_ALPHA_MODE_STRAIGHT);
                    if(SUCCEEDED(result)&&fresh)result=effect->SetValue(D2D1_COLORMANAGEMENT_PROP_SOURCE_RENDERING_INTENT,planes->intent);
                    if(SUCCEEDED(result)&&fresh)result=effect->SetValue(D2D1_COLORMANAGEMENT_PROP_DESTINATION_RENDERING_INTENT,planes->intent);
                    if(SUCCEEDED(result))effect->GetOutput(image.ReleaseAndGetAddressOf());
                    if(SUCCEEDED(result)&&fresh){if(color_effects_.size()>=16)color_effects_.clear();color_effects_.push_back({planes->profile,created->color_effect,planes->intent});}
                }
            }
            if(SUCCEEDED(result)&&planes->mask){
                result=d2d_context_->CreateEffect(CLSID_D2D1AlphaMask,&created->mask_effect);
                if(SUCCEEDED(result)){
                    created->mask_effect->SetInput(0,image.Get());created->mask_effect->SetInput(1,planes->mask.Get());
                    created->mask_effect->GetOutput(image.ReleaseAndGetAddressOf());
                }
            }
            if(SUCCEEDED(result)){created->image=image;*bitmap=created.release();}return result;
        }catch(...){return E_OUTOFMEMORY;}
    }
    HRESULT create_color_image(const unsigned char* pixels,UINT width,UINT height,UINT channels,ID2D1ColorContext* profile,
        const unsigned char* mask,UINT mw,UINT mh,UINT intent,Bitmap** bitmap) noexcept {
        if(!pixels||!bitmap||!width||!height||width>8192||height>8192||uint64_t(width)*height>8*1024*1024||
            (channels!=3&&channels!=4)||intent>3||(channels==4&&!profile)||(mask&&(mw!=width||mh!=height)))return E_INVALIDARG;
        if(FAILED(ensure_d2d_offscreen()))return E_FAIL;
        try {
            auto data=std::make_shared<ImagePlanes>();data->width=width;data->height=height;data->intent=intent;data->profile=profile;
            const auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_R8G8B8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
            auto result=d2d_context_->CreateBitmap(D2D1::SizeU(width,height),pixels,width*4,props,&data->colors);
            if(SUCCEEDED(result)&&profile){
                if(!destination_profile_)result=d2d_context_->CreateColorContext(D2D1_COLOR_SPACE_SRGB,nullptr,0,&destination_profile_);
                data->destination=destination_profile_;
            }
            if(SUCCEEDED(result)&&mask){
                const auto mask_props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
                result=d2d_context_->CreateBitmap(D2D1::SizeU(mw,mh),mask,mw,mask_props,&data->mask);
            }
            auto colors_only=std::make_shared<ImagePlanes>(*data);colors_only->mask.Reset();
            Bitmap* bound=nullptr;if(SUCCEEDED(result))result=bind_color_image(colors_only,&bound);
            std::unique_ptr<Bitmap> created(bound);
            if(SUCCEEDED(result)){
                // Resolve ICC and alpha at the source sampling grid once.
                // Letting transforms interpolate CMYK before conversion gives
                // different colors and would rerun the effect on every zoom.
                result=upload_context();ComPtr<ID2D1DeviceContext> context=upload_context_;
                ComPtr<ID2D1Bitmap1> converted;
                const auto target_props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
                if(SUCCEEDED(result))result=context->CreateBitmap(D2D1::SizeU(width,height),nullptr,0,target_props,&converted);
                if(SUCCEEDED(result)){
                    context->SetDpi(96,96);context->SetTarget(converted.Get());context->BeginDraw();context->Clear(D2D1::ColorF(0,0.f));
                    context->DrawImage(created->image.Get());result=context->EndDraw();context->SetTarget(nullptr);
                }
                if(SUCCEEDED(result)&&data->mask){
                    // Keep four color components separate from alpha through
                    // the ICC pass, before combining independent alpha.
                    ComPtr<ID2D1Bitmap1> masked;
                    result=context->CreateBitmap(D2D1::SizeU(width,height),nullptr,0,target_props,&masked);
                    ComPtr<ID2D1SolidColorBrush> white;
                    if(SUCCEEDED(result))result=context->CreateSolidColorBrush(D2D1::ColorF(1,1,1,1),&white);
                    if(SUCCEEDED(result)){
                        context->SetTarget(masked.Get());context->BeginDraw();context->Clear(D2D1::ColorF(0,0.f));
                        context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                        const auto area=D2D1::RectF(0,0,float(width),float(height));
                        context->FillOpacityMask(data->mask.Get(),white.Get(),&area,nullptr);
                        context->DrawImage(converted.Get(),nullptr,&area,D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,D2D1_COMPOSITE_MODE_SOURCE_IN);
                        result=context->EndDraw();context->SetTarget(nullptr);converted=masked;
                    }
                }
                if(SUCCEEDED(result)){
                    if (dx12_backend_available() &&
                            std::uint64_t(width) * height * 4 <= 16ULL * 1024 * 1024) {
                        ComPtr<ID2D1Bitmap1> cpu_stage;
                        const auto read_props = D2D1::BitmapProperties1(
                            D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
                        if (SUCCEEDED(context->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0, read_props, &cpu_stage)) &&
                                SUCCEEDED(cpu_stage->CopyFromBitmap(nullptr, converted.Get(), nullptr))) {
                            D2D1_MAPPED_RECT mapped{};
                            if (SUCCEEDED(cpu_stage->Map(D2D1_MAP_OPTIONS_READ, &mapped))) {
                                auto cpu = std::make_shared<CpuBitmap>();
                                cpu->width = width;
                                cpu->height = height;
                                const auto row_bytes = static_cast<std::size_t>(width) * 4;
                                cpu->bgra.resize(row_bytes * height);
                                for (UINT r = 0; r < height; ++r) {
                                    std::memcpy(cpu->bgra.data() + static_cast<std::size_t>(r) * row_bytes,
                                                mapped.bits + static_cast<std::size_t>(r) * mapped.pitch, row_bytes);
                                }
                                cpu_stage->Unmap();
                                created->cpu_bitmap = std::move(cpu);
                            }
                        }
                    }
                    if(created->color_effect)created->color_effect->SetInput(0,nullptr);
                    created->resource=converted;created->image.Reset();created->color_effect.Reset();created->mask_effect.Reset();created->planes.reset();
                    *bitmap=created.release();
                }
            }
            if(created&&created->color_effect)created->color_effect->SetInput(0,nullptr);
            return result;
        }catch(...){return E_OUTOFMEMORY;}
    }

    void realize_path(Path* path) noexcept {
        if (d2d_context1_ && path && path->resource && !path->fill_realization) {
            // High zoom uses the original geometry to preserve sharpness.
            d2d_context1_->CreateFilledGeometryRealization(
                path->resource.Get(), 0.05f, &path->fill_realization);
        }
    }

    HRESULT build_d2d_path_geometry(
        const SpdfD2DPathCommand* commands,
        std::uint32_t command_count,
        bool even_odd,
        ID2D1PathGeometry** out) noexcept {
        if (commands == nullptr || command_count == 0 || out == nullptr) {
            return E_INVALIDARG;
        }
        *out = nullptr;
        ComPtr<ID2D1PathGeometry> geometry;
        auto result = ensure_geometry_factory();
        if (FAILED(result)) return result;
        result = d2d_factory_->CreatePathGeometry(&geometry);
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(result)) {
            result = geometry->Open(&sink);
        }
        if (FAILED(result)) {
            return result;
        }
        sink->SetFillMode(even_odd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
        bool figure_open = false;
        for (std::uint32_t index = 0; index < command_count; ++index) {
            const auto& command = commands[index];
            switch (command.type) {
            case SPDF_D2D_PATH_MOVE:
                if (figure_open) {
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                }
                sink->BeginFigure(
                    D2D1::Point2F(command.points[0], command.points[1]),
                    D2D1_FIGURE_BEGIN_FILLED);
                figure_open = true;
                break;
            case SPDF_D2D_PATH_LINE:
                if (!figure_open) {
                    result = E_INVALIDARG;
                    break;
                }
                sink->AddLine(D2D1::Point2F(command.points[0], command.points[1]));
                break;
            case SPDF_D2D_PATH_CUBIC:
                if (!figure_open) {
                    result = E_INVALIDARG;
                    break;
                }
                sink->AddBezier(D2D1::BezierSegment(
                    D2D1::Point2F(command.points[0], command.points[1]),
                    D2D1::Point2F(command.points[2], command.points[3]),
                    D2D1::Point2F(command.points[4], command.points[5])));
                break;
            case SPDF_D2D_PATH_CLOSE:
                if (!figure_open) {
                    result = E_INVALIDARG;
                    break;
                }
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                figure_open = false;
                break;
            default:
                result = E_INVALIDARG;
                break;
            }
            if (FAILED(result)) {
                break;
            }
        }
        if (SUCCEEDED(result) && figure_open) {
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
        }
        if (SUCCEEDED(result)) {
            result = sink->Close();
        }
        if (FAILED(result)) {
            return result;
        }
        *out = geometry.Detach();
        return S_OK;
    }

    HRESULT ensure_path_geometry(Path* p) noexcept {
        if (!p) return E_INVALIDARG;
        if (p->resource) return ensure_geometry_factory();
        if (!p->tile_path || p->tile_path->empty()) return E_INVALIDARG;
        ComPtr<ID2D1PathGeometry> geom;
        const auto hr = build_d2d_path_geometry(
            p->tile_path->data(), static_cast<std::uint32_t>(p->tile_path->size()), p->even_odd, &geom);
        if (SUCCEEDED(hr)) p->resource = geom;
        return hr;
    }

    HRESULT create_path(
        const SpdfD2DPathCommand* commands,
        std::uint32_t command_count,
        bool even_odd,
        Path** path, bool prepare_fill = true, bool lazy_geometry = false) noexcept {
        if (commands == nullptr || command_count == 0 || path == nullptr) {
            return E_INVALIDARG;
        }
        *path = nullptr;
        auto result_path = new (std::nothrow) Path{this, nullptr, nullptr};
        if (result_path == nullptr) {
            return E_OUTOFMEMORY;
        }
        if ((lazy_geometry || dx12_only()) && dx12_lazy_d2d()) {
            bool figure_open = false;
            for (std::uint32_t index = 0; index < command_count; ++index) {
                const auto& command = commands[index];
                switch (command.type) {
                case SPDF_D2D_PATH_MOVE:
                    figure_open = true;
                    break;
                case SPDF_D2D_PATH_LINE:
                case SPDF_D2D_PATH_CUBIC:
                    if (!figure_open) { delete result_path; return E_INVALIDARG; }
                    break;
                case SPDF_D2D_PATH_CLOSE:
                    if (!figure_open) { delete result_path; return E_INVALIDARG; }
                    figure_open = false;
                    break;
                default:
                    delete result_path;
                    return E_INVALIDARG;
                }
            }
            try {
                result_path->tile_path = std::make_shared<const std::vector<SpdfD2DPathCommand>>(
                    commands, commands + command_count);
                result_path->even_odd = even_odd;
            } catch (const std::bad_alloc&) {
                delete result_path;
                return E_OUTOFMEMORY;
            }
        } else {
            ComPtr<ID2D1PathGeometry> geometry;
            const auto result = build_d2d_path_geometry(commands, command_count, even_odd, &geometry);
            if (FAILED(result)) {
                delete result_path;
                return result;
            }
            result_path->resource = geometry;
            if (dx12_backend_available()) {
                try {
                    result_path->tile_path = std::make_shared<const std::vector<SpdfD2DPathCommand>>(
                        commands, commands + command_count);
                    result_path->even_odd = even_odd;
                } catch (const std::bad_alloc&) { /* D2D can still draw this geometry. */ }
            }
        }
        if ((command_count == 5 || command_count == 6) &&
                commands[0].type == SPDF_D2D_PATH_MOVE &&
                commands[1].type == SPDF_D2D_PATH_LINE &&
                commands[2].type == SPDF_D2D_PATH_LINE &&
                commands[3].type == SPDF_D2D_PATH_LINE &&
                commands[command_count - 1].type == SPDF_D2D_PATH_CLOSE &&
                (command_count == 5 || (commands[4].type == SPDF_D2D_PATH_LINE &&
                    commands[4].points[0] == commands[0].points[0] &&
                    commands[4].points[1] == commands[0].points[1]))) {
            const auto& a = commands[0].points;
            const auto& b = commands[1].points;
            const auto& c = commands[2].points;
            const auto& d = commands[3].points;
            result_path->rectangle = a[0] != c[0] && a[1] != c[1] &&
                ((a[0] == b[0] && b[1] == c[1] && c[0] == d[0] && d[1] == a[1]) ||
                 (a[1] == b[1] && b[0] == c[0] && c[1] == d[1] && d[0] == a[0]));
        }
        if (prepare_fill && result_path->resource) realize_path(result_path);
        *path = result_path;
        return S_OK;
    }

    HRESULT create_geometry_group(
        Path* const* paths,
        const SpdfD2DTransform* transforms,
        std::uint32_t path_count,
        bool even_odd,
        Path** group,
        bool lazy_geometry = false) noexcept {
        if (paths == nullptr || transforms == nullptr ||
                path_count == 0 || group == nullptr) {
            return E_INVALIDARG;
        }
        *group = nullptr;
        auto result_group = new (std::nothrow) Path{this, nullptr, nullptr};
        if (result_group == nullptr) {
            return E_OUTOFMEMORY;
        }
        if (dx12_backend_available()) {
            try {
                bool all_have_path = true;
                std::size_t total_commands = 0;
                for (std::uint32_t index = 0; index < path_count; ++index) {
                    const auto* src = paths[index];
                    if (!src || src->owner != this || !src->tile_path) {
                        all_have_path = false;
                        break;
                    }
                    total_commands += src->tile_path->size();
                    if (total_commands > 524288) {
                        all_have_path = false;
                        break;
                    }
                }
                if (all_have_path) {
                    auto combined = std::make_shared<std::vector<SpdfD2DPathCommand>>();
                    combined->reserve(total_commands);
                    for (std::uint32_t index = 0; index < path_count; ++index) {
                        const auto& m = transforms[index];
                        for (auto cmd : *paths[index]->tile_path) {
                            if (cmd.type != SPDF_D2D_PATH_CLOSE) {
                                const std::size_t count = cmd.type == SPDF_D2D_PATH_CUBIC ? 3 : 1;
                                for (std::size_t pt = 0; pt < count; ++pt) {
                                    const float x = cmd.points[pt * 2];
                                    const float y = cmd.points[pt * 2 + 1];
                                    cmd.points[pt * 2] = m.m11 * x + m.m21 * y + m.dx;
                                    cmd.points[pt * 2 + 1] = m.m12 * x + m.m22 * y + m.dy;
                                }
                            }
                            combined->push_back(cmd);
                        }
                    }
                    result_group->tile_path = std::move(combined);
                    result_group->even_odd = even_odd;
                }
            } catch (const std::bad_alloc&) { /* D2D can still draw this geometry group. */ }
        }
        if (!((lazy_geometry || dx12_only()) && dx12_lazy_d2d() && result_group->tile_path)) {
            std::vector<ComPtr<ID2D1TransformedGeometry>> transformed;
            std::vector<ID2D1Geometry*> geometries;
            transformed.reserve(path_count);
            geometries.reserve(path_count);
            for (std::uint32_t index = 0; index < path_count; ++index) {
                const auto path = paths[index];
                if (path == nullptr || path->owner != this || FAILED(ensure_path_geometry(path))) {
                    delete result_group;
                    return E_INVALIDARG;
                }
                const auto& matrix = transforms[index];
                ComPtr<ID2D1TransformedGeometry> instance;
                const auto d2d_matrix = D2D1::Matrix3x2F(
                    matrix.m11, matrix.m12, matrix.m21, matrix.m22,
                    matrix.dx, matrix.dy);
                const auto result = d2d_factory_->CreateTransformedGeometry(
                    path->resource.Get(),
                    &d2d_matrix,
                    &instance);
                if (FAILED(result)) {
                    delete result_group;
                    return result;
                }
                geometries.push_back(instance.Get());
                transformed.push_back(std::move(instance));
            }
            ComPtr<ID2D1GeometryGroup> geometry_group;
            const auto result = d2d_factory_->CreateGeometryGroup(
                even_odd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING,
                geometries.data(), path_count, &geometry_group);
            if (FAILED(result)) {
                delete result_group;
                return result;
            }
            result_group->resource = geometry_group;
            if (!(hardware_accelerated() && dx12_backend_available())) {
                realize_path(result_group);
            }
        }
        *group = result_group;
        return S_OK;
    }

    HRESULT create_stroke_style(
        std::uint32_t start_cap,
        std::uint32_t dash_cap,
        std::uint32_t end_cap,
        std::uint32_t line_join,
        float miter_limit,
        float dash_offset,
        const float* dashes,
        std::uint32_t dash_count,
        StrokeStyle** stroke_style) noexcept {
        if (stroke_style == nullptr ||
                !std::isfinite(miter_limit) || miter_limit < 1.0f ||
                !std::isfinite(dash_offset) ||
                (dash_count != 0 && dashes == nullptr)) {
            return E_INVALIDARG;
        }
        const auto cap = [](std::uint32_t value, D2D1_CAP_STYLE* result) {
            switch (value) {
            case 0: *result = D2D1_CAP_STYLE_FLAT; return true;
            case 1: *result = D2D1_CAP_STYLE_ROUND; return true;
            case 2: *result = D2D1_CAP_STYLE_SQUARE; return true;
            case 3: *result = D2D1_CAP_STYLE_TRIANGLE; return true;
            default: return false;
            }
        };
        D2D1_CAP_STYLE start{};
        D2D1_CAP_STYLE dash{};
        D2D1_CAP_STYLE end{};
        const bool hairline=(start_cap&0x80000000u)!=0;start_cap&=0x7fffffffu;
        if (!cap(start_cap, &start) || !cap(dash_cap, &dash) ||
                !cap(end_cap, &end)) {
            return E_INVALIDARG;
        }
        D2D1_LINE_JOIN join{};
        switch (line_join) {
        case 0: join = D2D1_LINE_JOIN_MITER; break;
        case 1: join = D2D1_LINE_JOIN_ROUND; break;
        case 2: join = D2D1_LINE_JOIN_BEVEL; break;
        case 3: join = D2D1_LINE_JOIN_MITER_OR_BEVEL; break;
        default: return E_INVALIDARG;
        }
        for (std::uint32_t index = 0; index < dash_count; ++index) {
            if (!std::isfinite(dashes[index]) || dashes[index] < 0.0f) {
                return E_INVALIDARG;
            }
        }
        auto created = new (std::nothrow) StrokeStyle{this, nullptr};
        if (created == nullptr) {
            return E_OUTOFMEMORY;
        }
        D2D1_STROKE_STYLE_PROPERTIES1 properties{};
        properties.startCap = start;
        properties.endCap = end;
        properties.dashCap = dash;
        properties.lineJoin = join;
        properties.miterLimit = miter_limit;
        properties.dashStyle = dash_count == 0
            ? D2D1_DASH_STYLE_SOLID : D2D1_DASH_STYLE_CUSTOM;
        properties.dashOffset = dash_offset;
        properties.transformType = hairline?D2D1_STROKE_TRANSFORM_TYPE_HAIRLINE:D2D1_STROKE_TRANSFORM_TYPE_NORMAL;
        if (dx12_only()) {
            created->stroke.caps_join = start_cap | (end_cap << 2) | (dash_cap << 4) | (line_join << 6);
            created->stroke.miter = miter_limit;
            created->stroke.phase = dash_offset;
        } else {
            const auto factory_hr = ensure_geometry_factory();
            if (FAILED(factory_hr)) { delete created; return factory_hr; }
            const auto result = d2d_factory_->CreateStrokeStyle(
                properties, dashes, dash_count, &created->resource);
            if (FAILED(result)) {
                delete created;
                return result;
            }
        }
        created->hairline = hairline;
        created->has_dashes = dash_count != 0;
        created->dash_offset = dash_offset;
        if (dash_count != 0) {
            try {
                created->dashes = std::make_shared<const std::vector<float>>(dashes, dashes + dash_count);
            } catch (const std::bad_alloc&) {
                delete created;
                return E_OUTOFMEMORY;
            }
        }
        created->stroke.pattern = created->dashes;
        *stroke_style = created;
        return S_OK;
    }

    class PathCaptureSink final : public ID2D1GeometrySink {
    public:
        static constexpr std::size_t MAX_COMMANDS = 524288;
        std::vector<SpdfD2DPathCommand> commands;
        bool overflowed = false;
        bool figure_open = false;
        bool closed = false;
        D2D1_POINT_2F current{};

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
            if (!ppv) return E_POINTER;
            if (riid == __uuidof(IUnknown) || riid == __uuidof(ID2D1SimplifiedGeometrySink) ||
                    riid == __uuidof(ID2D1GeometrySink)) {
                *ppv = static_cast<ID2D1GeometrySink*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() noexcept override { return 1; }
        ULONG STDMETHODCALLTYPE Release() noexcept override { return 1; }
        void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) noexcept override {}
        void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) noexcept override {}
        void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F startPoint, D2D1_FIGURE_BEGIN) noexcept override {
            figure_open = true;
            current = startPoint;
            if (commands.size() >= MAX_COMMANDS) { overflowed = true; return; }
            commands.push_back({SPDF_D2D_PATH_MOVE, {startPoint.x, startPoint.y}});
        }
        void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT32 pointsCount) noexcept override {
            for (UINT32 i = 0; i < pointsCount; ++i) {
                AddLine(points[i]);
                if (overflowed) return;
            }
        }
        void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* beziers, UINT32 beziersCount) noexcept override {
            for (UINT32 i = 0; i < beziersCount; ++i) {
                AddBezier(&beziers[i]);
                if (overflowed) return;
            }
        }
        void STDMETHODCALLTYPE AddLine(D2D1_POINT_2F point) noexcept override {
            current = point;
            if (commands.size() >= MAX_COMMANDS) { overflowed = true; return; }
            commands.push_back({SPDF_D2D_PATH_LINE, {point.x, point.y}});
        }
        void STDMETHODCALLTYPE AddBezier(const D2D1_BEZIER_SEGMENT* bezier) noexcept override {
            if (!bezier) return;
            current = bezier->point3;
            if (commands.size() >= MAX_COMMANDS) { overflowed = true; return; }
            commands.push_back({SPDF_D2D_PATH_CUBIC,
                {bezier->point1.x, bezier->point1.y, bezier->point2.x, bezier->point2.y,
                 bezier->point3.x, bezier->point3.y}});
        }
        void STDMETHODCALLTYPE AddQuadraticBezier(const D2D1_QUADRATIC_BEZIER_SEGMENT* bezier) noexcept override {
            if (!bezier) return;
            D2D1_BEZIER_SEGMENT c{};
            c.point1.x = current.x + (2.0f / 3.0f) * (bezier->point1.x - current.x);
            c.point1.y = current.y + (2.0f / 3.0f) * (bezier->point1.y - current.y);
            c.point2.x = bezier->point2.x + (2.0f / 3.0f) * (bezier->point1.x - bezier->point2.x);
            c.point2.y = bezier->point2.y + (2.0f / 3.0f) * (bezier->point1.y - bezier->point2.y);
            c.point3 = bezier->point2;
            AddBezier(&c);
        }
        void STDMETHODCALLTYPE AddQuadraticBeziers(const D2D1_QUADRATIC_BEZIER_SEGMENT* beziers, UINT32 beziersCount) noexcept override {
            for (UINT32 i = 0; i < beziersCount; ++i) {
                AddQuadraticBezier(&beziers[i]);
                if (overflowed) return;
            }
        }
        void STDMETHODCALLTYPE AddArc(const D2D1_ARC_SEGMENT* arc) noexcept override {
            (void)arc;
            overflowed = true;
        }
        void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END figureEnd) noexcept override {
            figure_open = false;
            if (figureEnd == D2D1_FIGURE_END_CLOSED) {
                if (commands.size() >= MAX_COMMANDS) { overflowed = true; return; }
                commands.push_back({SPDF_D2D_PATH_CLOSE, {}});
            }
        }
        HRESULT STDMETHODCALLTYPE Close() noexcept override {
            closed = true;
            return S_OK;
        }
    };

    HRESULT create_stroked_path(
        Path* path,
        float width,
        StrokeStyle* stroke_style,
        Path** stroked_path) noexcept {
        if (dx12_only()) {
            if (!path || path->owner != this || !path->tile_path || !stroked_path ||
                    !std::isfinite(width) || width <= 0 || (stroke_style && stroke_style->owner != this))
                return E_INVALIDARG;
            auto out = new (std::nothrow) Path{this, nullptr, nullptr};
            if (!out) return E_OUTOFMEMORY;
            out->tile_path = path->tile_path;
            if (stroke_style) out->stroke = stroke_style->stroke;
            out->stroke.width = width;
            *stroked_path = out;
            return S_OK;
        }
        if (path == nullptr || path->owner != this ||
                FAILED(ensure_path_geometry(path)) || width < 0.0f || stroked_path == nullptr ||
                (stroke_style != nullptr &&
                 (stroke_style->owner != this || !stroke_style->resource))) {
            return E_INVALIDARG;
        }
        *stroked_path = nullptr;
        auto created = new (std::nothrow) Path{this, nullptr, nullptr};
        if (created == nullptr) {
            return E_OUTOFMEMORY;
        }
        if (dx12_lazy_d2d() && width > 0.0f && (!stroke_style || !stroke_style->hairline)) {
            try {
                PathCaptureSink capture;
                const HRESULT whr = path->resource->Widen(
                    width,
                    stroke_style == nullptr ? nullptr : stroke_style->resource.Get(),
                    nullptr,
                    0.05f,
                    &capture);
                if (SUCCEEDED(whr) && SUCCEEDED(capture.Close()) &&
                        !capture.figure_open && !capture.overflowed && !capture.commands.empty()) {
                    created->tile_path = std::make_shared<const std::vector<SpdfD2DPathCommand>>(
                        std::move(capture.commands));
                    created->even_odd = false;
                    *stroked_path = created;
                    return S_OK;
                }
            } catch (const std::bad_alloc&) {
                delete created;
                return E_OUTOFMEMORY;
            }
        }
        ComPtr<ID2D1PathGeometry> geometry;
        auto result = d2d_factory_->CreatePathGeometry(&geometry);
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(result)) {
            result = geometry->Open(&sink);
        }
        if (SUCCEEDED(result)) {
            result = path->resource->Widen(
                width,
                stroke_style == nullptr ? nullptr : stroke_style->resource.Get(),
                nullptr,
                sink.Get());
        }
        if (SUCCEEDED(result)) {
            result = sink->Close();
        }
        if (FAILED(result)) {
            delete created;
            return result;
        }
        created->resource = geometry;
        if (!(hardware_accelerated() && dx12_backend_available())) {
            realize_path(created);
        }
        *stroked_path = created;
        return S_OK;
    }

    HRESULT push_clip_path(Path* path) noexcept {
        if (!drawing_ || path == nullptr || path->owner != this ||
                FAILED(ensure_path_geometry(path))) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        const auto parameters = D2D1::LayerParameters1(
            D2D1::InfiniteRect(),
            path->resource.Get(),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
            D2D1::Matrix3x2F::Identity(),
            1.0f,
            nullptr,
            D2D1_LAYER_OPTIONS1_NONE);
        d2d_context_->PushLayer(parameters, nullptr);
        ++layer_depth_;
        layer_brushes_.emplace_back();
        return S_OK;
    }

    HRESULT push_axis_aligned_clip(
        float left, float top, float right, float bottom) noexcept {
        if (!drawing_ || !std::isfinite(left) || !std::isfinite(top) ||
                !std::isfinite(right) || !std::isfinite(bottom) ||
                right <= left || bottom <= top) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        d2d_context_->PushAxisAlignedClip(
            D2D1::RectF(left, top, right, bottom),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        ++axis_clip_depth_;
        return S_OK;
    }

    HRESULT pop_axis_aligned_clip() noexcept {
        if (!drawing_ || axis_clip_depth_ == 0 || !d2d_context_) return E_UNEXPECTED;
        d2d_context_->PopAxisAlignedClip();
        --axis_clip_depth_;
        return S_OK;
    }

    HRESULT pop_clip() noexcept {
        return pop_layer();
    }

    HRESULT push_opacity_layer(float opacity) noexcept {
        if (!drawing_ || !std::isfinite(opacity) || opacity < 0.0f ||
                opacity > 1.0f) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        const auto parameters = D2D1::LayerParameters1(
            D2D1::InfiniteRect(),
            nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
            D2D1::Matrix3x2F::Identity(),
            opacity,
            nullptr,
            D2D1_LAYER_OPTIONS1_NONE);
        d2d_context_->PushLayer(parameters, nullptr);
        ++layer_depth_;
        layer_brushes_.emplace_back();
        return S_OK;
    }

    HRESULT begin_mask(
        float left,
        float top,
        float right,
        float bottom,
        bool luminosity,
        std::uint32_t background_argb) noexcept {
        if (!drawing_ || !std::isfinite(left) || !std::isfinite(top) ||
                !std::isfinite(right) || !std::isfinite(bottom) ||
                right <= left || bottom <= top) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        MaskCapture capture;
        capture.luminosity = luminosity;
        capture.layer_depth = layer_depth_;
        d2d_context_->GetTarget(&capture.previous_target);
        auto result = d2d_context_->CreateCommandList(&capture.commands);
        if (FAILED(result)) {
            return result;
        }
        d2d_context_->SetTarget(capture.commands.Get());
        mask_captures_.push_back(capture);
        if (luminosity || ((background_argb >> 24) & 0xff) != 0) {
            ComPtr<ID2D1SolidColorBrush> brush;
            result = create_brush(background_argb, &brush);
            if (FAILED(result)) {
                d2d_context_->SetTarget(capture.previous_target.Get());
                mask_captures_.pop_back();
                return result;
            }
            d2d_context_->FillRectangle(
                D2D1::RectF(left, top, right, bottom), brush.Get());
        }
        return S_OK;
    }

    HRESULT apply_alpha_transfer(
        ID2D1Image* source,
        const float* transfer,
        std::uint32_t transfer_count,
        ComPtr<ID2D1Effect>& transfer_effect,
        ComPtr<ID2D1Image>& output) noexcept {
        if (source == nullptr) return E_INVALIDARG;
        output = source;
        if (transfer_count == 0) return S_OK;
        if (transfer == nullptr || transfer_count < 2) return E_INVALIDARG;
        auto result = d2d_context_->CreateEffect(CLSID_D2D1TableTransfer, &transfer_effect);
        if (FAILED(result)) return result;
        transfer_effect->SetInput(0, source);
        if (SUCCEEDED(result)) result = transfer_effect->SetValue(
            D2D1_TABLETRANSFER_PROP_RED_DISABLE, TRUE);
        if (SUCCEEDED(result)) result = transfer_effect->SetValue(
            D2D1_TABLETRANSFER_PROP_GREEN_DISABLE, TRUE);
        if (SUCCEEDED(result)) result = transfer_effect->SetValue(
            D2D1_TABLETRANSFER_PROP_BLUE_DISABLE, TRUE);
        if (SUCCEEDED(result)) result = transfer_effect->SetValue(
            D2D1_TABLETRANSFER_PROP_ALPHA_DISABLE, FALSE);
        if (SUCCEEDED(result)) result = transfer_effect->SetValue(
            D2D1_TABLETRANSFER_PROP_ALPHA_TABLE,
            reinterpret_cast<const BYTE*>(transfer),
            transfer_count * sizeof(float));
        if (SUCCEEDED(result)) result = transfer_effect->SetValue(
            D2D1_TABLETRANSFER_PROP_CLAMP_OUTPUT, TRUE);
        if (SUCCEEDED(result)) transfer_effect->GetOutput(&output);
        return result;
    }

    HRESULT end_mask(
        const float* alpha_transfer = nullptr,
        std::uint32_t transfer_count = 0) noexcept {
        if (!drawing_ || mask_captures_.empty()) {
            return E_UNEXPECTED;
        }
        auto capture = mask_captures_.back();
        mask_captures_.pop_back();
        if (layer_depth_ != capture.layer_depth) {
            d2d_context_->SetTarget(capture.previous_target.Get());
            return E_UNEXPECTED;
        }
        d2d_context_->SetTarget(capture.previous_target.Get());
        auto result = capture.commands->Close();
        if (FAILED(result)) {
            return result;
        }
        ComPtr<ID2D1Image> image = capture.commands;
        ComPtr<ID2D1Effect> luminance, transfer_effect;
        if (capture.luminosity) {
            result = d2d_context_->CreateEffect(
                CLSID_D2D1LuminanceToAlpha, &luminance);
            if (FAILED(result)) {
                return result;
            }
            luminance->SetInput(0, capture.commands.Get());
            luminance->GetOutput(&image);
        }
        result = apply_alpha_transfer(
            image.Get(), alpha_transfer, transfer_count, transfer_effect, image);
        if (FAILED(result)) return result;
        D2D1_RECT_F bounds{};
        result = d2d_context_->GetImageLocalBounds(image.Get(), &bounds);
        if (FAILED(result) || bounds.right <= bounds.left ||
                bounds.bottom <= bounds.top) {
            return FAILED(result) ? result : E_INVALIDARG;
        }
        ComPtr<ID2D1ImageBrush> brush;
        const auto brush_properties = D2D1::BrushProperties(
            1.0f,
            D2D1::Matrix3x2F::Translation(bounds.left, bounds.top));
        result = d2d_context_->CreateImageBrush(
            image.Get(),
            D2D1::ImageBrushProperties(
                bounds, D2D1_EXTEND_MODE_CLAMP,
                D2D1_EXTEND_MODE_CLAMP,
                D2D1_INTERPOLATION_MODE_LINEAR),
            brush_properties,
            &brush);
        if (FAILED(result)) {
            return result;
        }
        const auto parameters = D2D1::LayerParameters1(
            D2D1::InfiniteRect(),
            nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
            D2D1::Matrix3x2F::Identity(),
            1.0f,
            brush.Get(),
            D2D1_LAYER_OPTIONS1_NONE);
        d2d_context_->PushLayer(parameters, nullptr);
        ++layer_depth_;
        layer_brushes_.push_back(brush);
        return S_OK;
    }

    HRESULT pop_layer() noexcept {
        if (!drawing_ || layer_depth_ == 0) {
            return E_UNEXPECTED;
        }
        d2d_context_->PopLayer();
        --layer_depth_;
        if (!layer_brushes_.empty()) {
            layer_brushes_.pop_back();
        }
        return S_OK;
    }

    HRESULT begin_composite_group(
        std::uint32_t mode, float opacity, Path* clip = nullptr,
        bool mask_build = false, bool knockout = false,
        const D2D1_RECT_F* capture_bounds = nullptr,
        bool nonisolated = false, bool isolated_clip = false) noexcept {
        // No implicit layer may cross a target switch. The scene validator
        // rejects these combinations before any page drawing starts.
        if (!drawing_ || layer_depth_ != 0 || axis_clip_depth_ != 0 ||
                !mask_captures_.empty() ||
                mode > 15 || !std::isfinite(opacity) || opacity < 0 || opacity > 1 ||
                (isolated_clip && (clip == nullptr || mode != 0 || mask_build || knockout || nonisolated)) ||
                (nonisolated && (knockout || mask_build || clip != nullptr || (mode!=0&&pending_coverage_.empty()))) ||
                (clip != nullptr && (clip->owner != this || FAILED(ensure_path_geometry(clip))))) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        CompositeCapture capture;
        if (refining() && nonisolated && mode == 0 && opacity == 1.0f &&
                d2d_context_->GetPrimitiveBlend() == D2D1_PRIMITIVE_BLEND_SOURCE_OVER &&
                std::none_of(composite_captures_.begin(), composite_captures_.end(),
                    [](const CompositeCapture& parent) { return parent.building_mask; })) {
            // This group draws normally into its own copy of the backdrop and
            // replaces that backdrop in full. Draw into the active target instead.
            capture.passthrough = true;
            capture.nonisolated = true;
            d2d_context_->GetTransform(&capture.previous_transform);
            composite_captures_.push_back(std::move(capture));
            return S_OK;
        }
        ComPtr<ID2D1Image> current;
        d2d_context_->GetTarget(&current);
        auto result = current.As(&capture.previous);
        if (FAILED(result)) return result;
        auto size = capture.previous->GetPixelSize();
        d2d_context_->GetTransform(&capture.previous_transform);
        if ((mask_build && capture_bounds != nullptr) || clip != nullptr) {
            const auto& matrix = capture.previous_transform;
            const auto transform_point = [&](float x, float y) {
                return D2D1::Point2F(
                    x * matrix._11 + y * matrix._21 + matrix._31,
                    x * matrix._12 + y * matrix._22 + matrix._32);
            };
            D2D1_RECT_F device_bounds{};
            if (clip != nullptr) {
                result = clip->resource->GetBounds(&matrix, &device_bounds);
                if (FAILED(result)) return result;
                const auto dip_size = capture.previous->GetSize();
                const auto guard = 2.0f * 96.0f / dpi_;
                const bool axis_aligned = (matrix._12 == 0 && matrix._21 == 0) ||
                    (matrix._11 == 0 && matrix._22 == 0);
                if (!isolated_clip && clip->rectangle && axis_aligned &&
                        device_bounds.left <= -guard && device_bounds.top <= -guard &&
                        device_bounds.right >= dip_size.width + guard &&
                        device_bounds.bottom >= dip_size.height + guard) {
                    // This exact rectangle cannot clip any target pixel, even
                    // at its AA border. Keep the scope's compositing state but
                    // omit its capture, mask, backdrop copies and closing effect.
                    capture.passthrough = true;
                    capture.previous_blend = d2d_context_->GetPrimitiveBlend();
                    composite_captures_.push_back(capture);
                    d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
                    return S_OK;
                }
            } else {
                const D2D1_POINT_2F corners[] = {
                    transform_point(capture_bounds->left, capture_bounds->top),
                    transform_point(capture_bounds->right, capture_bounds->top),
                    transform_point(capture_bounds->left, capture_bounds->bottom),
                    transform_point(capture_bounds->right, capture_bounds->bottom),
                };
                device_bounds = D2D1::RectF(
                    corners[0].x, corners[0].y, corners[0].x, corners[0].y);
                for (const auto& point : corners) {
                    device_bounds.left = (std::min)(device_bounds.left, point.x);
                    device_bounds.top = (std::min)(device_bounds.top, point.y);
                    device_bounds.right = (std::max)(device_bounds.right, point.x);
                    device_bounds.bottom = (std::max)(device_bounds.bottom, point.y);
                }
            }
            const auto left = device_bounds.left;
            const auto top = device_bounds.top;
            const auto right = device_bounds.right;
            const auto bottom = device_bounds.bottom;
            const auto dip_size = capture.previous->GetSize();
            if (dip_size.width <= 0 || dip_size.height <= 0) return E_INVALIDARG;
            if (!std::isfinite(left) || !std::isfinite(top) ||
                    !std::isfinite(right) || !std::isfinite(bottom)) {
                device_bounds = D2D1::RectF(
                    0, 0, dip_size.width, dip_size.height);
            }
            const auto scale_x = static_cast<float>(size.width) / dip_size.width;
            const auto scale_y = static_cast<float>(size.height) / dip_size.height;
            auto pixel_left = (std::max)(
                0, static_cast<int>(std::floor(device_bounds.left * scale_x)) - 1);
            auto pixel_top = (std::max)(
                0, static_cast<int>(std::floor(device_bounds.top * scale_y)) - 1);
            auto pixel_right = (std::min)(
                static_cast<int>(size.width),
                static_cast<int>(std::ceil(device_bounds.right * scale_x)) + 1);
            auto pixel_bottom = (std::min)(
                static_cast<int>(size.height),
                static_cast<int>(std::ceil(device_bounds.bottom * scale_y)) + 1);
            if (pixel_right <= pixel_left) {
                pixel_left = device_bounds.left >= dip_size.width
                    ? static_cast<int>(size.width) - 1 : 0;
                pixel_right = pixel_left + 1;
            }
            if (pixel_bottom <= pixel_top) {
                pixel_top = device_bounds.top >= dip_size.height
                    ? static_cast<int>(size.height) - 1 : 0;
                pixel_bottom = pixel_top + 1;
            }
            capture.source_origin = D2D1::Point2U(
                static_cast<UINT32>(pixel_left), static_cast<UINT32>(pixel_top));
            capture.destination_origin = D2D1::Point2F(
                static_cast<float>(pixel_left) / scale_x,
                static_cast<float>(pixel_top) / scale_y);
            size = D2D1::SizeU(
                static_cast<UINT32>(pixel_right - pixel_left),
                static_cast<UINT32>(pixel_bottom - pixel_top));
            capture.cropped = true;
        }
        // General clip groups retain the mask route: direct coverage changes
        // edge pixels on some D2D implementations. The isolated clip path
        // above remains eligible for its separately validated fusion.
        capture.bytes = static_cast<std::uint64_t>(size.width) * size.height * 4 *
            (mask_build ? 4 : (isolated_clip ? 1 : (clip == nullptr ? 2 : 3)));
        if(nonisolated&&mode!=0){capture.mask_input=pending_coverage_.back();pending_coverage_.pop_back();
            const auto pixels=capture.mask_input->GetPixelSize();const auto bytes=std::uint64_t(pixels.width)*pixels.height*4;
            composite_bytes_-=bytes;capture.bytes+=bytes;}
        const auto budget = (std::max)(256ULL * 1024 * 1024, scene_cache_budget());
        if (composite_bytes_ + capture.bytes + storage_bytes_ > budget) {
            // Optional resident storage must not turn a frame that fits the
            // original capture budget into an allocation failure. Live captures
            // keep their own references; unneeded slots can be dropped here.
            for(auto& slot:storage_) { slot.bitmap.Reset(); slot.in_use=true; }
            storage_bytes_=0;
        }
        if (capture.bytes == 0 || composite_bytes_ + capture.bytes > budget) {
            return E_OUTOFMEMORY;
        }
        trim_scratch((std::min)(scratch_limit(), budget - composite_bytes_ - capture.bytes));
        capture.pooled = mode != 0 || clip != nullptr || mask_build || nonisolated;
        const auto properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                             D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_, dpi_);
        result = capture.pooled ? borrow_scratch(size, D2D1_BITMAP_OPTIONS_TARGET, capture.source, !isolated_clip)
            : d2d_context_->CreateBitmap(size, nullptr, 0, properties, &capture.source);
        if (FAILED(result)) return result;
        if (nonisolated) {
            if (mode != 0 || (opacity > 0 && opacity < 1)) {
                result = save_backdrop(capture, capture.source->GetPixelSize());
            } else {
                result = copy_composite_pixels(capture.source.Get(), capture.previous.Get());
            }
            if (FAILED(result)) return result;
        }
        if (isolated_clip) {
            capture.clip_geometry = clip->resource;
            capture.clip_transform = capture.previous_transform;
            // Submit previous users before clearing a pooled source bitmap.
            result = d2d_context_->Flush();
            if (FAILED(result)) return result;
        } else if (clip != nullptr) {
            result = borrow_scratch(size, D2D1_BITMAP_OPTIONS_TARGET, capture.mask);
            ComPtr<ID2D1SolidColorBrush> white;
            if (SUCCEEDED(result)) result = create_brush(0xffffffff, &white);
            if (FAILED(result)) return result;
            // The parent is untouched during this clip. Initialize the source
            // directly and sample the original again only when the clip closes.
            if (queue_backdrop(capture.source->GetPixelSize())) {
                draw_backdrop(capture.source.Get(), capture.previous.Get(), capture.source_origin);
            } else {
                result = save_backdrop(capture, capture.source->GetPixelSize());
            }
            if (SUCCEEDED(result)) {
                d2d_context_->SetTarget(capture.mask.Get());
                d2d_context_->Clear(D2D1::ColorF(0, 0, 0, 0));
                if (capture.cropped) {
                    auto adjusted = capture.previous_transform;
                    adjusted._31 -= capture.destination_origin.x;
                    adjusted._32 -= capture.destination_origin.y;
                    d2d_context_->SetTransform(adjusted);
                }
                // Use the same coverage rasterizer as ordinary clip layers.
                // Filled geometry realizations have different fractional-edge AA.
                const auto parameters = D2D1::LayerParameters1(
                    D2D1::InfiniteRect(), clip->resource.Get(),
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                    D2D1::Matrix3x2F::Identity(), 1.0f, nullptr,
                    D2D1_LAYER_OPTIONS1_NONE);
                d2d_context_->PushLayer(parameters, nullptr);
                D2D1_MATRIX_3X2_F clip_transform;
                d2d_context_->GetTransform(&clip_transform);
                d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
                const auto dip_size = capture.mask->GetSize();
                d2d_context_->FillRectangle(
                    D2D1::RectF(0, 0, dip_size.width, dip_size.height), white.Get());
                d2d_context_->PopLayer();
                d2d_context_->SetTransform(clip_transform);
            }
            d2d_context_->SetTarget(capture.previous.Get());
            d2d_context_->SetTransform(capture.previous_transform);
            if (FAILED(result)) return result;
        }
        capture.isolated_clip = isolated_clip;
        capture.mode = mode;
        capture.opacity = opacity;
        capture.building_mask = mask_build;
        capture.knockout = knockout;
        capture.nonisolated = nonisolated;
        capture.previous_blend = d2d_context_->GetPrimitiveBlend();
        composite_bytes_ += capture.bytes;
        composite_captures_.push_back(capture);
        d2d_context_->SetTarget(capture.source.Get());
        if (capture.saved_backdrop) initialize_from_backdrop(capture.saved_backdrop.Get());
        if (capture.cropped) {
            auto adjusted = capture.previous_transform;
            adjusted._31 -= capture.destination_origin.x;
            adjusted._32 -= capture.destination_origin.y;
            d2d_context_->SetTransform(adjusted);
        }
        if ((clip == nullptr || isolated_clip) && !nonisolated) d2d_context_->Clear(D2D1::ColorF(0, 0, 0, 0));
        // Offscreen captures have their own compositing state. Inheriting COPY
        // here makes nested bitmaps erase earlier content in the capture.
        // The parent's state is restored when this capture closes.
        d2d_context_->SetPrimitiveBlend(knockout
            ? D2D1_PRIMITIVE_BLEND_COPY : D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        return S_OK;
    }

    HRESULT set_luminosity_lut(
        const unsigned char* data, std::uint32_t size, std::uint32_t edge) noexcept {
        if (data == nullptr || edge < 2 || edge > 65 ||
                size != edge * edge * edge * 4) return E_INVALIDARG;
        try {
            const auto n = static_cast<std::size_t>(edge) * edge * edge;
            auto gray = std::make_shared<std::vector<std::uint8_t>>(n);
            auto rgba = std::make_shared<std::vector<std::uint8_t>>(data, data + size);
            for (std::size_t i = 0; i < n; ++i) {
                (*gray)[i] = data[i * 4];
            }
            luminosity_lut_gray_ = std::move(gray);
            luminosity_lut_rgba_ = std::move(rgba);
            luminosity_lut_edge_ = edge;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
        if (!d2d_context_) {
            luminosity_lut_.Reset();
            return dx12_native_ ? S_OK : E_UNEXPECTED;
        }
        ComPtr<ID2D1DeviceContext2> context;
        auto result = d2d_context_.As(&context);
        if (FAILED(result)) return result;
        const std::uint32_t extents[] = {edge, edge, edge};
        const std::uint32_t strides[] = {edge * 4, edge * edge * 4};
        ComPtr<ID2D1LookupTable3D> table;
        result = context->CreateLookupTable3D(D2D1_BUFFER_PRECISION_8BPC_UNORM,
            extents, data, size, strides, &table);
        if (SUCCEEDED(result)) {
            luminosity_lut_ = table;
        }
        return result;
    }

    HRESULT begin_composite_mask(
        float left, float top, float right, float bottom, bool luminosity,
        std::uint32_t background_argb) noexcept {
        if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) ||
                !std::isfinite(bottom) || right <= left || bottom <= top) return E_INVALIDARG;
        const auto area = D2D1::RectF(left, top, right, bottom);
        auto result = begin_composite_group(
            0, 1.0f, nullptr, true, false, &area);
        if (FAILED(result)) return result;
        auto& capture = composite_captures_.back();
        capture.luminosity = luminosity;
        capture.mask_area = area;
        d2d_context_->GetTransform(&capture.mask_transform);
        if (luminosity || ((background_argb >> 24) & 0xff) != 0) {
            result = fill_rect(left, top, right, bottom, background_argb);
        }
        return result;
    }

    HRESULT end_composite_mask(
        const float* alpha_transfer = nullptr,
        std::uint32_t transfer_count = 0) noexcept {
        if (!drawing_ || composite_captures_.empty() || layer_depth_ != 0 ||
                !mask_captures_.empty() || !composite_captures_.back().building_mask) {
            return E_UNEXPECTED;
        }
        auto& capture = composite_captures_.back();
        ComPtr<ID2D1Bitmap1> coverage, content;
        auto result = borrow_scratch(capture.source->GetPixelSize(), D2D1_BITMAP_OPTIONS_TARGET, coverage);
        if (SUCCEEDED(result)) result = borrow_scratch(
            capture.source->GetPixelSize(), D2D1_BITMAP_OPTIONS_TARGET, content);
        ComPtr<ID2D1RectangleGeometry> area;
        if (SUCCEEDED(result)) result = d2d_factory_->CreateRectangleGeometry(
            capture.mask_area, &area);
        ComPtr<ID2D1Image> mask_image = capture.source;
        ComPtr<ID2D1Effect> luminance, color_conversion, transfer_effect;
        if (SUCCEEDED(result) && capture.luminosity) {
            ensure_luminosity_lut();
            if (!luminosity_lut_) return E_UNEXPECTED;
            result = d2d_context_->CreateEffect(CLSID_D2D1LookupTable3D, &color_conversion);
            if (SUCCEEDED(result)) {
                color_conversion->SetInput(0, capture.source.Get());
                result = color_conversion->SetValue(D2D1_LOOKUPTABLE3D_PROP_LUT,
                                                    luminosity_lut_.Get());
            }
            if (SUCCEEDED(result)) result = color_conversion->SetValue(
                D2D1_LOOKUPTABLE3D_PROP_ALPHA_MODE, D2D1_ALPHA_MODE_PREMULTIPLIED);
            if (SUCCEEDED(result)) result = d2d_context_->CreateEffect(
                CLSID_D2D1LuminanceToAlpha, &luminance);
            if (SUCCEEDED(result)) {
                luminance->SetInputEffect(0, color_conversion.Get());
                luminance->GetOutput(&mask_image);
            }
        }
        if (SUCCEEDED(result)) result = apply_alpha_transfer(
            mask_image.Get(), alpha_transfer, transfer_count,
            transfer_effect, mask_image);
        if (FAILED(result)) return result;
        if (queue_backdrop(content->GetPixelSize())) {
            draw_backdrop(content.Get(), capture.previous.Get(), capture.source_origin);
        } else {
            result = save_backdrop(capture, content->GetPixelSize());
        }
        if (FAILED(result)) {
            d2d_context_->SetTarget(capture.source.Get());
            return result;
        }
        D2D1_MATRIX_3X2_F transform;
        d2d_context_->GetTransform(&transform);
        d2d_context_->SetTarget(coverage.Get());
        d2d_context_->Clear(D2D1::ColorF(0, 0, 0, 0));
        d2d_context_->SetTransform(capture.mask_transform);
        const auto parameters = D2D1::LayerParameters1(
            D2D1::InfiniteRect(), area.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
            D2D1::Matrix3x2F::Identity(), 1.0f, nullptr, D2D1_LAYER_OPTIONS1_NONE);
        d2d_context_->PushLayer(parameters, nullptr);
        d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
        d2d_context_->DrawImage(mask_image.Get(), D2D1::Point2F(0, 0),
            D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
        d2d_context_->PopLayer();
        d2d_context_->SetTransform(transform);
        // Reuse the same stack entry for the applied mask scope. Children now
        // see the backdrop; clip-pop applies the finished coverage exactly once.
        // Keep the raw mask until clip-pop queues its consumption, instead of
        // flushing this partial batch just to recycle its bitmap early. The
        // four-bitmap mask reservation already includes this input's lifetime.
        capture.mask_input = capture.source;
        capture.mask = coverage;
        capture.source = content;
        capture.building_mask = false;
        d2d_context_->SetTarget(content.Get());
        if (capture.saved_backdrop) initialize_from_backdrop(capture.saved_backdrop.Get());
        return S_OK;
    }

    HRESULT end_composite_group(bool clip = false) noexcept {
        if (!drawing_ || composite_captures_.empty() || layer_depth_ != 0 ||
                !mask_captures_.empty() ||
                composite_captures_.back().building_mask ||
                ((composite_captures_.back().mask != nullptr ||
                  composite_captures_.back().clip_geometry != nullptr ||
                  (composite_captures_.back().passthrough &&
                   !composite_captures_.back().nonisolated)) &&
                 !composite_captures_.back().isolated_clip) != clip) return E_UNEXPECTED;
        auto capture = composite_captures_.back();
        composite_captures_.pop_back();
        composite_bytes_ -= capture.bytes;
        if (capture.passthrough) {
            d2d_context_->SetPrimitiveBlend(capture.previous_blend);
            d2d_context_->SetTransform(capture.previous_transform);
            return S_OK;
        }
        // SetTarget orders draws on this context, including later overwrites
        // of pooled inputs. Keep explicit submission at CopyFromBitmap/readback
        // boundaries and EndDraw, rather than at every nested scope.
        auto result = S_OK;
        d2d_context_->SetPrimitiveBlend(capture.previous_blend);
        d2d_context_->SetTarget(capture.previous.Get());
        d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
        if (capture.clip_geometry) {
            // Geometry coverage controls how much of the destination gets
            // replaced. A source initialized from the backdrop uses COPY so
            // translucent pixels in that backdrop are not counted twice.
            auto inverse = *D2D1::Matrix3x2F::ReinterpretBaseType(&capture.clip_transform);
            if (!inverse.Invert()) return E_INVALIDARG;
            ComPtr<ID2D1BitmapBrush1> brush;
            result = d2d_context_->CreateBitmapBrush(capture.source.Get(),
                D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                    D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR),
                D2D1::BrushProperties(capture.isolated_clip ? capture.opacity : 1.0f,
                    D2D1::Matrix3x2F::Translation(capture.destination_origin.x,
                                                capture.destination_origin.y) * inverse), &brush);
            if (SUCCEEDED(result)) {
                d2d_context_->SetTransform(capture.clip_transform);
                if (!capture.isolated_clip)
                    d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
                d2d_context_->FillGeometry(capture.clip_geometry.Get(), brush.Get());
                if (!capture.isolated_clip)
                    d2d_context_->SetPrimitiveBlend(capture.previous_blend);
            }
            d2d_context_->SetTransform(capture.previous_transform);
            if (SUCCEEDED(result)) recycle_capture(capture, nullptr);
            return result;
        }
        if (capture.nonisolated && capture.mode==0 && (capture.opacity == 0 || capture.opacity == 1)) {
            // Endpoint interpolation needs neither a backdrop snapshot nor an
            // ArithmeticComposite effect. The source already has the backdrop.
            if (capture.opacity == 1) {
                d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
                d2d_context_->DrawBitmap(capture.source.Get(), nullptr, 1.0f,
                    D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
                d2d_context_->SetPrimitiveBlend(capture.previous_blend);
            }
            d2d_context_->SetTransform(capture.previous_transform);
            if (SUCCEEDED(result)) recycle_capture(capture, nullptr);
            return result;
        }
        // Blend the isolated source directly into the active destination.
        if (!clip && !capture.nonisolated && capture.mode != 0 &&
                d2d_context6_) {
            ComPtr<ID2D1Image> input = capture.source;
            result = apply_group_opacity(capture.opacity, input);
            if (FAILED(result)) {
                d2d_context_->SetTransform(capture.previous_transform);
                return result;
            }
            d2d_context6_->BlendImage(input.Get(), pdf_blend_modes[capture.mode],
                nullptr, nullptr, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            d2d_context_->SetTransform(capture.previous_transform);
            recycle_capture(capture, nullptr);
            return S_OK;
        }
        if (capture.mode == 0 && !clip && !capture.nonisolated) {
            d2d_context_->DrawBitmap(capture.source.Get(), nullptr,
                capture.opacity, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        } else {
            auto backdrop = capture.saved_backdrop;
            if (!backdrop) {
                const auto size = capture.source->GetPixelSize();
                result = borrow_scratch(size, queue_backdrop(size) ?
                    D2D1_BITMAP_OPTIONS_TARGET : D2D1_BITMAP_OPTIONS_NONE, backdrop);
                if (SUCCEEDED(result)) {
                    result = copy_composite_pixels(backdrop.Get(), capture.previous.Get(),
                                                   capture.source_origin);
                }
            }
            if (capture.nonisolated&&capture.mode==0) {
                // Normal non-isolated group: its source already contains the
                // backdrop. Apply group opacity once to the premultiplied
                // difference, not source-over (which would count it twice).
                ComPtr<ID2D1Effect> interpolate;
                if (SUCCEEDED(result)) result = d2d_context_->CreateEffect(
                    CLSID_D2D1ArithmeticComposite, &interpolate);
                if (SUCCEEDED(result)) {
                    interpolate->SetInput(0, backdrop.Get());
                    interpolate->SetInput(1, capture.source.Get());
                    result = interpolate->SetValue(
                        D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS,
                        D2D1::Vector4F(0, 1.0f - capture.opacity, capture.opacity, 0));
                }
                if (SUCCEEDED(result)) {
                    d2d_context_->DrawImage(interpolate.Get(), D2D1::Point2F(0, 0),
                        D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                        D2D1_COMPOSITE_MODE_SOURCE_COPY);
                }
                d2d_context_->SetTransform(capture.previous_transform);
                if (SUCCEEDED(result)) recycle_capture(capture, backdrop);
                return result;
            }
            if (clip) {
                // premultiplied output = result * mask + backdrop * (1 - mask).
                // SOURCE_COPY preserves translucent alpha and untouched pixels.
                ComPtr<ID2D1Effect> inside, outside, combined;
                if (SUCCEEDED(result) && mask_lerp_available_) {
                    if (worker_context_) combined = std::move(free_mask_effect_);
                    if (combined || SUCCEEDED(d2d_context_->CreateEffect(CLSID_SpdfMaskLerp, &combined))) {
                        combined->SetInput(0, backdrop.Get());
                        combined->SetInput(1, capture.source.Get());
                        combined->SetInput(2, capture.mask.Get());
                    } else {
                        // Older/unsupported devices keep the original graph.
                        mask_lerp_available_ = false;
                    }
                }
                if (SUCCEEDED(result) && !combined) {
                    if (SUCCEEDED(result)) result = d2d_context_->CreateEffect(
                        CLSID_D2D1Composite, &inside);
                    if (SUCCEEDED(result)) result = d2d_context_->CreateEffect(
                        CLSID_D2D1Composite, &outside);
                    if (SUCCEEDED(result)) result = d2d_context_->CreateEffect(
                        CLSID_D2D1Composite, &combined);
                    if (SUCCEEDED(result)) {
                        inside->SetInput(0, capture.mask.Get());
                        inside->SetInput(1, capture.source.Get());
                        result = inside->SetValue(D2D1_COMPOSITE_PROP_MODE,
                                                  D2D1_COMPOSITE_MODE_SOURCE_IN);
                    }
                    if (SUCCEEDED(result)) {
                        outside->SetInput(0, backdrop.Get());
                        outside->SetInput(1, capture.mask.Get());
                        result = outside->SetValue(D2D1_COMPOSITE_PROP_MODE,
                                                   D2D1_COMPOSITE_MODE_DESTINATION_OUT);
                    }
                    if (SUCCEEDED(result)) {
                        combined->SetInputEffect(0, outside.Get());
                        combined->SetInputEffect(1, inside.Get());
                        result = combined->SetValue(D2D1_COMPOSITE_PROP_MODE,
                                                    D2D1_COMPOSITE_MODE_PLUS);
                    }
                }
                if (SUCCEEDED(result)) {
                    if (capture.cropped) {
                        const auto dip_size = capture.source->GetSize();
                        d2d_context_->PushAxisAlignedClip(
                            D2D1::RectF(
                                capture.destination_origin.x,
                                capture.destination_origin.y,
                                capture.destination_origin.x + dip_size.width,
                                capture.destination_origin.y + dip_size.height),
                            D2D1_ANTIALIAS_MODE_ALIASED);
                    }
                    d2d_context_->DrawImage(
                        combined.Get(), capture.destination_origin,
                        D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                        D2D1_COMPOSITE_MODE_SOURCE_COPY);
                    if (worker_context_ && mask_lerp_available_) pending_mask_effect_ = combined;
                    if (capture.cropped) {
                        d2d_context_->PopAxisAlignedClip();
                    }
                }
                d2d_context_->SetTransform(capture.previous_transform);
                if (SUCCEEDED(result)) recycle_capture(capture, backdrop);
                return result;
            }
            ComPtr<ID2D1Effect> blend;
            ComPtr<ID2D1Image> source = capture.source;
            ComPtr<ID2D1Effect> recovered;
            if(SUCCEEDED(result)&&capture.nonisolated&&capture.mode!=0){
                result=d2d_context_->CreateEffect(CLSID_LeafletBackdropSource,&recovered);
                if(SUCCEEDED(result)){recovered->SetInput(0,backdrop.Get());recovered->SetInput(1,capture.source.Get());
                    recovered->SetInput(2,capture.mask_input.Get());recovered->GetOutput(&source);}}
            if (SUCCEEDED(result)) result = apply_group_opacity(capture.opacity, source);
            if (SUCCEEDED(result)) result = d2d_context_->CreateEffect(CLSID_D2D1Blend, &blend);
            if (SUCCEEDED(result)) {
                blend->SetInput(0, backdrop.Get());
                blend->SetInput(1, source.Get());
                result = blend->SetValue(D2D1_BLEND_PROP_MODE, pdf_blend_modes[capture.mode]);
                if (SUCCEEDED(result)) {
                    d2d_context_->DrawImage(blend.Get(), D2D1::Point2F(0, 0),
                        D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                        D2D1_COMPOSITE_MODE_SOURCE_COPY);
                }
            }
            if (SUCCEEDED(result)) recycle_capture(capture, backdrop);
        }
        d2d_context_->SetTransform(capture.previous_transform);
        return result;
    }

    HRESULT begin_coverage_capture() noexcept {return begin_composite_group(0,1.f,nullptr,true);}
    HRESULT end_coverage_capture() noexcept {
        if(composite_captures_.empty()||!composite_captures_.back().building_mask||layer_depth_||!mask_captures_.empty())return E_UNEXPECTED;
        const auto capture=composite_captures_.back();composite_captures_.pop_back();
        const auto pixels=capture.source->GetPixelSize();const auto bytes=std::uint64_t(pixels.width)*pixels.height*4;
        composite_bytes_-=capture.bytes;composite_bytes_+=bytes;pending_coverage_.push_back(capture.source);
        d2d_context_->SetTarget(capture.previous.Get());d2d_context_->SetTransform(capture.previous_transform);
        d2d_context_->SetPrimitiveBlend(capture.previous_blend);return S_OK;
    }

    HRESULT read_pixels(void* pixels, std::size_t size) noexcept {
        // Explicit diagnostic readback only; never called by the display loop.
        if (!drawing_ || pixels == nullptr || layer_depth_ != 0 ||
                !mask_captures_.empty()) return E_INVALIDARG;
        if (dx12_frame_direct()) {
            return compositor_->read_pixels(pixels, size);
        }
        ComPtr<ID2D1Image> current;
        d2d_context_->GetTarget(&current);
        ComPtr<ID2D1Bitmap1> source;
        auto result = current.As(&source);
        if (FAILED(result)) return result;
        const auto dimensions = source->GetPixelSize();
        const auto stride = static_cast<std::size_t>(dimensions.width) * 4;
        if (size < stride * dimensions.height) return E_INVALIDARG;
        ComPtr<ID2D1Bitmap1> readable;
        const auto properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            source->GetPixelFormat(), dpi_, dpi_);
        result = d2d_context_->CreateBitmap(dimensions, nullptr, 0, properties, &readable);
        if (FAILED(result)) return result;
        result = d2d_context_->Flush();
        if (FAILED(result)) return result;
        d2d_context_->SetTarget(nullptr);
        result = readable->CopyFromBitmap(nullptr, source.Get(), nullptr);
        d2d_context_->SetTarget(source.Get());
        if (FAILED(result)) return result;
        D2D1_MAPPED_RECT mapped{};
        result = readable->Map(D2D1_MAP_OPTIONS_READ, &mapped);
        if (FAILED(result)) return result;
        for (std::uint32_t row = 0; row < dimensions.height; ++row) {
            std::memcpy(static_cast<unsigned char*>(pixels) + row * stride,
                        mapped.bits + row * mapped.pitch, stride);
        }
        return readable->Unmap();
    }

    HRESULT fill_rect(
        float left,
        float top,
        float right,
        float bottom,
        std::uint32_t argb) noexcept {
        if (!drawing_ || right <= left || bottom <= top) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct()) {
            return compositor_->draw_solid_rect(
                current_transform_, dpi_, left, top, right, bottom, argb);
        }
        ComPtr<ID2D1SolidColorBrush> brush;
        auto result = create_brush(argb, &brush);
        if (FAILED(result)) {
            return result;
        }
        d2d_context_->FillRectangle(D2D1::RectF(left, top, right, bottom), brush.Get());
        return S_OK;
    }

    HRESULT stroke_rect(
        float left,
        float top,
        float right,
        float bottom,
        std::uint32_t argb,
        float width) noexcept {
        if (!drawing_ || right <= left || bottom <= top || width <= 0.0f) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct()) {
            return compositor_->draw_stroke_rect(
                current_transform_, dpi_, left, top, right, bottom, argb, width);
        }
        ComPtr<ID2D1SolidColorBrush> brush;
        auto result = create_brush(argb, &brush);
        if (FAILED(result)) {
            return result;
        }
        d2d_context_->DrawRectangle(
            D2D1::RectF(left, top, right, bottom), brush.Get(), width);
        return S_OK;
    }

    bool geometry_realization_is_sharp(const SpdfD2DTransform& t) const noexcept {
        // Maximum singular value includes rotations, shear and target DPI.
        // Existing realizations have a 0.05-point flattening tolerance. Use
        // the original geometry when that can exceed half a device pixel.
        const double xx = double(t.m11) * t.m11 + double(t.m12) * t.m12;
        const double yy = double(t.m21) * t.m21 + double(t.m22) * t.m22;
        const double xy = double(t.m11) * t.m21 + double(t.m12) * t.m22;
        const double largest = .5 * (xx + yy + std::sqrt((xx - yy) * (xx - yy) + 4 * xy * xy));
        const double ratio = dpi_ / 96.;
        return largest * ratio * ratio <= 100.;
    }

    HRESULT direct_vector(Path* path, std::uint32_t color, bool stroke,
                          float width, StrokeStyle* style) noexcept {
        if (!drawing_ || !path || path->owner != this || width < 0 ||
            (style && style->owner != this)) return E_INVALIDARG;
        SpdfD2DSceneCommand cmd{};
        cmd.type = stroke ? SPDF_D2D_SCENE_PATH_STROKE : SPDF_D2D_SCENE_PATH_FILL;
        cmd.resource = path;
        cmd.stroke_style = style;
        cmd.values[0] = width;
        cmd.uint_values[0] = color;
        void* scene = nullptr;
        auto hr = spdf_d2d_create_scene(this, &cmd, 1, &scene);
        if (FAILED(hr)) return hr;
        const auto transform = current_transform_;
        hr = spdf_d2d_draw_scene(this, scene, &transform);
        spdf_d2d_destroy_scene(scene);
        return hr;
    }

    HRESULT fill_path(Path* path, std::uint32_t argb) noexcept {
        if (dx12_only()) return direct_vector(path, argb, false, 0, nullptr);
        if (!drawing_ || path == nullptr || path->owner != this ||
                FAILED(ensure_path_geometry(path))) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        if (!path->fill_realization) realize_path(path);
        ComPtr<ID2D1SolidColorBrush> brush;
        auto result = create_brush(argb, &brush);
        if (FAILED(result)) {
            return result;
        }
        D2D1_MATRIX_3X2_F matrix;
        d2d_context_->GetTransform(&matrix);
        const SpdfD2DTransform transform{matrix._11, matrix._12, matrix._21, matrix._22,
                                       matrix._31, matrix._32};
        if (d2d_context1_ && path->fill_realization && geometry_realization_is_sharp(transform)) {
            d2d_context1_->DrawGeometryRealization(
                path->fill_realization.Get(), brush.Get());
        } else {
            d2d_context_->FillGeometry(path->resource.Get(), brush.Get());
        }
        return S_OK;
    }

    HRESULT stroke_path(
        Path* path,
        std::uint32_t argb,
        float width,
        StrokeStyle* stroke_style = nullptr) noexcept {
        if (dx12_only()) return direct_vector(path, argb, true, width, stroke_style);
        if (!drawing_ || path == nullptr || path->owner != this ||
                FAILED(ensure_path_geometry(path)) || width < 0.0f ||
                (stroke_style != nullptr &&
                 (stroke_style->owner != this || !stroke_style->resource))) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        ComPtr<ID2D1SolidColorBrush> brush;
        auto result = create_brush(argb, &brush);
        if (FAILED(result)) {
            return result;
        }
        d2d_context_->DrawGeometry(
            path->resource.Get(), brush.Get(), width,
            stroke_style == nullptr ? nullptr : stroke_style->resource.Get());
        return S_OK;
    }

    HRESULT fill_linear_gradient(
        Path* path,
        float start_x,
        float start_y,
        float end_x,
        float end_y,
        const SpdfD2DGradientStop* stops,
        std::uint32_t stop_count) noexcept {
        if (!drawing_ || path == nullptr || path->owner != this ||
                FAILED(ensure_path_geometry(path))) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        ComPtr<ID2D1LinearGradientBrush> brush;
        auto result = create_linear_gradient_brush(
            start_x, start_y, end_x, end_y, stops, stop_count, &brush);
        if (FAILED(result)) return result;
        return fill_gradient_path(path, brush.Get());
    }

    HRESULT create_linear_gradient_brush(
        float start_x,
        float start_y,
        float end_x,
        float end_y,
        const SpdfD2DGradientStop* stops,
        std::uint32_t stop_count,
        ID2D1LinearGradientBrush** brush) noexcept {
        if (!d2d_context_ || brush == nullptr || !std::isfinite(start_x) ||
                !std::isfinite(start_y) || !std::isfinite(end_x) ||
                !std::isfinite(end_y)) {
            return E_INVALIDARG;
        }
        *brush = nullptr;
        ComPtr<ID2D1GradientStopCollection> collection;
        auto result = create_gradient_stop_collection(
            stops, stop_count, &collection);
        if (FAILED(result)) {
            return result;
        }
        return d2d_context_->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(
                D2D1::Point2F(start_x, start_y),
                D2D1::Point2F(end_x, end_y)),
            collection.Get(),
            brush);
    }

    HRESULT fill_radial_gradient(
        Path* path,
        float center_x,
        float center_y,
        float origin_x,
        float origin_y,
        float radius_x,
        float radius_y,
        const SpdfD2DGradientStop* stops,
        std::uint32_t stop_count) noexcept {
        if (!drawing_ || path == nullptr || path->owner != this ||
                FAILED(ensure_path_geometry(path))) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        ComPtr<ID2D1RadialGradientBrush> brush;
        auto result = create_radial_gradient_brush(
            center_x, center_y, origin_x, origin_y, radius_x, radius_y,
            stops, stop_count, &brush);
        if (FAILED(result)) return result;
        return fill_gradient_path(path, brush.Get());
    }

    HRESULT create_radial_gradient_brush(
        float center_x,
        float center_y,
        float origin_x,
        float origin_y,
        float radius_x,
        float radius_y,
        const SpdfD2DGradientStop* stops,
        std::uint32_t stop_count,
        ID2D1RadialGradientBrush** brush) noexcept {
        if (!d2d_context_ || brush == nullptr || !std::isfinite(center_x) ||
                !std::isfinite(center_y) || !std::isfinite(origin_x) ||
                !std::isfinite(origin_y) || !std::isfinite(radius_x) ||
                !std::isfinite(radius_y) || radius_x <= 0.0f ||
                radius_y <= 0.0f) {
            return E_INVALIDARG;
        }
        *brush = nullptr;
        ComPtr<ID2D1GradientStopCollection> collection;
        auto result = create_gradient_stop_collection(
            stops, stop_count, &collection);
        if (FAILED(result)) {
            return result;
        }
        return d2d_context_->CreateRadialGradientBrush(
            D2D1::RadialGradientBrushProperties(
                D2D1::Point2F(center_x, center_y),
                D2D1::Point2F(origin_x - center_x, origin_y - center_y),
                radius_x,
                radius_y),
            collection.Get(),
            brush);
    }

    HRESULT fill_gradient_path(Path* path, ID2D1Brush* brush) noexcept {
        if (!drawing_ || path == nullptr || path->owner != this ||
                !path->resource || brush == nullptr) {
            return E_INVALIDARG;
        }
        d2d_context_->FillGeometry(path->resource.Get(), brush);
        return S_OK;
    }

    HRESULT draw_bitmap(
        Bitmap* bitmap,
        float left,
        float top,
        float right,
        float bottom,
        float opacity, bool interpolate) noexcept {
        if (!drawing_ || bitmap == nullptr || bitmap->owner != this ||
                (!bitmap->resource && !bitmap->jpeg && !bitmap->image && !bitmap->cpu_bitmap) ||
                right <= left || bottom <= top) {
            return E_INVALIDARG;
        }
        if (dx12_frame_direct() && SUCCEEDED(ensure_bitmap_dx12(bitmap))) {
            return compositor_->draw_texture(
                bitmap->dx12_texture, current_transform_, dpi_,
                left, top, right, bottom, opacity, interpolate);
        }
        if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
        if (FAILED(ensure_bitmap_d2d(bitmap))) return E_INVALIDARG;
        const auto destination = D2D1::RectF(left, top, right, bottom);
        if(bitmap->resource&&bitmap->resource->GetPixelFormat().format==DXGI_FORMAT_A8_UNORM){
            ComPtr<ID2D1SolidColorBrush> white;auto result=create_brush(0xffffffff,&white);if(FAILED(result))return result;
            const auto previous=d2d_context_->GetAntialiasMode();d2d_context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            d2d_context_->FillOpacityMask(bitmap->resource.Get(),white.Get(),&destination,nullptr);
            d2d_context_->SetAntialiasMode(previous);return S_OK;
        }
        if(bitmap->jpeg||bitmap->image){
            D2D1_MATRIX_3X2_F current;d2d_context_->GetTransform(&current);
            const auto width=bitmap->jpeg?bitmap->jpeg->width:bitmap->planes->width;
            const auto height=bitmap->jpeg?bitmap->jpeg->height:bitmap->planes->height;
            if(opacity<1){const auto layer=D2D1::LayerParameters1(destination,nullptr,D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                D2D1::Matrix3x2F::Identity(),std::clamp(opacity,0.f,1.f));d2d_context_->PushLayer(layer,nullptr);}
            const auto transform=D2D1::Matrix3x2F::Scale((right-left)/width,(bottom-top)/height)*
                D2D1::Matrix3x2F::Translation(left,top)* *D2D1::Matrix3x2F::ReinterpretBaseType(&current);
            d2d_context_->SetTransform(transform);
            const auto source=D2D1::RectF(0,0,float(width),float(height));
            ID2D1Image* image=bitmap->jpeg?static_cast<ID2D1Image*>(bitmap->jpeg->source.Get()):bitmap->image.Get();
            d2d_context_->DrawImage(image,nullptr,&source,
                interpolate?D2D1_INTERPOLATION_MODE_LINEAR:D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            d2d_context_->SetTransform(current);if(opacity<1)d2d_context_->PopLayer();return S_OK;
        }
        d2d_context_->DrawBitmap(
            bitmap->resource.Get(),
            &destination,
            std::clamp(opacity, 0.0f, 1.0f),
            interpolate ? D2D1_INTERPOLATION_MODE_LINEAR : D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
            nullptr);
        return S_OK;
    }

    HRESULT set_document_night_lut(const unsigned char* data,
        std::uint32_t size, std::uint32_t edge) noexcept {
        if (!data && size == 0 && edge == 0) {
            if (dx12_native_ && !worker_context_ && compositor_) {
                compositor_->upload_texture_3d(nullptr, 0);
            }
            night_composite_.Reset(); night_tone_.Reset(); night_lut_.Reset();
            night_source_.Reset(); night_mask_.Reset();
            return S_OK;
        }
        if(!data && size==0 && edge==33) {
            const auto& cube=document_night_cube();data=cube.data();size=static_cast<std::uint32_t>(cube.size());
        }
        if (!data || edge < 2 || edge > 65 || size != edge*edge*edge*4) return E_INVALIDARG;
        if (dx12_native_ && !worker_context_ && compositor_) {
            return compositor_->upload_texture_3d(data, edge);
        }
        ComPtr<ID2D1DeviceContext2> context;
        auto result = d2d_context_.As(&context);
        if (FAILED(result)) return result;
        const std::uint32_t extents[] = {edge, edge, edge};
        const std::uint32_t strides[] = {edge*4, edge*edge*4};
        return context->CreateLookupTable3D(D2D1_BUFFER_PRECISION_8BPC_UNORM,
            extents, data, size, strides, &night_lut_);
    }

    HRESULT apply_document_night(const SpdfD2DNightPage* pages, std::uint32_t count) noexcept {
        if (!drawing_ || layer_depth_ || axis_clip_depth_ || !mask_captures_.empty() ||
            !composite_captures_.empty() || !pages || count == 0 || count > 128) return E_INVALIDARG;
        if (dx12_native_ && !worker_context_ && compositor_) {
            if (!compositor_->night_lut_ready()) return S_FALSE;
            std::vector<std::shared_ptr<leaflet_d3d12::Dx12Texture>> masks(count);
            for (std::uint32_t index = 0; index < count; ++index) {
                const auto& page = pages[index];
                auto* bitmap = static_cast<Bitmap*>(page.mask);
                if (!bitmap || bitmap->owner != this ||
                    !std::isfinite(page.width) || !std::isfinite(page.height) ||
                    page.width <= 0 || page.height <= 0 ||
                    FAILED(ensure_bitmap_dx12(bitmap))) return E_INVALIDARG;
                const float values[] = {page.transform.m11,page.transform.m12,page.transform.m21,
                    page.transform.m22,page.transform.dx,page.transform.dy};
                for (const auto value:values) if(!std::isfinite(value))return E_INVALIDARG;
                masks[index] = bitmap->dx12_texture;
            }
            if (d2d_frame_active_) {
                const auto fhr = flush_d2d_frame_to_dx12();
                if (FAILED(fhr)) return fhr;
            }
            return compositor_->apply_document_night(pages, count, masks, dpi_);
        }
        if (!night_lut_ || !mask_lerp_available_) return S_FALSE;
        for (std::uint32_t index=0; index<count; ++index) {
            const auto& page=pages[index];
            auto* bitmap=static_cast<Bitmap*>(page.mask);
            if (!bitmap || bitmap->owner != this || !bitmap->resource ||
                !std::isfinite(page.width) || !std::isfinite(page.height) ||
                page.width <= 0 || page.height <= 0) return E_INVALIDARG;
            const float values[] = {page.transform.m11,page.transform.m12,page.transform.m21,
                page.transform.m22,page.transform.dx,page.transform.dy};
            for (const auto value:values) if(!std::isfinite(value))return E_INVALIDARG;
        }
        ComPtr<ID2D1Image> current;
        d2d_context_->GetTarget(&current);
        ComPtr<ID2D1Bitmap1> target;
        auto result=current.As(&target);
        if(FAILED(result))return result;
        const auto size=target->GetPixelSize();
        // Two reusable, at most 2048-square surfaces: <=32 MiB, even on 8K
        // monitors or at 3200% zoom. No readback or scene replay is involved.
        const auto tile=D2D1::SizeU((std::min)(size.width,2048U),(std::min)(size.height,2048U));
        if(!night_source_ || night_source_->GetPixelSize().width != tile.width ||
            night_source_->GetPixelSize().height != tile.height) {
            night_composite_.Reset(); night_tone_.Reset();
            night_source_.Reset(); night_mask_.Reset();
            auto properties=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                target->GetPixelFormat(),dpi_,dpi_);
            result=d2d_context_->CreateBitmap(tile,nullptr,0,properties,&night_source_);
            properties.bitmapOptions=D2D1_BITMAP_OPTIONS_TARGET;
            if(SUCCEEDED(result))result=d2d_context_->CreateBitmap(tile,nullptr,0,properties,&night_mask_);
            if(FAILED(result)){night_source_.Reset();night_mask_.Reset();return S_FALSE;}
        }
        if(!night_tone_) {
            result=d2d_context_->CreateEffect(CLSID_D2D1LookupTable3D,&night_tone_);
            if(SUCCEEDED(result))result=night_tone_->SetValue(D2D1_LOOKUPTABLE3D_PROP_LUT,night_lut_.Get());
            if(SUCCEEDED(result))result=night_tone_->SetValue(
                D2D1_LOOKUPTABLE3D_PROP_ALPHA_MODE,D2D1_ALPHA_MODE_PREMULTIPLIED);
            if(SUCCEEDED(result))result=d2d_context_->CreateEffect(CLSID_SpdfMaskLerp,&night_composite_);
            if(FAILED(result)){night_tone_.Reset();night_composite_.Reset();return S_FALSE;}
            night_tone_->SetInput(0,night_source_.Get());
            night_composite_->SetInput(0,night_source_.Get());
            night_composite_->SetInputEffect(1,night_tone_.Get());
            night_composite_->SetInput(2,night_mask_.Get());
        }
        D2D1_MATRIX_3X2_F previous;
        d2d_context_->GetTransform(&previous);
        const auto blend=d2d_context_->GetPrimitiveBlend();
        const auto dip=96.0f/dpi_;
        for(UINT32 top=0; top<size.height; top+=tile.height) {
            for(UINT32 left=0; left<size.width; left+=tile.width) {
                const auto width=(std::min)(tile.width,size.width-left);
                const auto height=(std::min)(tile.height,size.height-top);
                // Flush before reusing inputs referenced by the previous tile.
                result=d2d_context_->Flush();
                if(FAILED(result))break;
                d2d_context_->SetTarget(nullptr);
                const auto rectangle=D2D1::RectU(left,top,left+width,top+height);
                result=night_source_->CopyFromBitmap(nullptr,target.Get(),&rectangle);
                if(FAILED(result))break;
                d2d_context_->SetTarget(night_mask_.Get());
                d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
                d2d_context_->Clear(D2D1::ColorF(0,0,0,0));
                for(std::uint32_t index=0;index<count;++index) {
                    const auto& page=pages[index];
                    const auto& matrix=page.transform;
                    d2d_context_->SetTransform(D2D1::Matrix3x2F(matrix.m11,matrix.m12,matrix.m21,
                        matrix.m22,matrix.dx-left*dip,matrix.dy-top*dip));
                    const auto area=D2D1::RectF(0,0,page.width,page.height);
                    auto* bitmap=static_cast<Bitmap*>(page.mask);
                    d2d_context_->DrawBitmap(bitmap->resource.Get(),area,1.,D2D1_INTERPOLATION_MODE_LINEAR);
                }
                d2d_context_->SetTarget(target.Get());
                d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
                // Bitmap contents changed since the previous tile/frame.
                // Invalidate the cached effect graph after writing both inputs.
                night_tone_->SetInput(0,night_source_.Get(),TRUE);
                night_composite_->SetInput(0,night_source_.Get(),TRUE);
                night_composite_->SetInputEffect(1,night_tone_.Get(),TRUE);
                night_composite_->SetInput(2,night_mask_.Get(),TRUE);
                const auto area=D2D1::RectF(0,0,width*dip,height*dip);
                // SOURCE_COPY also clears outside its input bounds. Restrict it
                // to this tile so later source copies still see original pixels.
                d2d_context_->PushAxisAlignedClip(D2D1::RectF(left*dip,top*dip,
                    (left+width)*dip,(top+height)*dip),D2D1_ANTIALIAS_MODE_ALIASED);
                d2d_context_->DrawImage(night_composite_.Get(),D2D1::Point2F(left*dip,top*dip),area,
                    D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,D2D1_COMPOSITE_MODE_SOURCE_COPY);
                d2d_context_->PopAxisAlignedClip();
            }
            if(FAILED(result))break;
        }
        d2d_context_->SetTarget(target.Get());
        d2d_context_->SetTransform(previous);
        d2d_context_->SetPrimitiveBlend(blend);
        return result;
    }

    HRESULT enter_d2d_frame() noexcept {
        if (!drawing_) return E_UNEXPECTED;
        if (!dx12_native_ || worker_context_ || d2d_frame_active_) return S_OK;
        if (!compositor_) return E_UNEXPECTED;
        HRESULT hr = ensure_d2d_offscreen();
        if (FAILED(hr)) return hr;
        const UINT32 w = compositor_->width();
        const UINT32 h = compositor_->height();
        if (!d2d_offscreen_target_ ||
                d2d_offscreen_target_->GetPixelSize().width != w ||
                d2d_offscreen_target_->GetPixelSize().height != h) {
            d2d_offscreen_target_.Reset();
            d2d_offscreen_read_.Reset();
            const auto props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                dpi_, dpi_);
            hr = d2d_context_->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, props, &d2d_offscreen_target_);
            if (FAILED(hr)) return hr;
        }
        std::vector<std::uint8_t> existing;
        const bool copy_dx12 = compositor_->has_draws();
        if (copy_dx12) {
            try {
                existing.resize(static_cast<std::size_t>(w) * h * 4);
            } catch (...) {
                return E_OUTOFMEMORY;
            }
            hr = compositor_->read_pixels(existing.data(), existing.size());
            if (FAILED(hr)) return hr;
            const auto dst_rect = D2D1::RectU(0, 0, w, h);
            hr = d2d_offscreen_target_->CopyFromMemory(&dst_rect, existing.data(), w * 4);
            if (FAILED(hr)) return hr;
        }
        d2d_context_->SetTarget(d2d_offscreen_target_.Get());
        d2d_context_->SetDpi(dpi_, dpi_);
        configure_antialiasing();
        d2d_context_->BeginDraw();
        d2d_frame_active_ = true;
        if (!copy_dx12) {
            const float a = static_cast<float>((frame_clear_argb_ >> 24) & 0xff) / 255.0f;
            const float r = static_cast<float>((frame_clear_argb_ >> 16) & 0xff) / 255.0f;
            const float g = static_cast<float>((frame_clear_argb_ >> 8) & 0xff) / 255.0f;
            const float b = static_cast<float>(frame_clear_argb_ & 0xff) / 255.0f;
            d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
            d2d_context_->Clear(D2D1::ColorF(r, g, b, a));
        }
        return set_transform(current_transform_.m11, current_transform_.m12,
            current_transform_.m21, current_transform_.m22,
            current_transform_.dx, current_transform_.dy);
    }

    HRESULT flush_d2d_frame_to_dx12() noexcept {
        if (!d2d_frame_active_) return S_OK;
        if (!d2d_context_ || !d2d_offscreen_target_ || !compositor_) {
            d2d_frame_active_ = false;
            return E_UNEXPECTED;
        }
        HRESULT hr = d2d_context_->EndDraw();
        d2d_context_->SetTarget(nullptr);
        d2d_frame_active_ = false;
        if (SUCCEEDED(hr)) recycle_mask_effect();
        if (FAILED(hr)) return hr;

        const auto dims = d2d_offscreen_target_->GetPixelSize();
        if (!d2d_offscreen_read_ ||
                d2d_offscreen_read_->GetPixelSize().width != dims.width ||
                d2d_offscreen_read_->GetPixelSize().height != dims.height) {
            d2d_offscreen_read_.Reset();
            const auto props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                dpi_, dpi_);
            hr = d2d_context_->CreateBitmap(dims, nullptr, 0, props, &d2d_offscreen_read_);
            if (FAILED(hr)) return hr;
        }
        hr = d2d_offscreen_read_->CopyFromBitmap(nullptr, d2d_offscreen_target_.Get(), nullptr);
        if (FAILED(hr)) return hr;
        D2D1_MAPPED_RECT mapped{};
        hr = d2d_offscreen_read_->Map(D2D1_MAP_OPTIONS_READ, &mapped);
        if (FAILED(hr)) return hr;
        auto tex = compositor_->acquire_transient_texture(dims.width, dims.height);
        if (!tex) {
            d2d_offscreen_read_->Unmap();
            return E_OUTOFMEMORY;
        }
        hr = compositor_->upload_subrect(*tex, 0, 0, mapped.bits, dims.width, dims.height, mapped.pitch);
        d2d_offscreen_read_->Unmap();
        if (FAILED(hr)) return hr;
        const SpdfD2DTransform id{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
        return compositor_->draw_texture(
            tex, id, 96.0f, 0.0f, 0.0f,
            static_cast<float>(dims.width), static_cast<float>(dims.height),
            1.0f, false, /*source_copy=*/true);
    }

    HRESULT end_frame(double* timings = nullptr) noexcept {
        using Clock = std::chrono::steady_clock;
        using Milliseconds = std::chrono::duration<double, std::milli>;
        if (!drawing_) {
            return E_UNEXPECTED;
        }
        if (dx12_native_ && !worker_context_ && compositor_) {
            if (d2d_frame_active_) {
                if (!composite_captures_.empty() || !pending_coverage_.empty()) {
                    while (layer_depth_ != 0) { d2d_context_->PopLayer(); --layer_depth_; }
                    layer_brushes_.clear();
                    mask_captures_.clear();
                    d2d_context_->SetTarget(d2d_offscreen_target_.Get());
                    composite_captures_.clear();
                    pending_coverage_.clear();
                    composite_bytes_ = 0;
                    drawing_ = false;
                    d2d_frame_active_ = false;
                    d2d_context_->EndDraw();
                    d2d_context_->SetTarget(nullptr);
                    compositor_->abort_frame();
                    return E_UNEXPECTED;
                }
                if (!mask_captures_.empty()) {
                    d2d_context_->SetTarget(mask_captures_.front().previous_target.Get());
                    mask_captures_.clear();
                    drawing_ = false;
                    d2d_frame_active_ = false;
                    d2d_context_->EndDraw();
                    d2d_context_->SetTarget(nullptr);
                    compositor_->abort_frame();
                    return E_UNEXPECTED;
                }
                if (axis_clip_depth_ != 0) {
                    while (axis_clip_depth_ != 0) { d2d_context_->PopAxisAlignedClip(); --axis_clip_depth_; }
                    drawing_ = false;
                    d2d_frame_active_ = false;
                    d2d_context_->EndDraw();
                    d2d_context_->SetTarget(nullptr);
                    compositor_->abort_frame();
                    return E_UNEXPECTED;
                }
                if (layer_depth_ != 0) {
                    while (layer_depth_ != 0) { d2d_context_->PopLayer(); --layer_depth_; }
                    layer_brushes_.clear();
                    drawing_ = false;
                    d2d_frame_active_ = false;
                    d2d_context_->EndDraw();
                    d2d_context_->SetTarget(nullptr);
                    compositor_->abort_frame();
                    return E_UNEXPECTED;
                }
                const auto fhr = flush_d2d_frame_to_dx12();
                if (FAILED(fhr)) {
                    drawing_ = false;
                    compositor_->abort_frame();
                    return fhr;
                }
            }
            drawing_ = false;
            return compositor_->end_frame(swap_chain3_.Get(), sharp_pending(), timings);
        }
        if (!d2d_context_) {
            return E_UNEXPECTED;
        }
        if (!composite_captures_.empty()||!pending_coverage_.empty()) {
            while (layer_depth_ != 0) {
                d2d_context_->PopLayer();
                --layer_depth_;
            }
            layer_brushes_.clear();
            mask_captures_.clear();
            d2d_context_->SetTarget(target_.Get());
            composite_captures_.clear();
            pending_coverage_.clear();
            composite_bytes_ = 0;
            drawing_ = false;
            d2d_context_->EndDraw();
            return E_UNEXPECTED;
        }
        if (!mask_captures_.empty()) {
            d2d_context_->SetTarget(
                mask_captures_.front().previous_target.Get());
            mask_captures_.clear();
            drawing_ = false;
            d2d_context_->EndDraw();
            return E_UNEXPECTED;
        }
        if (axis_clip_depth_ != 0) {
            while (axis_clip_depth_ != 0) {
                d2d_context_->PopAxisAlignedClip();
                --axis_clip_depth_;
            }
            drawing_ = false;
            d2d_context_->EndDraw();
            return E_UNEXPECTED;
        }
        if (layer_depth_ != 0) {
            while (layer_depth_ != 0) {
                d2d_context_->PopLayer();
                --layer_depth_;
            }
            layer_brushes_.clear();
            drawing_ = false;
            d2d_context_->EndDraw();
            return E_UNEXPECTED;
        }
        drawing_ = false;
        const auto draw_started = timings ? Clock::now() : Clock::time_point{};
        auto result = d2d_context_->EndDraw();
        if (timings) timings[0] = Milliseconds(Clock::now() - draw_started).count();
        if (SUCCEEDED(result)) recycle_mask_effect();
        if (result == D2DERR_RECREATE_TARGET) {
            if (!swap_chain_) return result;
            release_swap_targets();
            result = create_target();
            if (FAILED(result)) {
                return result;
            }
            return S_FALSE;
        }
        if (FAILED(result)) {
            return result;
        }
        if (!swap_chain_) return S_OK;
        const auto present_started = timings ? Clock::now() : Clock::time_point{};
        if (multithread_) multithread_->Enter();
        // Do not hold the factory-wide resource lock for a full vsync while
        // another context is trying to finish the exact frame.
        const UINT sync_interval = (sharp_pending() && !spdf_power::is_battery_saver_active()) ? 0u : 1u;
        result = swap_chain_->Present(sync_interval, 0);
        if (multithread_) multithread_->Leave();
        if (timings) timings[1] = Milliseconds(Clock::now() - present_started).count();
        return result;
    }

    HRESULT begin_scene_recording(
        ID2D1Image** previous_target,
        ID2D1CommandList** commands) noexcept {
        if (!drawing_ || previous_target == nullptr || commands == nullptr ||
                !mask_captures_.empty() || !composite_captures_.empty() ||
                layer_depth_ != 0 || axis_clip_depth_ != 0) {
            return E_UNEXPECTED;
        }
        *previous_target = nullptr;
        *commands = nullptr;
        d2d_context_->GetTarget(previous_target);
        ComPtr<ID2D1CommandList> created;
        const auto result = d2d_context_->CreateCommandList(&created);
        if (FAILED(result)) return result;
        d2d_context_->SetTarget(created.Get());
        created.CopyTo(commands);
        return S_OK;
    }

    HRESULT end_scene_recording(
        ID2D1Image* previous_target,
        ID2D1CommandList* commands) noexcept {
        if (previous_target == nullptr || commands == nullptr) return E_INVALIDARG;
        d2d_context_->SetTarget(previous_target);
        return commands->Close();
    }

    HRESULT draw_command_list(
        ID2D1CommandList* commands,
        const SpdfD2DTransform& transform) noexcept {
        if (!drawing_ || commands == nullptr) return E_INVALIDARG;
        const auto result = set_transform(
            transform.m11, transform.m12, transform.m21, transform.m22,
            transform.dx, transform.dy);
        if (FAILED(result)) return result;
        d2d_context_->DrawImage(commands);
        return S_OK;
    }

    HRESULT draw_cached_scene(Scene* scene, const SpdfD2DTransform& transform,
        bool reuse_groups = false) noexcept;
    HRESULT draw_scene_preview(Scene* scene, const SpdfD2DTransform& transform) noexcept;
    HRESULT retain_scene_overview(Scene* scene) noexcept;
    HRESULT draw_group_raster(Scene* scene, std::size_t index,
        const SpdfD2DTransform& transform) noexcept;
    HRESULT draw_group_coarse(Scene* scene, std::size_t index,
        const SpdfD2DTransform& transform) noexcept;
    void cache_group_raster(Scene* scene, std::size_t index,
        const SpdfD2DTransform& transform, const D2D1_RECT_F& bounds) noexcept;
    bool group_visible(const D2D1_RECT_F& bounds, const SpdfD2DTransform& transform) noexcept;
    bool command_visible(const D2D1_RECT_F& bounds, const SpdfD2DTransform& t) const noexcept {
        const auto x1 = bounds.left * t.m11 + bounds.top * t.m21 + t.dx;
        const auto y1 = bounds.left * t.m12 + bounds.top * t.m22 + t.dy;
        const auto x2 = bounds.right * t.m11 + bounds.top * t.m21 + t.dx;
        const auto y2 = bounds.right * t.m12 + bounds.top * t.m22 + t.dy;
        const auto x3 = bounds.left * t.m11 + bounds.bottom * t.m21 + t.dx;
        const auto y3 = bounds.left * t.m12 + bounds.bottom * t.m22 + t.dy;
        const auto x4 = bounds.right * t.m11 + bounds.bottom * t.m21 + t.dx;
        const auto y4 = bounds.right * t.m12 + bounds.bottom * t.m22 + t.dy;
        const auto size = worker_target_size_;
        const auto border = 2.0f * 96 / dpi_;
        return (std::max)({x1, x2, x3, x4}) >= -border &&
            (std::max)({y1, y2, y3, y4}) >= -border &&
            (std::min)({x1, x2, x3, x4}) <= size.width + border &&
            (std::min)({y1, y2, y3, y4}) <= size.height + border;
    }
    bool covers_visible(const D2D1_RECT_F& coverage, const D2D1_RECT_F& bounds,
        const SpdfD2DTransform& transform) noexcept;
    HRESULT request_sharp(Scene* scene, const SpdfD2DTransform& transform) noexcept;
    HRESULT draw_sharp(Scene* scene, const SpdfD2DTransform& transform) noexcept;
    HRESULT draw_sharp_partial(Scene* scene, const SpdfD2DTransform& transform) noexcept;
    std::int32_t sharp_status() noexcept;
    bool sharp_margin_pending() const noexcept;
    void cancel_sharp() noexcept;
    bool isolated_clip_active() const noexcept {
        return !composite_captures_.empty() && composite_captures_.back().isolated_clip;
    }
    bool can_fuse_isolated_clip(Path* path, D2D1_MATRIX_3X2_F matrix) const noexcept {
        if (!can_draw_clip_geometry(matrix, d2d_context_->GetPrimitiveBlend())) return false;
        // Mask transfer functions can magnify a one-unit color/alpha rounding
        // change. Preserve the original graph while any mask is being built.
        for (const auto& capture : composite_captures_)
            if (capture.building_mask) return false;
        if (path->rectangle && ((matrix._12 == 0 && matrix._21 == 0) ||
                (matrix._11 == 0 && matrix._22 == 0))) {
            for (const auto& parent : composite_captures_) {
                if (!parent.cropped) continue;
                matrix._31 -= parent.destination_origin.x;
                matrix._32 -= parent.destination_origin.y;
            }
            D2D1_RECT_F bounds{};
            ComPtr<ID2D1Image> image;
            ComPtr<ID2D1Bitmap1> target;
            d2d_context_->GetTarget(&image);
            if (SUCCEEDED(image.As(&target)) && SUCCEEDED(path->resource->GetBounds(&matrix, &bounds))) {
                const auto size = target->GetSize();
                const auto guard = 2.0f * 96.0f / dpi_;
                if (bounds.left <= -guard && bounds.top <= -guard &&
                        bounds.right >= size.width + guard && bounds.bottom >= size.height + guard)
                    return false; // The original rectangle passthrough needs no mask.
            }
        }
        return true;
    }
    HRESULT begin_isolated_clipped_group(float opacity, Path* path,
            const D2D1_MATRIX_3X2_F& matrix) noexcept {
        D2D1_MATRIX_3X2_F previous;
        d2d_context_->GetTransform(&previous);
        auto result = set_transform(matrix._11, matrix._12, matrix._21, matrix._22, matrix._31, matrix._32);
        if (SUCCEEDED(result)) result = begin_composite_group(0, opacity, path,
            false, false, nullptr, false, true);
        if (SUCCEEDED(result)) composite_captures_.back().previous_transform = previous;
        else d2d_context_->SetTransform(previous);
        return result;
    }
    bool refining() const noexcept { return static_cast<bool>(cancel_token_); }
    bool queue_backdrop(D2D1_SIZE_U region) const noexcept {
        // Small captures benefit from staying in the draw batch. Dedicated
        // bitmap copies are faster for large backdrops.
        return refining() && static_cast<uint64_t>(region.width) * region.height <= 65536;
    }
    bool cancelled() const noexcept { return cancel_token_ && cancel_token_->load(); }
    bool hardware_accelerated() const noexcept { return driver_ == SPDF_D2D_DRIVER_HARDWARE; }
    bool is_dx12_native() const noexcept { return dx12_native_; }
    bool d2d_frame_active() const noexcept { return d2d_frame_active_; }
    bool dx12_frame_direct() const noexcept { return dx12_native_ && !worker_context_ && compositor_ && !d2d_frame_active_; }
    bool dx12_lazy_d2d() const noexcept { return hardware_accelerated() && dx12_backend_available() && d3d12_ != nullptr; }
    const std::shared_ptr<const std::vector<std::uint8_t>>& luminosity_lut_gray() const noexcept {
        return luminosity_lut_gray_;
    }
    std::uint32_t luminosity_lut_edge() const noexcept { return luminosity_lut_edge_; }
    HRESULT initialize_worker(const Surface& parent, UINT32 width, UINT32 height) noexcept {
        worker_context_ = true;
        dx12_native_ = parent.dx12_native_;
        driver_ = parent.driver_;
        feature_level_ = parent.feature_level_;
        d3d12_ = parent.d3d12_;
        shared_d2d_ = parent.shared_d2d_;
        d3d_device_ = parent.d3d_device_;
        dxgi_device_ = parent.dxgi_device_;
        d2d_factory_ = parent.d2d_factory_;
        multithread_ = parent.multithread_;
        mask_lerp_available_ = parent.mask_lerp_available_;
        d2d_device_ = parent.d2d_device_;
        dwrite_factory_ = parent.dwrite_factory_;
        luminosity_lut_ = parent.luminosity_lut_;
        luminosity_lut_gray_ = parent.luminosity_lut_gray_;
        luminosity_lut_rgba_ = parent.luminosity_lut_rgba_;
        luminosity_lut_edge_ = parent.luminosity_lut_edge_;
        dpi_ = parent.dpi_;
        if (shared_d2d_ && !d2d_device_) {
            std::lock_guard<std::mutex> lock(shared_d2d_->mutex);
            if (shared_d2d_->d2d_device) {
                d2d_factory_ = shared_d2d_->d2d_factory;
                d3d_device_ = shared_d2d_->d3d_device;
                dxgi_device_ = shared_d2d_->dxgi_device;
                d2d_device_ = shared_d2d_->d2d_device;
                multithread_ = shared_d2d_->multithread;
                dwrite_factory_ = shared_d2d_->dwrite_factory;
                mask_lerp_available_ = shared_d2d_->mask_lerp_available;
            }
        }
        if (dx12_native_) {
            set_worker_target_size(width, height);
            return S_OK;
        }
        auto result = d2d_device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2d_context_);
        if (FAILED(result)) return result;
        d2d_context_.As(&d2d_context1_);
        d2d_context_.As(&d2d_context6_);
        d2d_context_->SetDpi(dpi_, dpi_);
        configure_antialiasing();
        ensure_luminosity_lut();
        return prepare_worker_target(width, height);
    }
    void set_worker_target_size(UINT32 width, UINT32 height) noexcept {
        worker_target_size_ = D2D1::SizeF(width * 96 / dpi_, height * 96 / dpi_);
    }
    HRESULT prepare_worker_target(UINT32 width, UINT32 height) noexcept {
        if (FAILED(ensure_d2d_offscreen())) return E_FAIL;
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_, dpi_);
        target_.Reset();
        const auto result = d2d_context_->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0, properties, &target_);
        if (FAILED(result)) return result;
        worker_target_size_ = D2D1::SizeF(width * 96 / dpi_, height * 96 / dpi_);
        d2d_context_->SetTarget(target_.Get());
        d2d_context_->SetDpi(dpi_, dpi_);
        configure_antialiasing();
        return S_OK;
    }
    HRESULT finish_worker(ID2D1Bitmap1** bitmap) noexcept {
        const auto result = end_frame();
        d2d_context_->SetTarget(nullptr);
        if (SUCCEEDED(result)) target_.CopyTo(bitmap);
        return result;
    }
    HRESULT map_worker_bitmap(ID2D1Bitmap1* source, ID2D1Bitmap1** readable,
                              D2D1_MAPPED_RECT* mapped) noexcept {
        const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            source->GetPixelFormat(), dpi_, dpi_);
        auto result = d2d_context_->CreateBitmap(source->GetPixelSize(), nullptr, 0, props, readable);
        if (SUCCEEDED(result)) result = (*readable)->CopyFromBitmap(nullptr, source, nullptr);
        if (SUCCEEDED(result)) result = (*readable)->Map(D2D1_MAP_OPTIONS_READ, mapped);
        return result;
    }
    void composite_worker_tile(ID2D1Bitmap1* bitmap) noexcept {
        D2D1_MATRIX_3X2_F transform;
        d2d_context_->GetTransform(&transform);
        const auto blend = d2d_context_->GetPrimitiveBlend();
        float offset_x = 0, offset_y = 0;
        for (const auto& capture : composite_captures_) {
            if (capture.cropped) {
                offset_x += capture.destination_origin.x;
                offset_y += capture.destination_origin.y;
            }
        }
        d2d_context_->SetTransform(D2D1::Matrix3x2F::Translation(-offset_x, -offset_y));
        d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        d2d_context_->DrawBitmap(bitmap, nullptr, 1.0f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        d2d_context_->SetPrimitiveBlend(blend);
        d2d_context_->SetTransform(transform);
    }
    bool adapter_luid(LUID& luid) const noexcept {
        if (d3d12_) {
            luid = d3d12_->adapter_luid;
            return true;
        }
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (!dxgi_device_ || FAILED(dxgi_device_->GetAdapter(&adapter)) ||
                FAILED(adapter->GetDesc(&desc))) return false;
        luid = desc.AdapterLuid;
        return true;
    }
    bool adapter_driver_version(LARGE_INTEGER& version) const noexcept {
        if (d3d12_ && d3d12_->adapter &&
                SUCCEEDED(d3d12_->adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version))) {
            return true;
        }
        ComPtr<IDXGIAdapter> adapter;
        return dxgi_device_ && SUCCEEDED(dxgi_device_->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version));
    }
    HRESULT create_shared_worker_bitmap(UINT32 width, UINT32 height, HANDLE* handle,
                                        ID2D1Bitmap1** bitmap) noexcept {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
        ComPtr<ID3D11Texture2D> resource;
        auto hr = d3d_device_->CreateTexture2D(&desc, nullptr, &resource);
        if (FAILED(hr)) return hr;
        ComPtr<IDXGISurface> texture;
        ComPtr<IDXGIResource1> share;
        hr = resource.As(&texture);
        if (SUCCEEDED(hr)) hr = resource.As(&share);
        if (FAILED(hr)) return hr;
        const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_, dpi_);
        hr = d2d_context_->CreateBitmapFromDxgiSurface(texture.Get(), &props, bitmap);
        if (SUCCEEDED(hr)) hr = share->CreateSharedHandle(nullptr,
            DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, handle);
        return hr;
    }
    HANDLE duplicate_sharp_event() const noexcept {
        HANDLE copy = nullptr;
        if (sharp_event_) DuplicateHandle(GetCurrentProcess(), sharp_event_.get(),
            GetCurrentProcess(), &copy, SYNCHRONIZE, FALSE, 0);
        return copy;
    }
    unsigned take_drawn_tile_backends() noexcept {
        return std::exchange(drawn_tile_backends_, 0u);
    }
    void record_d2d_draw() noexcept { drawn_tile_backends_ |= 1u; }
    void record_dx12_draw() noexcept { drawn_tile_backends_ |= 2u; }
    HRESULT draw_scene_dx12(Scene* scene, const SpdfD2DTransform& t, bool reuse_groups, UINT32 lod = 0) noexcept;
    void set_cancel_token(std::shared_ptr<std::atomic<bool>> token) { cancel_token_ = std::move(token); }
    void memory_statistics(std::uint64_t* values) noexcept;
    const std::shared_ptr<leaflet_d3d12::SharedD3D12Context>& shared_d3d12() const noexcept { return d3d12_; }
    ID2D1DeviceContext* d2d_context() const noexcept { return d2d_context_.Get(); }
    ID2D1Multithread* d2d_multithread() const noexcept { return multithread_.Get(); }
    std::uint64_t tile_pool_budget() noexcept { return scene_cache_budget() / 8; }
    void park_worker() noexcept {
        if (d2d_context_) d2d_context_->SetTarget(nullptr);
        target_.Reset();
        storage_.clear();
        storage_bytes_ = 0;
        trim_scratch(0); // Retain bindings/context, not idle pixel surfaces.
        free_mask_effect_.Reset();
        pending_mask_effect_.Reset();
    }

private:
    std::shared_ptr<void> sharp_event_;
    unsigned drawn_tile_backends_ = 0;
    bool sharp_pending() const noexcept;
    bool import_sharp() noexcept;
    std::shared_ptr<SharpQueue> sharp_queue_, margin_queue_;
    std::shared_ptr<SharpJob> sharp_job_;
    std::shared_ptr<std::atomic<bool>> cancel_token_;
    D2D1_SIZE_F worker_target_size_{};
    std::uint64_t scene_cache_budget() noexcept {
        const auto now = GetTickCount64();
        if (budget_sampled_ && now - budget_sampled_ < 1000) return raster_budget_;
        budget_sampled_ = now;
        constexpr std::uint64_t mib = 1024 * 1024;
        std::uint64_t budget = 128 * mib;
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        if (GlobalMemoryStatusEx(&memory)) {
            budget = (std::min)({2048 * mib, memory.ullTotalPhys / 16,
                                memory.ullAvailPhys / 8});
        }
        ComPtr<IDXGIAdapter3> adapter3 = d3d12_ ? d3d12_->adapter3 : nullptr;
        bool has_adapter3 = static_cast<bool>(adapter3);
        if (!has_adapter3 && dxgi_device_) {
            ComPtr<IDXGIAdapter> adapter;
            has_adapter3 = SUCCEEDED(dxgi_device_->GetAdapter(&adapter)) &&
                SUCCEEDED(adapter.As(&adapter3));
        }
        DXGI_QUERY_VIDEO_MEMORY_INFO video{};
        if (has_adapter3 &&
                SUCCEEDED(adapter3->QueryVideoMemoryInfo(
                    0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &video))) {
            std::uint64_t owned = 0;
            for (const auto& entry : scene_rasters_) owned += entry.bytes;
            if (d3d12_) {
                sync_dx12_vram_bytes(*d3d12_);
                owned = d3d12_->query_total_managed_bytes(owned);
            }
            // Reuse the existing one-second budget sample. No per-tile DXGI call.
            if (d3d12_ && video.Budget) {
                const auto available = video.Budget > video.CurrentUsage ? video.Budget-video.CurrentUsage : 0;
                vram_pressure_ = available < (vram_pressure_ ? 96u : 48u)*mib;
            }
            const auto others = video.CurrentUsage > owned ? video.CurrentUsage - owned : 0;
            const auto room = video.Budget > others ? video.Budget - others : 0;
            budget = (std::min)({budget, video.Budget / 4, room / 4});
            if (d3d12_) {
                const auto dx12_used =
                    d3d12_->dx12_bytes.load(std::memory_order_relaxed) +
                    d3d12_->tile_pool_bytes.load(std::memory_order_relaxed);
                const auto floor_budget = (std::min)(budget, 32ULL * 1024 * 1024);
                budget = (std::max)(floor_budget, budget > dx12_used ? budget - dx12_used : 0);
            }
        }
        raster_budget_ = budget;
        return budget;
    }
    bool vram_pressure_ = false;
    std::uint64_t budget_sampled_ = 0;
    std::uint64_t raster_budget_ = 128ULL * 1024 * 1024;
    struct SceneRaster {
        std::weak_ptr<char> identity;
        ComPtr<ID2D1Bitmap1> bitmap;
        std::shared_ptr<leaflet_d3d12::Dx12Texture> dx12_texture;
        SpdfD2DTransform transform{};
        float dpi = 96.0f;
        std::uint64_t bytes = 0;
        std::uint64_t used = 0;
        std::uint64_t replay_ms = 0;
        std::size_t command_index = SIZE_MAX;
        bool approximate = false;
        D2D1_RECT_F coverage{};
        bool sharp = false;
        UINT32 margin = 0;
        unsigned tile_backends = 0;

        D2D1_SIZE_F dip_size(float fallback_dpi) const noexcept {
            const float d = dpi > 0.0f ? dpi : fallback_dpi;
            if (dx12_texture) {
                return D2D1::SizeF(
                    static_cast<float>(dx12_texture->width) * 96.0f / d,
                    static_cast<float>(dx12_texture->height) * 96.0f / d);
            }
            if (bitmap) return bitmap->GetSize();
            return D2D1::SizeF(0.0f, 0.0f);
        }
        D2D1_SIZE_U px_size() const noexcept {
            if (dx12_texture) return D2D1::SizeU(dx12_texture->width, dx12_texture->height);
            if (bitmap) return bitmap->GetPixelSize();
            return D2D1::SizeU(0, 0);
        }

        std::uint64_t retention_priority() const noexcept {
            constexpr std::uint64_t mib = 1024 * 1024;
            const auto bonus = (std::min)(16ULL, replay_ms * mib / (20 * (std::max)(bytes, mib)));
            return used + bonus;
        }
    };
    bool sharp_offset(Scene* scene, const SpdfD2DTransform& t, const SceneRaster& raster,
        float& dx, float& dy) const noexcept;
    std::vector<SceneRaster> scene_rasters_;
    std::shared_ptr<char> overview_identity_;
    D2D1_RECT_F overview_bounds_{};
    void trim_scene_rasters() noexcept {
        const auto budget = scene_cache_budget();
        scene_rasters_.erase(std::remove_if(scene_rasters_.begin(), scene_rasters_.end(),
            [](const SceneRaster& entry) { return entry.identity.expired(); }), scene_rasters_.end());
        std::uint64_t used = 0;
        for (const auto& entry : scene_rasters_) used += entry.bytes;
        while (used > budget && !scene_rasters_.empty()) {
            const auto oldest = std::min_element(scene_rasters_.begin(), scene_rasters_.end(),
                [](const SceneRaster& a, const SceneRaster& b) {
                    return a.retention_priority() < b.retention_priority();
                });
            used -= oldest->bytes;
            scene_rasters_.erase(oldest);
        }
    }
    ComPtr<ID2D1Bitmap1> group_scratch_;
    std::uint64_t raster_clock_ = 0;
    struct CompositeCapture {
        ComPtr<ID2D1Bitmap1> previous;
        ComPtr<ID2D1Bitmap1> source;
        ComPtr<ID2D1Bitmap1> mask;
        ComPtr<ID2D1Bitmap1> mask_input;
        ComPtr<ID2D1Bitmap1> saved_backdrop;
        ComPtr<ID2D1Geometry> clip_geometry;
        D2D1_MATRIX_3X2_F clip_transform{};
        bool isolated_clip = false;
        bool building_mask = false;
        bool luminosity = false;
        D2D1_RECT_F mask_area{};
        D2D1_MATRIX_3X2_F mask_transform{};
        D2D1_MATRIX_3X2_F previous_transform{};
        D2D1_POINT_2U source_origin{};
        D2D1_POINT_2F destination_origin{};
        std::uint32_t mode = 0;
        float opacity = 1.0f;
        bool knockout = false;
        bool nonisolated = false;
        bool cropped = false;
        bool pooled = false;
        bool passthrough = false;
        D2D1_PRIMITIVE_BLEND previous_blend = D2D1_PRIMITIVE_BLEND_SOURCE_OVER;
        std::uint64_t bytes = 0;
    };
    struct StorageSlot {
        ComPtr<ID2D1Bitmap1> bitmap;
        UINT32 width, height;
        D2D1_BITMAP_OPTIONS options;
        bool in_use;
        // Keep the identity after dropping optional storage: a live array
        // slice must never migrate into the ordinary bitmap pool on return.
        ID2D1Bitmap1 *identity;
    };
    HRESULT allocate_storage_slices(const ScratchStorageNeed& need, UINT count,
                                    D2D1_BITMAP_OPTIONS options) {
        if (count == 0) return S_OK;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = need.width;
        desc.Height = need.height;
        desc.ArraySize = count;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;
        auto result = d3d_device_->CreateTexture2D(&desc, nullptr, &texture);
        ComPtr<IDXGIResource1> resource;
        if (SUCCEEDED(result))
            result = texture.As(&resource);
        for (UINT i = 0; i < count && SUCCEEDED(result); ++i) {
            ComPtr<IDXGISurface2> slice;
            ComPtr<ID2D1Bitmap1> bitmap;
            result = resource->CreateSubresourceSurface(i, &slice);
            const auto props = D2D1::BitmapProperties1(
                options, D2D1::PixelFormat(desc.Format, D2D1_ALPHA_MODE_PREMULTIPLIED),
                dpi_, dpi_);
            if (SUCCEEDED(result))
                result =
                    d2d_context_->CreateBitmapFromDxgiSurface(slice.Get(), &props, &bitmap);
            if (SUCCEEDED(result))
                storage_.push_back(
                    {bitmap, need.width, need.height, options, false, bitmap.Get()});
        }
        return result;
    }

    std::vector<StorageSlot> storage_;
    std::uint64_t storage_bytes_ = 0;
    struct ScratchEntry {
        ComPtr<ID2D1Bitmap1> bitmap;
        UINT32 width = 0, height = 0;
        D2D1_BITMAP_OPTIONS options = D2D1_BITMAP_OPTIONS_NONE;
        float dpi = 96;
        std::uint64_t bytes = 0;
    };
    std::vector<ScratchEntry> scratch_pool_;
    std::uint64_t scratch_bytes_ = 0;
    bool worker_context_ = false;
    ComPtr<ID2D1Effect> free_mask_effect_, pending_mask_effect_;
    void recycle_mask_effect() noexcept {
        if (!pending_mask_effect_) return;
        for (UINT i = 0; i < 3; ++i) pending_mask_effect_->SetInput(i, nullptr);
        free_mask_effect_ = std::move(pending_mask_effect_);
    }

    HRESULT apply_group_opacity(float opacity, ComPtr<ID2D1Image>& image) noexcept {
        if (opacity == 1) return S_OK;
        ComPtr<ID2D1Effect> alpha;
        auto result = d2d_context_->CreateEffect(CLSID_D2D1ColorMatrix, &alpha);
        if (FAILED(result)) return result;
        alpha->SetInput(0, image.Get());
        const auto matrix = D2D1::Matrix5x4F(
            1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,opacity, 0,0,0,0);
        result = alpha->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, matrix);
        if (SUCCEEDED(result)) alpha->GetOutput(image.ReleaseAndGetAddressOf());
        return result;
    }

    // Sample the original on the same context as the surrounding drawing.
    // Both worker surfaces are drawable, so the copy can stay in the GPU batch.
    void draw_backdrop(ID2D1Bitmap1* destination, ID2D1Bitmap1* source,
                       D2D1_POINT_2U origin) noexcept {
        ComPtr<ID2D1Image> previous;
        d2d_context_->GetTarget(&previous);
        D2D1_MATRIX_3X2_F transform;
        d2d_context_->GetTransform(&transform);
        const auto blend = d2d_context_->GetPrimitiveBlend();
        const auto ratio = 96.0f / dpi_;
        const auto size = destination->GetSize();
        const auto source_rect = D2D1::RectF(origin.x * ratio, origin.y * ratio,
            origin.x * ratio + size.width, origin.y * ratio + size.height);
        const auto dest_rect = D2D1::RectF(0, 0, size.width, size.height);
        d2d_context_->SetTarget(destination);
        d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
        d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        d2d_context_->DrawBitmap(source, dest_rect, 1.0f,
            D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, source_rect);
        d2d_context_->SetPrimitiveBlend(blend);
        d2d_context_->SetTransform(transform);
        d2d_context_->SetTarget(previous.Get());
    }

    HRESULT save_backdrop(CompositeCapture& capture, D2D1_SIZE_U size) noexcept {
        const auto options = queue_backdrop(size) ? D2D1_BITMAP_OPTIONS_TARGET : D2D1_BITMAP_OPTIONS_NONE;
        auto result = borrow_scratch(size, options, capture.saved_backdrop);
        if (FAILED(result)) return result;
        return copy_composite_pixels(capture.saved_backdrop.Get(), capture.previous.Get(),
                                     capture.source_origin);
    }

    void initialize_from_backdrop(ID2D1Bitmap1* backdrop) noexcept {
        D2D1_MATRIX_3X2_F transform;
        d2d_context_->GetTransform(&transform);
        const auto blend = d2d_context_->GetPrimitiveBlend();
        d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
        d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        d2d_context_->DrawBitmap(backdrop, nullptr, 1.0f,
                                 D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        d2d_context_->SetPrimitiveBlend(blend);
        d2d_context_->SetTransform(transform);
    }

    HRESULT copy_composite_pixels(ID2D1Bitmap1* destination, ID2D1Bitmap1* source,
            D2D1_POINT_2U origin = D2D1::Point2U()) noexcept {
        if (queue_backdrop(destination->GetPixelSize()) &&
                (destination->GetOptions() & D2D1_BITMAP_OPTIONS_TARGET) != 0) {
            draw_backdrop(destination, source, origin);
            return S_OK;
        }
        const auto dimensions = destination->GetPixelSize();
        const auto pixels = D2D1::RectU(origin.x, origin.y,
            origin.x + dimensions.width, origin.y + dimensions.height);
        ComPtr<ID2D1Image> previous;
        d2d_context_->GetTarget(&previous);
        // The immediate renderer can have a swap-chain target that cannot be
        // sampled. CopyFromBitmap is a submission boundary in that path.
        auto result = d2d_context_->Flush();
        if (FAILED(result)) return result;
        // Submitted bitmap draws no longer depend on mutable effect inputs.
        // Command-list recording never participates in this worker-only pool.
        recycle_mask_effect();
        d2d_context_->SetTarget(nullptr);
        result = destination->CopyFromBitmap(nullptr, source, &pixels);
        d2d_context_->SetTarget(previous.Get());
        return result;
    }

    std::uint64_t scratch_limit() noexcept {
        const auto budget = scene_cache_budget();
        const auto active_limit = (std::max)(256ULL * 1024 * 1024, budget);
        const auto room = active_limit > composite_bytes_ ? active_limit - composite_bytes_ : 0;
        const auto cap=(std::min)({64ULL * 1024 * 1024, budget / 8, room});
        return cap>storage_bytes_ ? cap-storage_bytes_ : 0;
    }
    void trim_scratch(std::uint64_t limit) noexcept {
        while (!scratch_pool_.empty() && (scratch_bytes_ > limit || scratch_pool_.size() > 64)) {
            scratch_bytes_ -= scratch_pool_.front().bytes;
            scratch_pool_.erase(scratch_pool_.begin());
        }
    }
    HRESULT borrow_scratch(D2D1_SIZE_U size, D2D1_BITMAP_OPTIONS options,
                           ComPtr<ID2D1Bitmap1> &bitmap, bool use_plan = true) noexcept {
        for (auto &slot : storage_)
            if (use_plan && slot.bitmap && !slot.in_use && slot.width == size.width &&
                slot.height == size.height && slot.options == options) {
                slot.in_use = true;
                bitmap = slot.bitmap;
                return S_OK;
            }
        for (auto i = scratch_pool_.size(); i > 0; --i) {
            const auto &entry = scratch_pool_[i - 1];
            if (entry.width == size.width && entry.height == size.height &&
                entry.options == options && entry.dpi == dpi_) {
                bitmap = entry.bitmap;
                scratch_bytes_ -= entry.bytes;
                scratch_pool_.erase(scratch_pool_.begin() + i - 1);
                return S_OK;
            }
        }
        const auto properties = D2D1::BitmapProperties1(
            options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            dpi_, dpi_);
        auto result = d2d_context_->CreateBitmap(size, nullptr, 0, properties, &bitmap);
        if (FAILED(result) && !scratch_pool_.empty()) {
            // Cached scratch must not prevent a different-sized allocation.
            trim_scratch(0);
            result = d2d_context_->CreateBitmap(size, nullptr, 0, properties, &bitmap);
        }
        return result;
    }
    void recycle_scratch(const ComPtr<ID2D1Bitmap1> &bitmap) noexcept {
        if (!bitmap)
            return;
        for (auto &slot : storage_)
            if (slot.identity == bitmap.Get()) {
                if (slot.bitmap)
                    slot.in_use = false;
                return;
            }
        const auto size = bitmap->GetPixelSize();
        const auto bytes = static_cast<std::uint64_t>(size.width) * size.height * 4;
        const auto limit = scratch_limit();
        if (!bytes || bytes > limit)
            return;
        trim_scratch(limit - bytes);
        try {
            scratch_pool_.push_back(
                {bitmap, size.width, size.height, bitmap->GetOptions(), dpi_, bytes});
            scratch_bytes_ += bytes;
            trim_scratch(limit);
        } catch (const std::bad_alloc &) { /* Reuse is optional. */
        }
    }
    void recycle_capture(const CompositeCapture& capture, const ComPtr<ID2D1Bitmap1>& backdrop) noexcept {
        // All borrowers use this same context. Target-switch ordering places
        // their next overwrite after the queued effect that consumes these
        // inputs; CPU-side bitmap copies still flush explicitly in the helper.
        if (!capture.pooled) return;
        recycle_scratch(capture.source);
        recycle_scratch(capture.mask);
        recycle_scratch(capture.mask_input);
        recycle_scratch(backdrop);
    }
    struct MaskCapture {
        ComPtr<ID2D1Image> previous_target;
        ComPtr<ID2D1CommandList> commands;
        std::uint32_t layer_depth = 0;
        bool luminosity = false;
    };

    HRESULT create_brush(
        std::uint32_t argb,
        ID2D1SolidColorBrush** brush) noexcept {
        const auto cached = brushes_.find(argb);
        if (cached != brushes_.end()) {
            return cached->second.CopyTo(brush);
        }
        const auto alpha = static_cast<float>((argb >> 24) & 0xff) / 255.0f;
        const auto red = static_cast<float>((argb >> 16) & 0xff) / 255.0f;
        const auto green = static_cast<float>((argb >> 8) & 0xff) / 255.0f;
        const auto blue = static_cast<float>(argb & 0xff) / 255.0f;
        ComPtr<ID2D1SolidColorBrush> created;
        const auto result = d2d_context_->CreateSolidColorBrush(
            D2D1::ColorF(red, green, blue, alpha), &created);
        if (FAILED(result)) {
            return result;
        }
        brushes_.emplace(argb, created);
        return created.CopyTo(brush);
    }

    // Coordinates and transforms belong to each brush. Stop collections are
    // immutable and use the same gamma and extend mode throughout this surface.
    std::unordered_map<std::string, ComPtr<ID2D1GradientStopCollection>> gradient_stops_;

    HRESULT create_gradient_stop_collection(
        const SpdfD2DGradientStop* stops,
        std::uint32_t stop_count,
        ID2D1GradientStopCollection** collection) noexcept {
        if (stops == nullptr || collection == nullptr || stop_count < 2 ||
                stop_count > 256) {
            return E_INVALIDARG;
        }
        static_assert(sizeof(SpdfD2DGradientStop) == 8);
        try {
            std::string key(reinterpret_cast<const char*>(stops), sizeof(*stops) * stop_count);
            auto existing = gradient_stops_.find(key);
            if (existing != gradient_stops_.end()) return existing->second.CopyTo(collection);
            std::vector<D2D1_GRADIENT_STOP> native_stops;
            native_stops.reserve(stop_count);
            float previous = -1.0f;
            for (std::uint32_t index = 0; index < stop_count; ++index) {
                const auto position = stops[index].position;
                if (!std::isfinite(position) || position < 0.0f ||
                        position > 1.0f || position < previous) {
                    return E_INVALIDARG;
                }
                previous = position;
                const auto argb = stops[index].argb;
                const auto alpha = static_cast<float>((argb >> 24) & 0xff) / 255.0f;
                const auto red = static_cast<float>((argb >> 16) & 0xff) / 255.0f;
                const auto green = static_cast<float>((argb >> 8) & 0xff) / 255.0f;
                const auto blue = static_cast<float>(argb & 0xff) / 255.0f;
                native_stops.push_back(D2D1::GradientStop(
                    position, D2D1::ColorF(red, green, blue, alpha)));
            }
            ComPtr<ID2D1GradientStopCollection> created;
            auto result = d2d_context_->CreateGradientStopCollection(
                native_stops.data(),
                static_cast<UINT32>(native_stops.size()),
                D2D1_GAMMA_2_2,
                D2D1_EXTEND_MODE_CLAMP,
                &created);
            if (FAILED(result)) return result;
            if (gradient_stops_.size() >= 128) gradient_stops_.clear();
            gradient_stops_.emplace(std::move(key), created);
            return created.CopyTo(collection);
        } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
    }

    void release_swap_targets() noexcept {
        if (compositor_) {
            compositor_->release_back_buffers();
        }
        if (d2d_context_) {
            d2d_context_->SetTarget(nullptr);
        }
        target_.Reset();
        d2d_offscreen_target_.Reset();
        d2d_offscreen_read_.Reset();
        if (d3d12_) {
            d3d12_->wait_graphics_idle();
        }
    }

    HRESULT create_target() noexcept {
        ComPtr<IDXGISurface> back_buffer;
        auto result = swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
        if (FAILED(result)) {
            return result;
        }
        const auto properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED),
            dpi_,
            dpi_);
        result = d2d_context_->CreateBitmapFromDxgiSurface(
            back_buffer.Get(), &properties, &target_);
        if (SUCCEEDED(result)) {
            d2d_context_->SetTarget(target_.Get());
            d2d_context_->SetDpi(dpi_, dpi_);
            configure_antialiasing();
        }
        return result;
    }

    void configure_antialiasing() noexcept {
        if (!d2d_context_) {
            return;
        }
        d2d_context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        d2d_context_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }

    bool dx12_native_ = false;
    SpdfD2DDriver driver_ = SPDF_D2D_DRIVER_NONE;
    D3D_FEATURE_LEVEL feature_level_ = D3D_FEATURE_LEVEL_10_0;
    float dpi_ = 96.0f;
    std::shared_ptr<leaflet_d3d12::SharedD3D12Context> d3d12_;
    std::unique_ptr<leaflet_d3d12::Dx12Compositor> compositor_;
    struct SharedD2DDevice {
        std::mutex mutex;
        ComPtr<ID2D1Factory1> d2d_factory;
        ComPtr<ID3D11Device> d3d_device;
        ComPtr<IDXGIDevice> dxgi_device;
        ComPtr<ID2D1Device> d2d_device;
        ComPtr<ID2D1Multithread> multithread;
        ComPtr<IDWriteFactory> dwrite_factory;
        bool mask_lerp_available = false;
    };
    std::shared_ptr<SharedD2DDevice> shared_d2d_ = std::make_shared<SharedD2DDevice>();
    SpdfD2DTransform current_transform_{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    std::uint32_t frame_clear_argb_ = 0;
    bool d2d_frame_active_ = false;
    ComPtr<ID2D1Bitmap1> d2d_offscreen_target_;
    ComPtr<ID2D1Bitmap1> d2d_offscreen_read_;
    ComPtr<ID3D11Device> d3d_device_;
    ComPtr<IDXGIDevice> dxgi_device_;
    ComPtr<IDXGIFactory2> dxgi_factory_;
    ComPtr<IDXGISwapChain1> swap_chain_;
    ComPtr<IDXGISwapChain3> swap_chain3_;
    static constexpr UINT SWAP_BUFFER_COUNT = 2;
    ComPtr<ID2D1Factory1> d2d_factory_;
    bool mask_lerp_available_ = false;
    ComPtr<ID2D1Multithread> multithread_;
    ComPtr<ID2D1Device> d2d_device_;
    ComPtr<ID2D1DeviceContext> d2d_context_;
    ComPtr<ID2D1DeviceContext> upload_context_;
    ComPtr<ID2D1ColorContext> destination_profile_;
    std::unordered_map<std::string,ComPtr<ID2D1ColorContext>> source_profiles_;
    struct CachedColorEffect {ComPtr<ID2D1ColorContext> source;ComPtr<ID2D1Effect> effect;UINT intent;};
    std::vector<CachedColorEffect> color_effects_;
    ComPtr<ID2D1DeviceContext1> d2d_context1_;
    ComPtr<ID2D1DeviceContext6> d2d_context6_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<IDWriteFactory> dwrite_factory_;
    std::unordered_map<std::uint32_t, ComPtr<ID2D1SolidColorBrush>> brushes_;
    std::vector<ComPtr<ID2D1Brush>> layer_brushes_;
    std::vector<MaskCapture> mask_captures_;
    std::vector<CompositeCapture> composite_captures_;
    std::vector<ComPtr<ID2D1Bitmap1>> pending_coverage_;
    std::uint64_t composite_bytes_ = 0;
    ComPtr<ID2D1LookupTable3D> luminosity_lut_;
    std::shared_ptr<const std::vector<std::uint8_t>> luminosity_lut_gray_;
    std::shared_ptr<const std::vector<std::uint8_t>> luminosity_lut_rgba_;
    std::uint32_t luminosity_lut_edge_ = 0;
    ComPtr<ID2D1LookupTable3D> night_lut_;
    ComPtr<ID2D1Bitmap1> night_source_, night_mask_;
    ComPtr<ID2D1Effect> night_tone_, night_composite_;
    std::uint32_t layer_depth_ = 0;
    std::uint32_t axis_clip_depth_ = 0;
    bool drawing_ = false;
};

struct SceneCommand {
    SpdfD2DSceneCommand command{};
    StrokeParams stroke;
    // Immutable device resources, with no Surface owner or mutable brush.
    // Worker contexts belong to this same D2D device.
    mutable ComPtr<ID2D1Bitmap1> bitmap;
    mutable ComPtr<ID2D1Geometry> geometry;
    ComPtr<ID2D1GeometryRealization> fill_realization;
    ComPtr<ID2D1StrokeStyle1> stroke_style;
    std::shared_ptr<Surface::JpegImage> jpeg;
    std::shared_ptr<const Surface::ImagePlanes> planes;
    std::shared_ptr<const Surface::PatternData> pattern;
    std::shared_ptr<const std::vector<SpdfD2DPathCommand>> tile_path;
    std::shared_ptr<const std::vector<float>> dashes;
    std::shared_ptr<const Surface::CpuBitmap> cpu_bitmap;
    std::vector<SpdfD2DGradientStop> stops;
    std::vector<float> transfer;
    std::vector<float> mesh_vertices;
    std::uint32_t binding_index = UINT32_MAX;
    float dash_offset = 0.0f;
    bool rectangle = false;
    bool even_odd = false;
    bool hairline = false;
};

struct SceneData {
    std::vector<uint8_t> ink_page;
    std::vector<SceneCommand> commands;
    // Only commands requiring a context binding participate in worker setup.
    std::vector<std::uint32_t> binding_commands;
    std::size_t dx12_path_fills = 0;
    mutable std::mutex lazy_d2d_mutex;
    mutable std::mutex dx12_page_mutex;
    mutable std::shared_ptr<void> dx12_page;

    HRESULT ensure_command_geometry(Surface* owner, const SceneCommand& stored) const noexcept {
        if (stored.geometry) return S_OK;
        if (!owner || !stored.tile_path || stored.tile_path->empty()) return S_OK;
        std::lock_guard<std::mutex> lock(lazy_d2d_mutex);
        if (stored.geometry) return S_OK;
        ComPtr<ID2D1PathGeometry> geom;
        const auto hr = owner->build_d2d_path_geometry(
            stored.tile_path->data(),
            static_cast<std::uint32_t>(stored.tile_path->size()),
            stored.even_odd,
            &geom);
        if (SUCCEEDED(hr)) stored.geometry = geom;
        return hr;
    }

    HRESULT ensure_command_bitmap(const Surface* owner, const SceneCommand& stored) const noexcept {
        if (stored.bitmap || stored.jpeg || stored.planes || !stored.cpu_bitmap) return S_OK;
        if (!owner) return E_INVALIDARG;
        std::lock_guard<std::mutex> lock(lazy_d2d_mutex);
        if (stored.bitmap) return S_OK;
        if (FAILED(const_cast<Surface*>(owner)->ensure_d2d_offscreen())) return E_FAIL;
        ComPtr<ID2D1Bitmap1> bmp;
        const auto hr = owner->create_d2d_bitmap_from_cpu(*stored.cpu_bitmap, &bmp);
        if (SUCCEEDED(hr)) stored.bitmap = bmp;
        return hr;
    }
};

struct SceneBinding {
    std::unique_ptr<Surface::Bitmap> bitmap;
    std::unique_ptr<Surface::Path> path;
    std::unique_ptr<Surface::StrokeStyle> stroke_style;
    ComPtr<ID2D1LinearGradientBrush> linear_brush;
    ComPtr<ID2D1RadialGradientBrush> radial_brush;
    std::unique_ptr<Surface::Mesh> mesh;
    std::unique_ptr<Surface::Pattern> pattern;
    bool ready() const noexcept { return bitmap || path || stroke_style || mesh || pattern; }
};

constexpr std::size_t LARGE_SCENE_COMMANDS = 24 * 1024;

struct Dx12PageSpan {
    std::size_t scene_begin = 0, scene_end = 0;
    std::uint32_t dx12_begin = 0, dx12_end = 0;
    std::uint32_t sample_mode = 0;
    std::size_t fills = 0, paths = 0, scopes = 0, segments = 0;
    bool is_full_page = false;
};

struct Dx12PagePlan {
    std::vector<Dx12PageSpan> spans;
    bool valid = false;
};

struct Scene {
    struct ScratchCache {
        std::wstring root;
        std::array<char, 64> key;
        std::uint64_t budget = 0;
    };
    Surface* owner = nullptr;
    std::weak_ptr<SharpQueue> worker_queue, margin_queue;
    std::shared_ptr<char> identity = std::make_shared<char>();
    std::shared_ptr<const SceneData> data;
    std::shared_ptr<const ScratchCache> scratch_cache;
    std::vector<SceneBinding> bindings;
    std::unordered_map<std::string, std::uint32_t> gradient_bindings;
    ComPtr<ID2D1CommandList> display_list;
    bool recordable = true;
    bool needs_backdrop_recovery = false;
    bool dx12_full_page = false;
    Dx12PagePlan dx12_plan;
    struct RasterGroup {
        std::size_t end = 0;
        D2D1_RECT_F bounds{};
    };
    std::unordered_map<std::size_t, RasterGroup> raster_groups;
    enum ReplayRole : std::uint8_t {
        Scope = 1, Raster = 2, Noop = 4, SimpleOpen = 8, SimpleEnd = 16,
        IsolatedClipOpen = 32, FusedClipBoundary = 64
    };
    // Context-independent analysis is built once and published read-only.
    // Worker jobs share its lifetime; GPU resources/brushes stay context-owned.
    struct ReplayIndex {
        std::vector<D2D1_RECT_F> command_bounds;
        std::vector<std::uint32_t> scope_at;
        std::vector<RasterGroup> scopes;
        std::vector<std::uint8_t> replay_roles;
        // Complete sibling scopes/draws only, with mask transitions as barriers.
        std::vector<std::uint32_t> cull_block_at;
        std::vector<RasterGroup> cull_blocks;
        // Aligned, complete command ranges; unknown state is never skipped.
        std::vector<std::vector<RasterGroup>> spatial_ranges;
    };
    std::shared_ptr<const ReplayIndex> replay;
};

// The arena carries immutable resources for one shared D2D device. Bindings
// retain per-context ownership checks and mutable gradient-brush state.
HRESULT bind_scene(Scene* scene, const std::vector<std::uint32_t>* selected = nullptr) {
    if (scene->bindings.empty()) scene->bindings.resize(scene->data->binding_commands.size());
    const auto& indices = selected ? *selected : scene->data->binding_commands;
    if (indices.empty()) return S_OK;
    if (FAILED(scene->owner->ensure_d2d_offscreen())) return E_FAIL;
    // Bindings belong to one context. Brushes are immutable during replay.
    std::unordered_map<std::string, std::uint32_t> batch_gradients;
    auto& gradients = scene->data->commands.size() >= LARGE_SCENE_COMMANDS
        ? batch_gradients : scene->gradient_bindings;
    std::size_t visited = 0;
    for (const auto index : indices) {
        if ((visited++ & 63) == 0 && scene->owner->cancelled())
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        const auto& stored = scene->data->commands[index];
        if (stored.binding_index == UINT32_MAX || scene->bindings[stored.binding_index].ready()) continue;
        HRESULT result = S_OK;
        if (!stored.bitmap && stored.cpu_bitmap) {
            result = scene->data->ensure_command_bitmap(scene->owner, stored);
            if (FAILED(result)) return result;
        }
        if (!stored.geometry && stored.tile_path) {
            result = scene->data->ensure_command_geometry(scene->owner, stored);
            if (FAILED(result)) return result;
        }
        SceneBinding binding;
        if (stored.bitmap||stored.jpeg) binding.bitmap = std::make_unique<Surface::Bitmap>(
            Surface::Bitmap{scene->owner, stored.bitmap, stored.jpeg});
        if (stored.geometry) binding.path = std::make_unique<Surface::Path>(Surface::Path{
            scene->owner, stored.geometry, stored.fill_realization, stored.rectangle});
        if (stored.stroke_style) binding.stroke_style = std::make_unique<Surface::StrokeStyle>(
            Surface::StrokeStyle{scene->owner, stored.stroke_style});
        const auto& c = stored.command;
        if (binding.path && c.type == SPDF_D2D_SCENE_PATH_FILL && !binding.path->fill_realization) {
            scene->owner->realize_path(binding.path.get());
        }
        if(stored.planes){Surface::Bitmap* bitmap=nullptr;result=scene->owner->bind_color_image(stored.planes,&bitmap);binding.bitmap.reset(bitmap);}
        if(SUCCEEDED(result)&&stored.pattern)result=scene->owner->bind_pattern(stored.pattern,binding.pattern);
        if(c.type==SPDF_D2D_SCENE_MESH)result=scene->owner->create_mesh(stored.mesh_vertices,binding.mesh);
        const bool linear = c.type == SPDF_D2D_SCENE_LINEAR_GRADIENT;
        if (linear || c.type == SPDF_D2D_SCENE_RADIAL_GRADIENT) {
            std::string key(1, static_cast<char>(c.type));
            key.append(reinterpret_cast<const char*>(c.values), (linear ? 4 : 6) * sizeof(float));
            key.append(reinterpret_cast<const char*>(stored.stops.data()),
                       stored.stops.size() * sizeof(SpdfD2DGradientStop));
            auto found = gradients.find(key);
            if (found != gradients.end()) {
                const auto& existing = scene->bindings[found->second];
                binding.linear_brush = existing.linear_brush;
                binding.radial_brush = existing.radial_brush;
            } else {
                if (linear)
                    result = scene->owner->create_linear_gradient_brush(
                        c.values[0], c.values[1], c.values[2], c.values[3], stored.stops.data(),
                        static_cast<UINT32>(stored.stops.size()), &binding.linear_brush);
                else
                    result = scene->owner->create_radial_gradient_brush(
                        c.values[0], c.values[1], c.values[2], c.values[3], c.values[4], c.values[5],
                        stored.stops.data(), static_cast<UINT32>(stored.stops.size()), &binding.radial_brush);
                if (SUCCEEDED(result)) {
                    if (gradients.size() >= 256) gradients.clear();
                    gradients.emplace(std::move(key), stored.binding_index);
                }
            }
        }
        if (FAILED(result)) return result;
        scene->bindings[stored.binding_index] = std::move(binding);
    }
    return S_OK;
}

D2D1_MATRIX_3X2_F compose_transform(
    const SpdfD2DTransform& page,
    const SpdfD2DTransform& item) noexcept {
    return D2D1::Matrix3x2F(
        page.m11 * item.m11 + page.m21 * item.m12,
        page.m12 * item.m11 + page.m22 * item.m12,
        page.m11 * item.m21 + page.m21 * item.m22,
        page.m12 * item.m21 + page.m22 * item.m22,
        page.m11 * item.dx + page.m21 * item.dy + page.dx,
        page.m12 * item.dx + page.m22 * item.dy + page.dy);
}

D2D1_RECT_F transformed_rect(const D2D1_RECT_F& rect,
        const D2D1_MATRIX_3X2_F& matrix) noexcept {
    const D2D1_POINT_2F corners[] = {
        {rect.left, rect.top}, {rect.right, rect.top},
        {rect.left, rect.bottom}, {rect.right, rect.bottom}};
    auto bounds = D2D1::RectF(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (const auto& point : corners) {
        const auto x = point.x * matrix._11 + point.y * matrix._21 + matrix._31;
        const auto y = point.x * matrix._12 + point.y * matrix._22 + matrix._32;
        bounds.left = (std::min)(bounds.left, x);
        bounds.top = (std::min)(bounds.top, y);
        bounds.right = (std::max)(bounds.right, x);
        bounds.bottom = (std::max)(bounds.bottom, y);
    }
    return bounds;
}

// Remove only balanced native layers with no drawing or state changes.
// Captured composite/mask scopes can affect COPY/backdrops even when empty.
void compact_empty_layers(SceneData& data) {
    std::size_t kept = 0;
    for (std::size_t index = 0; index < data.commands.size(); ++index) {
        const auto type = data.commands[index].command.type;
        bool empty = false;
        if (kept) {
            const auto& first = data.commands[kept - 1].command;
            if (first.type == SPDF_D2D_SCENE_CLIP_PUSH && type == SPDF_D2D_SCENE_CLIP_POP) {
                empty = true; // Resource ownership was checked during creation.
            } else if (first.type == SPDF_D2D_SCENE_RECT_CLIP_PUSH && type == SPDF_D2D_SCENE_RECT_CLIP_POP) {
                empty = std::isfinite(first.values[0]) && std::isfinite(first.values[1]) &&
                    std::isfinite(first.values[2]) && std::isfinite(first.values[3]) &&
                    first.values[2] > first.values[0] && first.values[3] > first.values[1];
            } else if (first.type == SPDF_D2D_SCENE_OPACITY_PUSH && type == SPDF_D2D_SCENE_LAYER_POP) {
                empty = std::isfinite(first.values[0]) && first.values[0] >= 0 && first.values[0] <= 1;
            }
            // Preserve invalid transform error behavior instead of hiding it.
            if (empty && (first.flags & SPDF_D2D_SCENE_HAS_TRANSFORM)) {
                const auto& t = first.transform;
                empty = std::isfinite(t.m11) && std::isfinite(t.m12) && std::isfinite(t.m21) &&
                    std::isfinite(t.m22) && std::isfinite(t.dx) && std::isfinite(t.dy);
            }
        }
        if (empty) {
            --kept;
        } else {
            if (kept != index) data.commands[kept] = std::move(data.commands[index]);
            ++kept;
        }
    }
    if (kept != data.commands.size()) {
        data.commands.resize(kept);
        data.commands.shrink_to_fit();
    }
}

// Keep ordinary text/vector commands live. Select disjoint expensive scopes;
// their immutable backdrop is included in each snapshot, preserving blend order.
void prepare_raster_groups(Scene* scene, Scene::ReplayIndex& replay) {
    struct Scope {
        std::size_t first;
        bool complex = false;
        bool valid = true;
        bool simple = true;
        D2D1_RECT_F bounds = D2D1::RectF(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
    };
    std::vector<Scope> stack;
    replay.scope_at.assign(scene->data->commands.size(), UINT32_MAX);
    replay.replay_roles.assign(scene->data->commands.size(), 0);
    replay.command_bounds.resize(scene->data->commands.size(), D2D1::RectF(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX));
    std::vector<std::pair<std::size_t, Scene::RasterGroup>> groups;
    const auto include = [](D2D1_RECT_F& a, const D2D1_RECT_F& b) {
        a.left = (std::min)(a.left, b.left);
        a.top = (std::min)(a.top, b.top);
        a.right = (std::max)(a.right, b.right);
        a.bottom = (std::max)(a.bottom, b.bottom);
    };
    for (std::size_t index = 0; index < scene->data->commands.size(); ++index) {
        const auto& stored = scene->data->commands[index];
        const auto& command = stored.command;
        const auto type = command.type;
        if(type==SPDF_D2D_SCENE_COVERAGE_BEGIN||type==SPDF_D2D_SCENE_COVERAGE_END){
            // The alpha pass and its following group must stay together.
            // Still collect individual draw bounds inside both passes.
            if(!stack.empty()){stack.back().valid=false;stack.back().simple=false;}
            continue;
        }
        const bool complex = type == SPDF_D2D_SCENE_COMPOSITE_PUSH ||
            type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH ||
            type == SPDF_D2D_SCENE_MASK_BEGIN || type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN;
        if (complex || type == SPDF_D2D_SCENE_CLIP_PUSH ||
                type == SPDF_D2D_SCENE_RECT_CLIP_PUSH || type == SPDF_D2D_SCENE_OPACITY_PUSH) {
            auto scope = Scope{index, complex};
            if(type==SPDF_D2D_SCENE_COMPOSITE_PUSH&&index&&
                    scene->data->commands[index-1].command.type==SPDF_D2D_SCENE_COVERAGE_END)
                scope.valid=false;
            scope.simple = type != SPDF_D2D_SCENE_MASK_BEGIN &&
                type != SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN &&
                (type != SPDF_D2D_SCENE_COMPOSITE_PUSH ||
                    (command.uint_values[0] == 0 && command.uint_values[1] == 0));
            stack.push_back(scope);
            continue;
        }
        if (type == SPDF_D2D_SCENE_CLIP_POP || type == SPDF_D2D_SCENE_RECT_CLIP_POP ||
                type == SPDF_D2D_SCENE_LAYER_POP || type == SPDF_D2D_SCENE_COMPOSITE_POP ||
                type == SPDF_D2D_SCENE_CLIP_GROUP_POP) {
            if (stack.empty()) { scene->raster_groups.clear(); return; }
            auto scope = stack.back();
            stack.pop_back();
            const auto& start_stored = scene->data->commands[scope.first];
            const auto& start = start_stored.command;
            const auto matrix = (start.flags & SPDF_D2D_SCENE_HAS_TRANSFORM)
                ? compose_transform({1, 0, 0, 1, 0, 0}, start.transform)
                : D2D1::Matrix3x2F::Identity();
            D2D1_RECT_F clip{};
            bool clipped = false;
            if (start.type == SPDF_D2D_SCENE_CLIP_PUSH || start.type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH) {
                clipped = SUCCEEDED(start_stored.geometry->GetBounds(&matrix, &clip));
                if (!clipped) scope.valid = false;
            } else if (start.type == SPDF_D2D_SCENE_RECT_CLIP_PUSH ||
                    start.type == SPDF_D2D_SCENE_MASK_BEGIN || start.type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN) {
                clip = transformed_rect(D2D1::RectF(start.values[0], start.values[1],
                    start.values[2], start.values[3]), matrix);
                clipped = true;
            }
            if (clipped) {
                scope.bounds.left = (std::max)(scope.bounds.left, clip.left);
                scope.bounds.top = (std::max)(scope.bounds.top, clip.top);
                scope.bounds.right = (std::min)(scope.bounds.right, clip.right);
                scope.bounds.bottom = (std::min)(scope.bounds.bottom, clip.bottom);
            }
            if (!stack.empty()) {
                stack.back().complex |= scope.complex;
                stack.back().valid &= scope.valid;
                stack.back().simple &= scope.simple;
                if (scope.bounds.right > scope.bounds.left && scope.bounds.bottom > scope.bounds.top)
                    include(stack.back().bounds, scope.bounds);
            }
            // Avoid baking an entire page's text into a single group image.
            if (scope.valid && scope.bounds.right > scope.bounds.left &&
                    scope.bounds.bottom > scope.bounds.top && std::isfinite(scope.bounds.left) &&
                    std::isfinite(scope.bounds.top) && std::isfinite(scope.bounds.right) &&
                    std::isfinite(scope.bounds.bottom)) {
                replay.scope_at[scope.first] = static_cast<std::uint32_t>(replay.scopes.size());
                replay.scopes.push_back(Scene::RasterGroup{index, scope.bounds});
            }
            if (scope.valid && scope.simple && (start.type == SPDF_D2D_SCENE_COMPOSITE_PUSH ||
                    start.type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH)) {
                replay.replay_roles[scope.first] |= Scene::SimpleOpen;
                replay.replay_roles[index] |= Scene::SimpleEnd;
                if (start.type == SPDF_D2D_SCENE_COMPOSITE_PUSH && start.values[0] == 1.0f) {
                    replay.replay_roles[scope.first] |= Scene::Noop;
                    replay.replay_roles[index] |= Scene::Noop;
                }
            }
            if (scope.valid && scope.complex && index - scope.first >= 63 &&
                    (index - scope.first + 1) * 4 < scene->data->commands.size() * 3 &&
                    scope.bounds.right > scope.bounds.left && scope.bounds.bottom > scope.bounds.top &&
                    std::isfinite(scope.bounds.left) && std::isfinite(scope.bounds.top) &&
                    std::isfinite(scope.bounds.right) && std::isfinite(scope.bounds.bottom))
                groups.push_back({scope.first, {index, scope.bounds}});
            continue;
        }
        if (type == SPDF_D2D_SCENE_MASK_END ||
                type == SPDF_D2D_SCENE_COMPOSITE_MASK_END) continue;
        const auto matrix = (command.flags & SPDF_D2D_SCENE_HAS_TRANSFORM)
            ? compose_transform({1, 0, 0, 1, 0, 0}, command.transform)
            : D2D1::Matrix3x2F::Identity();
        D2D1_RECT_F bounds{};
        HRESULT result = S_OK;
        if (type == SPDF_D2D_SCENE_PATH_FILL || type == SPDF_D2D_SCENE_LINEAR_GRADIENT ||
                type == SPDF_D2D_SCENE_RADIAL_GRADIENT || type == SPDF_D2D_SCENE_PATH_STROKE) {
            if (!stored.geometry) {
                if (!stack.empty()) stack.back().valid = false;
                continue;
            }
            result = type == SPDF_D2D_SCENE_PATH_STROKE
                ? stored.geometry->GetWidenedBounds(command.values[0], stored.stroke_style.Get(),
                    &matrix, .25f, &bounds)
                : stored.geometry->GetBounds(&matrix, &bounds);
        } else if (type == SPDF_D2D_SCENE_BITMAP || type == SPDF_D2D_SCENE_BACKDROP_BITMAP || type == SPDF_D2D_SCENE_MESH || type == SPDF_D2D_SCENE_FILL_RECT || type == SPDF_D2D_SCENE_PATTERN) {
            bounds = transformed_rect(D2D1::RectF(command.values[0], command.values[1],
                command.values[2], command.values[3]), matrix);
        } else { if (!stack.empty()) stack.back().valid = false; continue; }
        if (FAILED(result) || !std::isfinite(bounds.left) || !std::isfinite(bounds.top) ||
                !std::isfinite(bounds.right) || !std::isfinite(bounds.bottom)) {
            if (!stack.empty()) stack.back().valid = false;
        } else {
            replay.command_bounds[index] = bounds;
            if (!stack.empty()) include(stack.back().bounds, bounds);
        }
    }
    if (!stack.empty()) return;
    std::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::size_t next = 0;
    for (const auto& group : groups) {
        if (group.first < next) continue;
        scene->raster_groups.emplace(group);
        next = group.second.end + 1;
    }
}

void prepare_cull_blocks(const Scene* scene, Scene::ReplayIndex& replay) {
    if(scene->needs_backdrop_recovery){
        replay.cull_block_at.assign(scene->data->commands.size(),UINT32_MAX);
        return;
    }
    struct Batch {
        std::size_t first = 0, last = 0, count = 0;
        D2D1_RECT_F bounds{};
    };
    struct Frame { std::size_t first; Batch batch; };
    std::vector<Frame> stack{{SIZE_MAX, {}}};
    replay.cull_block_at.assign(scene->data->commands.size(), UINT32_MAX);
    const auto flush = [&](Batch& batch) {
        if (batch.count >= 2 && batch.last - batch.first >= 31) {
            replay.cull_block_at[batch.first] = static_cast<std::uint32_t>(replay.cull_blocks.size());
            replay.cull_blocks.push_back({batch.last, batch.bounds});
        }
        batch.count = 0;
    };
    const auto append = [&](Batch& batch, std::size_t first, std::size_t last,
                            const D2D1_RECT_F& bounds) {
        if (!batch.count) {
            batch.first = first;
            batch.bounds = bounds;
        } else {
            batch.bounds.left = (std::min)(batch.bounds.left, bounds.left);
            batch.bounds.top = (std::min)(batch.bounds.top, bounds.top);
            batch.bounds.right = (std::max)(batch.bounds.right, bounds.right);
            batch.bounds.bottom = (std::max)(batch.bounds.bottom, bounds.bottom);
        }
        batch.last = last;
        ++batch.count;
        if (last - batch.first >= 127) flush(batch);
    };
    for (std::size_t index = 0; index < scene->data->commands.size(); ++index) {
        const auto type = scene->data->commands[index].command.type;
        if (type == SPDF_D2D_SCENE_COMPOSITE_PUSH || type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH ||
                type == SPDF_D2D_SCENE_MASK_BEGIN || type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN ||
                type == SPDF_D2D_SCENE_CLIP_PUSH || type == SPDF_D2D_SCENE_RECT_CLIP_PUSH ||
                type == SPDF_D2D_SCENE_OPACITY_PUSH) {
            stack.push_back({index, {}});
            continue;
        }
        if (type == SPDF_D2D_SCENE_CLIP_POP || type == SPDF_D2D_SCENE_RECT_CLIP_POP ||
                type == SPDF_D2D_SCENE_LAYER_POP || type == SPDF_D2D_SCENE_COMPOSITE_POP ||
                type == SPDF_D2D_SCENE_CLIP_GROUP_POP) {
            if (stack.size() == 1) break;
            auto frame = stack.back();
            stack.pop_back();
            flush(frame.batch);
            const auto scope = replay.scope_at[frame.first];
            if (scope != UINT32_MAX && replay.scopes[scope].end == index) {
                append(stack.back().batch, frame.first, index, replay.scopes[scope].bounds);
            } else {
                // Invalid/unknown bounds must never hide a state transition.
                flush(stack.back().batch);
            }
            continue;
        }
        const auto& bounds = replay.command_bounds[index];
        if (bounds.left <= bounds.right && bounds.top <= bounds.bottom) {
            append(stack.back().batch, index, index, bounds);
        } else {
            // In particular, MASK_END changes build into apply state. It is
            // a barrier within a mask scope, not an independently cullable draw.
            flush(stack.back().batch);
        }
    }
    if (stack.size() == 1) flush(stack.back().batch);
    else {
        replay.cull_block_at.clear();
        replay.cull_blocks.clear();
    }
}

struct TilePlan {
    std::vector<std::uint32_t> commands;
};

std::uint32_t tile_scope_close(std::uint32_t type) noexcept {
    switch (type) {
    case SPDF_D2D_SCENE_COVERAGE_BEGIN: return SPDF_D2D_SCENE_COVERAGE_END;
    case SPDF_D2D_SCENE_COMPOSITE_PUSH: return SPDF_D2D_SCENE_COMPOSITE_POP;
    case SPDF_D2D_SCENE_CLIP_GROUP_PUSH:
    case SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN: return SPDF_D2D_SCENE_CLIP_GROUP_POP;
    case SPDF_D2D_SCENE_CLIP_PUSH:
    case SPDF_D2D_SCENE_MASK_BEGIN: return SPDF_D2D_SCENE_CLIP_POP;
    case SPDF_D2D_SCENE_RECT_CLIP_PUSH: return SPDF_D2D_SCENE_RECT_CLIP_POP;
    case SPDF_D2D_SCENE_OPACITY_PUSH: return SPDF_D2D_SCENE_LAYER_POP;
    default: return 0;
    }
}

bool tile_scope_end(std::uint32_t type) noexcept {
    switch (type) {
    case SPDF_D2D_SCENE_COMPOSITE_POP:
    case SPDF_D2D_SCENE_COVERAGE_END:
    case SPDF_D2D_SCENE_CLIP_GROUP_POP:
    case SPDF_D2D_SCENE_CLIP_POP:
    case SPDF_D2D_SCENE_RECT_CLIP_POP:
    case SPDF_D2D_SCENE_LAYER_POP: return true;
    default: return false;
    }
}

void prepare_spatial_ranges(const Scene* scene, Scene::ReplayIndex& replay) {
    if (scene->needs_backdrop_recovery) return;
    const auto count = scene->data->commands.size();
    for (std::size_t span = 512; span <= 32768 && span <= count; span *= 8) {
        std::vector<Scene::RasterGroup> ranges;
        for (std::size_t start = 0; start < count; start += span) {
            const auto end = (std::min)(start + span, count);
            auto bounds = D2D1::RectF(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
            bool valid = true;
            for (auto i = start; i < end; ++i) {
                auto item = replay.command_bounds[i];
                const auto scope = replay.scope_at[i];
                if (scope != UINT32_MAX) {
                    const auto& group = replay.scopes[scope];
                    if (group.end >= end) { valid = false; break; }
                    item = group.bounds;
                    i = group.end;
                }
                if (!(item.left <= item.right && item.top <= item.bottom)) { valid = false; break; }
                bounds.left = (std::min)(bounds.left, item.left);
                bounds.top = (std::min)(bounds.top, item.top);
                bounds.right = (std::max)(bounds.right, item.right);
                bounds.bottom = (std::max)(bounds.bottom, item.bottom);
            }
            ranges.push_back({valid ? end - 1 : SIZE_MAX, bounds});
        }
        replay.spatial_ranges.push_back(std::move(ranges));
    }
}

void ensure_replay_index(Scene* scene) {
    if (!scene || scene->replay || !scene->data) return;
    if (dx12_only()) {
        ++blocked_d2d_accesses;
        throw std::runtime_error("Direct2D replay in DX12 mode");
    }
    for (const auto& cmd : scene->data->commands) {
        if (!cmd.geometry && cmd.tile_path) {
            if (FAILED(scene->data->ensure_command_geometry(scene->owner, cmd)))
                throw std::runtime_error("Scene geometry unavailable");
        }
    }
    auto replay = std::make_shared<Scene::ReplayIndex>();
    prepare_raster_groups(scene, *replay);
    if (scene->needs_backdrop_recovery) scene->raster_groups.clear();
    prepare_cull_blocks(scene, *replay);
    prepare_spatial_ranges(scene, *replay);
    for (std::size_t index = 0; index < replay->scope_at.size(); ++index)
        if (replay->scope_at[index] != UINT32_MAX) replay->replay_roles[index] |= Scene::Scope;
    for (const auto& group : scene->raster_groups) replay->replay_roles[group.first] |= Scene::Raster;
    for (std::size_t first = 0; first < replay->scope_at.size(); ++first) {
        const auto scope = replay->scope_at[first];
        if (scope == UINT32_MAX) continue;
        const auto& command = scene->data->commands[first].command;
        if (command.type != SPDF_D2D_SCENE_COMPOSITE_PUSH || command.uint_values[0] != 0 ||
                command.uint_values[1] != 0 || (replay->replay_roles[first] & Scene::SimpleOpen)) continue;
        if (first + 1 >= replay->scope_at.size()) continue;
        const auto child = replay->scope_at[first + 1];
        if (child == UINT32_MAX || replay->scopes[child].end + 1 != replay->scopes[scope].end ||
                scene->data->commands[first + 1].command.type != SPDF_D2D_SCENE_CLIP_GROUP_PUSH) continue;
        replay->replay_roles[first] |= Scene::IsolatedClipOpen;
        replay->replay_roles[first + 1] |= Scene::FusedClipBoundary;
        replay->replay_roles[replay->scopes[child].end] |= Scene::FusedClipBoundary;
    }
    scene->replay = std::move(replay);
}

// Compile one tile at a time. Unknown bounds and state transitions stay live;
// all retained openers/closers remain balanced and in PDF paint order.
bool compile_tile_plan(Surface* surface, const Scene& scene,
        const SpdfD2DTransform& page, TilePlan& plan) noexcept {
    plan.commands.clear();
    constexpr std::size_t max_commands = 1024 * 1024;
    constexpr std::size_t max_depth = 4096;
    const auto* replay = scene.replay.get();
    const auto& commands = scene.data->commands;
    if (!replay || commands.size() > max_commands) return false;
    try {
        // Zoomed tiles often select a small fraction of a large scene. Grow
        // with the selected stream instead of reserving the whole page.
        plan.commands.reserve((std::min)(commands.size(), std::size_t{4096}));
        for (std::size_t index = 0; index < commands.size(); ++index) {
            if ((index & 63) == 0 && surface->cancelled()) return false;
            bool skipped = false;
            for (std::size_t level = (index & 511) ? 0 : replay->spatial_ranges.size(); level > 0; --level) {
                const auto span = std::size_t{512} << (3 * (level - 1));
                if (index % span) continue;
                const auto& range = replay->spatial_ranges[level - 1][index / span];
                if (range.end != SIZE_MAX && !surface->command_visible(range.bounds, page)) {
                    index = range.end;
                    skipped = true;
                    break;
                }
            }
            if (skipped) continue;
            const auto block = replay->cull_block_at[index];
            if (block != UINT32_MAX && !surface->command_visible(replay->cull_blocks[block].bounds, page)) {
                index = replay->cull_blocks[block].end;
                continue;
            }
            const auto& bounds = replay->command_bounds[index];
            if (bounds.left <= bounds.right && bounds.top <= bounds.bottom &&
                    !surface->command_visible(bounds, page)) continue;
            if (replay->replay_roles[index] & Scene::Scope) {
                const auto& scope = replay->scopes[replay->scope_at[index]];
                if (!surface->command_visible(scope.bounds, page)) {
                    index = scope.end;
                    continue;
                }
            }
            plan.commands.push_back(static_cast<std::uint32_t>(index));
        }
        struct Frame {
            std::uint32_t close;
            std::size_t output;
            bool effect, prunable, protected_scope;
        };
        std::vector<Frame> stack;
        std::size_t output = 0;
        for (const auto index : plan.commands) {
            if ((output & 63) == 0 && surface->cancelled()) return false;
            const auto& c = commands[index].command;
            const auto close = tile_scope_close(c.type);
            if (close) {
                if (stack.size() == max_depth) return false;
                const auto role = replay->replay_roles[index];
                const bool protected_parent = !stack.empty() && stack.back().protected_scope;
                const bool dangerous = c.type == SPDF_D2D_SCENE_MASK_BEGIN ||
                    c.type == SPDF_D2D_SCENE_COVERAGE_BEGIN ||
                    c.type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN ||
                    (c.type == SPDF_D2D_SCENE_COMPOSITE_PUSH && c.uint_values[1] != 0);
                const bool prunable = c.type == SPDF_D2D_SCENE_COMPOSITE_PUSH &&
                    c.uint_values[0] == 0 && c.uint_values[1] == 0 &&
                    std::isfinite(c.values[0]) && c.values[0] >= 0 && c.values[0] <= 1 &&
                    (role & Scene::Scope) && !(role & Scene::SimpleOpen) && !protected_parent;
                stack.push_back({close, output, !prunable, prunable, protected_parent || dangerous});
                plan.commands[output++] = index;
                continue;
            }
            if (tile_scope_end(c.type)) {
                if (stack.empty() || stack.back().close != c.type) return false;
                const auto frame = stack.back();
                stack.pop_back();
                if (frame.prunable && !frame.effect) {
                    output = frame.output; // Transparent isolated Normal source.
                    continue;
                }
                plan.commands[output++] = index;
                if (!stack.empty()) {
                    stack.back().effect |= frame.effect;
                }
            } else {
                plan.commands[output++] = index;
                if (!stack.empty()) stack.back().effect = true;
            }
        }
        if (!stack.empty()) return false;
        plan.commands.resize(output);
        return true;
    } catch (...) {
        plan.commands.clear();
        return false; // Allocation/structure limits keep the existing replay.
    }
}

#include "scratch_storage_plan.h"

HRESULT replay_scene(
    Surface* surface,
    Scene* scene,
    const SpdfD2DTransform& page,
    bool reuse_groups = false,
    std::size_t first = 0,
    std::size_t last = SIZE_MAX,
    const TilePlan* plan = nullptr) noexcept {
    if (surface == nullptr || scene == nullptr || scene->owner != surface) {
        return E_INVALIDARG;
    }
    if (scene->bindings.empty() && !scene->data->binding_commands.empty()) {
        const auto bound = bind_scene(scene);
        if (FAILED(bound)) return bound;
    }
    const auto set_item_transform = [&](const SpdfD2DSceneCommand& command) {
        const auto matrix = (command.flags & SPDF_D2D_SCENE_HAS_TRANSFORM) != 0
            ? compose_transform(page, command.transform)
            : D2D1::Matrix3x2F(
                page.m11, page.m12, page.m21, page.m22, page.dx, page.dy);
        return surface->set_transform(
            matrix._11, matrix._12, matrix._21, matrix._22, matrix._31, matrix._32);
    };
    last = (std::min)(last, plan ? plan->commands.size() : scene->data->commands.size());
    const auto* replay = scene->replay.get();
    const bool refining = surface->refining();
    const bool vector_scopes = reuse_groups || refining;
    for (auto position = first; position < last; ++position) {
        auto index = plan ? static_cast<std::size_t>(plan->commands[position]) : position;
        if ((index & 63) == 0 && surface->cancelled()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (!plan && refining && replay && index < replay->cull_block_at.size()) {
            const auto block_index = replay->cull_block_at[index];
            if (block_index != UINT32_MAX) {
                const auto& block = replay->cull_blocks[block_index];
                if (block.end < last && !surface->command_visible(block.bounds, page)) {
                    position = block.end;
                    continue;
                }
            }
        }
        // One sequential byte replaces several hash probes per command/tile.
        const auto role = replay && index < replay->replay_roles.size() ? replay->replay_roles[index] : 0;
        if (refining && (role & Scene::FusedClipBoundary) && surface->isolated_clip_active()) continue;
        if (!plan && refining && replay && index < replay->command_bounds.size()) {
            const auto& bounds = replay->command_bounds[index];
            if (bounds.left <= bounds.right && bounds.top <= bounds.bottom &&
                    !surface->command_visible(bounds, page)) continue;
        }
        if (!plan && vector_scopes && (role & Scene::Scope)) {
            const auto& scope = replay->scopes[replay->scope_at[index]];
            if (!(refining ? surface->command_visible(scope.bounds, page)
                        : surface->group_visible(scope.bounds, page))) {
                position = scope.end;
                continue;
            }
        }
        const auto group = reuse_groups && (role & Scene::Raster) && !(role & Scene::SimpleOpen)
            ? scene->raster_groups.find(index)
            : scene->raster_groups.end();
        if (group != scene->raster_groups.end()) {
            auto result = surface->draw_group_raster(scene, index, page);
            if (FAILED(result)) return result;
            if (result == S_FALSE) {
                result = surface->draw_group_coarse(scene, index, page);
                if (FAILED(result)) return result;
            }
            if (result == S_FALSE) {
                // Cull invisible nested scopes even when refreshing this group.
                // Start after its opener to avoid selecting the same cache again.
                result = replay_scene(surface, scene, page, false, index, index + 1);
                if (SUCCEEDED(result)) result = replay_scene(surface, scene, page, true,
                    index + 1, group->second.end + 1);
                if (FAILED(result)) return result;
                surface->cache_group_raster(scene, index, page, group->second.bounds);
            }
            position = group->second.end;
            continue;
        }
        const auto& stored = scene->data->commands[index];
        const auto& command = stored.command;
        const auto* binding = stored.binding_index == UINT32_MAX
            ? nullptr : &scene->bindings[stored.binding_index];
        HRESULT result = S_OK;
        if (vector_scopes && (role & Scene::Noop)) continue;
        // Source-over-only scopes need no backdrop capture or Flush. Use the
        // normal GPU vector clip/opacity layer, including nested simple scopes.
        if (vector_scopes && (role & Scene::SimpleOpen)) {
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = command.type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH
                ? surface->push_clip_path(binding->path.get())
                : surface->push_opacity_layer(command.values[0]);
            if (FAILED(result)) return result;
            continue;
        }
        if (vector_scopes && (role & Scene::SimpleEnd)) {
            result = surface->pop_layer();
            if (FAILED(result)) return result;
            continue;
        }
        switch (command.type) {
        case SPDF_D2D_SCENE_FILL_RECT:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->fill_rect(
                command.values[0], command.values[1], command.values[2], command.values[3],
                command.uint_values[0]);
            break;
        case SPDF_D2D_SCENE_CLIP_PUSH:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->push_clip_path(
                binding->path.get());
            break;
        case SPDF_D2D_SCENE_CLIP_POP:
            result = surface->pop_clip();
            break;
        case SPDF_D2D_SCENE_RECT_CLIP_PUSH:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->push_axis_aligned_clip(
                command.values[0], command.values[1],
                command.values[2], command.values[3]);
            break;
        case SPDF_D2D_SCENE_RECT_CLIP_POP:
            result = surface->pop_axis_aligned_clip();
            break;
        case SPDF_D2D_SCENE_OPACITY_PUSH:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->push_opacity_layer(command.values[0]);
            break;
        case SPDF_D2D_SCENE_LAYER_POP:
            result = surface->pop_layer();
            break;
        case SPDF_D2D_SCENE_COMPOSITE_PUSH:
            if ((command.uint_values[1] & ~3U) != 0) {
                result = E_INVALIDARG;
                break;
            }
            if (refining && (role & Scene::IsolatedClipOpen)) {
                const auto& child = scene->data->commands[index + 1].command;
                const auto matrix = (child.flags & SPDF_D2D_SCENE_HAS_TRANSFORM)
                    ? compose_transform(page, child.transform)
                    : D2D1::Matrix3x2F(page.m11, page.m12, page.m21, page.m22, page.dx, page.dy);
                const auto& child_stored = scene->data->commands[index + 1];
                auto* path = scene->bindings[child_stored.binding_index].path.get();
                if (path && surface->can_fuse_isolated_clip(path, matrix)) {
                    result = surface->begin_isolated_clipped_group(command.values[0], path, matrix);
                    break;
                }
            }
            result = surface->begin_composite_group(
                command.uint_values[0], command.values[0], nullptr, false,
                (command.uint_values[1] & 1) != 0, nullptr,
                (command.uint_values[1] & 2) != 0);
            break;
        case SPDF_D2D_SCENE_COMPOSITE_POP:
            result = surface->end_composite_group();
            break;
        case SPDF_D2D_SCENE_CLIP_GROUP_PUSH:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->begin_composite_group(
                0, 1.0f, binding->path.get());
            break;
        case SPDF_D2D_SCENE_CLIP_GROUP_POP:
            result = surface->end_composite_group(true);
            break;
        case SPDF_D2D_SCENE_MASK_BEGIN:
        case SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) {
                if (command.type == SPDF_D2D_SCENE_MASK_BEGIN) {
                    result = surface->begin_mask(
                        command.values[0], command.values[1], command.values[2], command.values[3],
                        command.uint_values[0] != 0, command.uint_values[1]);
                } else {
                    result = surface->begin_composite_mask(
                        command.values[0], command.values[1], command.values[2], command.values[3],
                        command.uint_values[0] != 0, command.uint_values[1]);
                }
            }
            break;
        case SPDF_D2D_SCENE_MASK_END:
        case SPDF_D2D_SCENE_COMPOSITE_MASK_END:
            result = surface->set_transform(1, 0, 0, 1, 0, 0);
            if (SUCCEEDED(result)) {
                const auto* values = stored.transfer.empty() ? nullptr : stored.transfer.data();
                const auto count = static_cast<std::uint32_t>(stored.transfer.size());
                result = command.type == SPDF_D2D_SCENE_MASK_END
                    ? surface->end_mask(values, count)
                    : surface->end_composite_mask(values, count);
            }
            break;
        case SPDF_D2D_SCENE_COVERAGE_BEGIN:
            result=surface->begin_coverage_capture();break;
        case SPDF_D2D_SCENE_COVERAGE_END:
            result=surface->end_coverage_capture();break;
        case SPDF_D2D_SCENE_MESH:
            result=set_item_transform(command);
            if(SUCCEEDED(result))result=surface->draw_mesh(binding->mesh.get());
            break;
        case SPDF_D2D_SCENE_PATTERN:
            result=set_item_transform(command);
            if(SUCCEEDED(result))result=surface->draw_pattern(binding->pattern.get(),D2D1::RectF(command.values[0],command.values[1],command.values[2],command.values[3]));
            break;
        case SPDF_D2D_SCENE_BACKDROP_BITMAP:
            result=set_item_transform(command);
            if(SUCCEEDED(result))result=surface->draw_backdrop_bitmap(binding->bitmap.get(),command.uint_values[0]!=0);
            break;
        case SPDF_D2D_SCENE_BITMAP:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->draw_bitmap(
                binding->bitmap.get(),
                command.values[0], command.values[1], command.values[2], command.values[3],
                command.values[4], command.uint_values[0] != 0);
            break;
        case SPDF_D2D_SCENE_PATH_FILL:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->fill_path(
                binding->path.get(), command.uint_values[0]);
            break;
        case SPDF_D2D_SCENE_PATH_STROKE:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->stroke_path(
                binding->path.get(), command.uint_values[0],
                command.values[0], binding->stroke_style.get());
            break;
        case SPDF_D2D_SCENE_LINEAR_GRADIENT:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->fill_gradient_path(
                binding->path.get(), binding->linear_brush.Get());
            break;
        case SPDF_D2D_SCENE_RADIAL_GRADIENT:
            result = set_item_transform(command);
            if (SUCCEEDED(result)) result = surface->fill_gradient_path(
                binding->path.get(), binding->radial_brush.Get());
            break;
        default:
            return E_INVALIDARG;
        }
        if (FAILED(result)) return result;
    }
    return surface->set_transform(page.m11, page.m12, page.m21, page.m22, page.dx, page.dy);
}



bool Surface::group_visible(const D2D1_RECT_F& bounds, const SpdfD2DTransform& t) noexcept {
    if (FAILED(set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy))) return true;
    D2D1_MATRIX_3X2_F matrix;
    D2D1_SIZE_F size{};
    if (dx12_frame_direct()) {
        if (!compositor_) return true;
        matrix = D2D1::Matrix3x2F(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
        size = D2D1::SizeF(
            static_cast<float>(compositor_->width()) * 96.0f / dpi_,
            static_cast<float>(compositor_->height()) * 96.0f / dpi_);
    } else {
        if (!d2d_context_) return true;
        d2d_context_->GetTransform(&matrix);
        ComPtr<ID2D1Image> target;
        ComPtr<ID2D1Bitmap1> bitmap;
        d2d_context_->GetTarget(&target);
        if (FAILED(target.As(&bitmap))) return true;
        size = bitmap->GetSize();
    }
    const auto area = transformed_rect(bounds, matrix);
    const auto border = 2.0f * 96 / dpi_;
    return area.right >= -border && area.bottom >= -border &&
        area.left <= size.width + border && area.top <= size.height + border;
}

bool Surface::covers_visible(const D2D1_RECT_F& coverage, const D2D1_RECT_F& bounds,
        const SpdfD2DTransform& t) noexcept {
    if (FAILED(set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy))) return false;
    D2D1_MATRIX_3X2_F matrix;
    D2D1_SIZE_F size{};
    if (dx12_frame_direct()) {
        if (!compositor_) return false;
        matrix = D2D1::Matrix3x2F(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
        size = D2D1::SizeF(
            static_cast<float>(compositor_->width()) * 96.0f / dpi_,
            static_cast<float>(compositor_->height()) * 96.0f / dpi_);
    } else {
        if (!d2d_context_) return false;
        d2d_context_->GetTransform(&matrix);
        ComPtr<ID2D1Image> target;
        ComPtr<ID2D1Bitmap1> bitmap;
        d2d_context_->GetTarget(&target);
        if (FAILED(target.As(&bitmap))) return false;
        size = bitmap->GetSize();
    }
    auto desired = transformed_rect(bounds, matrix);
    const auto stored = transformed_rect(coverage, matrix);
    desired.left = (std::max)(0.0f, desired.left);
    desired.top = (std::max)(0.0f, desired.top);
    desired.right = (std::min)(size.width, desired.right);
    desired.bottom = (std::min)(size.height, desired.bottom);
    return stored.left <= desired.left && stored.top <= desired.top &&
        stored.right >= desired.right && stored.bottom >= desired.bottom;
}

// Animated zoom can temporarily rescale an existing complex-page raster.
HRESULT Surface::draw_group_raster(Scene* scene, std::size_t index,
        const SpdfD2DTransform& t) noexcept {
    if (t.m12 != 0 || t.m21 != 0 || t.m11 <= 0 || t.m22 <= 0 ||
            !std::isfinite(t.m11) || !std::isfinite(t.m22) ||
            !std::isfinite(t.dx) || !std::isfinite(t.dy) ||
            layer_depth_ || axis_clip_depth_ || !mask_captures_.empty()) return S_FALSE;
    SceneRaster* best = nullptr;
    float best_score = FLT_MAX;
    for (auto& cached : scene_rasters_) {
        if (cached.command_index != index || cached.identity.lock() != scene->identity ||
                cached.dpi != dpi_ || t.m11 > cached.transform.m11 * GROUP_RASTER_SCALE_LIMIT ||
                t.m22 > cached.transform.m22 * GROUP_RASTER_SCALE_LIMIT) continue;
        if (!covers_visible(cached.coverage, scene->raster_groups.at(index).bounds, t)) continue;
        const auto score = std::abs(std::log2(t.m11 / cached.transform.m11)) +
            std::abs(std::log2(t.m22 / cached.transform.m22));
        if (!best || score < best_score || (score == best_score && cached.used > best->used)) {
            best = &cached;
            best_score = score;
        }
    }
    if (best) {
        const auto sx = t.m11 / best->transform.m11;
        const auto sy = t.m22 / best->transform.m22;
        auto result = set_transform(sx, 0, 0, sy,
            t.dx - best->transform.dx * sx, t.dy - best->transform.dy * sy);
        if (FAILED(result)) return result;
        const auto blend = d2d_context_->GetPrimitiveBlend();
        // The snapshot includes its backdrop, so translucent pixels replace
        // the previous result rather than applying its alpha a second time.
        d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        d2d_context_->DrawBitmap(best->bitmap.Get(), nullptr, 1.0f,
            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        d2d_context_->SetPrimitiveBlend(blend);
        best->used = ++raster_clock_;
        return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
    }
    return S_FALSE;
}

void Surface::cache_group_raster(Scene* scene, std::size_t index,
        const SpdfD2DTransform& t, const D2D1_RECT_F& bounds) noexcept {
    if (t.m12 != 0 || t.m21 != 0 || t.m11 <= 0 || t.m22 <= 0 ||
            !std::isfinite(t.m11) || !std::isfinite(t.m22) ||
            !std::isfinite(t.dx) || !std::isfinite(t.dy) ||
            layer_depth_ || axis_clip_depth_ || !mask_captures_.empty()) return;
    if (FAILED(set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy))) return;
    D2D1_MATRIX_3X2_F matrix;
    d2d_context_->GetTransform(&matrix);
    auto area = transformed_rect(bounds, matrix);
    if (!std::isfinite(area.left) || !std::isfinite(area.top) ||
            !std::isfinite(area.right) || !std::isfinite(area.bottom)) return;
    ComPtr<ID2D1Image> target;
    ComPtr<ID2D1Bitmap1> source;
    d2d_context_->GetTarget(&target);
    if (FAILED(target.As(&source))) return;
    const auto dimensions = source->GetPixelSize();
    const auto size = source->GetSize();
    // Store only the visible portion, with explicit page-space coverage so a
    // later pan or scale never treats missing pixels as a complete group.
    area.left = (std::max)(0.0f, area.left);
    area.top = (std::max)(0.0f, area.top);
    area.right = (std::min)(size.width, area.right);
    area.bottom = (std::min)(size.height, area.bottom);
    if (area.right <= area.left || area.bottom <= area.top) return;
    const auto ratio = dpi_ / 96.0f;
    const auto left = (std::max)(0, static_cast<int>(std::floor(area.left * ratio)) - 2);
    const auto top = (std::max)(0, static_cast<int>(std::floor(area.top * ratio)) - 2);
    const auto right = (std::min)(static_cast<int>(dimensions.width), static_cast<int>(std::ceil(area.right * ratio)) + 2);
    const auto bottom = (std::min)(static_cast<int>(dimensions.height), static_cast<int>(std::ceil(area.bottom * ratio)) + 2);
    if (right <= left || bottom <= top) return;
    SceneRaster cached;
    cached.bytes = static_cast<std::uint64_t>(right - left) * (bottom - top) * 4;
    const auto budget = scene_cache_budget();
    if (cached.bytes > (std::min)(64ULL * 1024 * 1024, budget / 8)) return;
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
        source->GetPixelFormat(), dpi_, dpi_);
    if (FAILED(d2d_context_->CreateBitmap(D2D1::SizeU(right - left, bottom - top),
            nullptr, 0, properties, &cached.bitmap)) || FAILED(d2d_context_->Flush())) return;
    d2d_context_->SetTarget(nullptr);
    const auto pixels = D2D1::RectU(left, top, right, bottom);
    const auto result = cached.bitmap->CopyFromBitmap(nullptr, source.Get(), &pixels);
    d2d_context_->SetTarget(target.Get());
    if (FAILED(result)) return;
    cached.identity = scene->identity;
    cached.command_index = index;
    cached.transform = t;
    cached.transform.dx = matrix._31 - left / ratio;
    cached.transform.dy = matrix._32 - top / ratio;
    cached.coverage = D2D1::RectF(
        (left / ratio - matrix._31) / t.m11, (top / ratio - matrix._32) / t.m22,
        (right / ratio - matrix._31) / t.m11, (bottom / ratio - matrix._32) / t.m22);
    cached.dpi = dpi_;
    cached.used = ++raster_clock_;
    scene_rasters_.erase(std::remove_if(scene_rasters_.begin(), scene_rasters_.end(),
        [&](const SceneRaster& entry) { return entry.identity.expired() ||
            (entry.command_index == index && entry.identity.lock() == scene->identity &&
                entry.dpi == cached.dpi && entry.transform.m11 == cached.transform.m11 &&
                entry.transform.m22 == cached.transform.m22 &&
                cached.coverage.left <= entry.coverage.left && cached.coverage.top <= entry.coverage.top &&
                cached.coverage.right >= entry.coverage.right && cached.coverage.bottom >= entry.coverage.bottom);
        }), scene_rasters_.end());
    std::uint64_t used = cached.bytes;
    for (const auto& entry : scene_rasters_) used += entry.bytes;
    while (used > budget && !scene_rasters_.empty()) {
        auto oldest = std::min_element(scene_rasters_.begin(), scene_rasters_.end(),
            [](const SceneRaster& a, const SceneRaster& b) { return a.retention_priority() < b.retention_priority(); });
        used -= oldest->bytes;
        scene_rasters_.erase(oldest);
    }
    try { scene_rasters_.push_back(std::move(cached)); }
    catch (const std::bad_alloc&) { /* Keep the normally rendered frame. */ }
}

HRESULT Surface::draw_group_coarse(Scene* scene, std::size_t index,
        const SpdfD2DTransform& t) noexcept {
    if (t.m12 != 0 || t.m21 != 0 || t.m11 <= 0 || t.m22 <= 0 ||
            !std::isfinite(t.m11) || !std::isfinite(t.m22) ||
            !std::isfinite(t.dx) || !std::isfinite(t.dy) ||
            layer_depth_ || axis_clip_depth_ || !mask_captures_.empty()) return S_FALSE;
    ComPtr<ID2D1Image> previous;
    ComPtr<ID2D1Bitmap1> backdrop, target;
    d2d_context_->GetTarget(&previous);
    if (FAILED(previous.As(&backdrop))) return S_FALSE;
    const auto size = backdrop->GetPixelSize();
    const float density = GROUP_RASTER_DENSITY;
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        backdrop->GetPixelFormat(), dpi_, dpi_);
    const auto required = D2D1::SizeU(
        (std::max)(1U, static_cast<UINT32>(std::ceil(size.width * density))),
        (std::max)(1U, static_cast<UINT32>(std::ceil(size.height * density))));
    if (group_scratch_ && group_scratch_.Get() != backdrop.Get()) {
        const auto available = group_scratch_->GetPixelSize();
        float x, y;
        group_scratch_->GetDpi(&x, &y);
        if (available.width == required.width && available.height == required.height && x == dpi_ && y == dpi_)
            target = group_scratch_;
    }
    if (!target) {
        if (FAILED(d2d_context_->CreateBitmap(required, nullptr, 0, properties, &target))) return S_FALSE;
        group_scratch_ = target;
    }
    auto result = d2d_context_->Flush();
    if (FAILED(result)) return result;
    const auto blend = d2d_context_->GetPrimitiveBlend();
    d2d_context_->SetTarget(target.Get());
    d2d_context_->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2d_context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    d2d_context_->SetTransform(D2D1::Matrix3x2F::Scale(density, density));
    d2d_context_->DrawBitmap(backdrop.Get(), nullptr, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    d2d_context_->SetPrimitiveBlend(blend);
    float offset_x = 0, offset_y = 0;
    for (const auto& capture : composite_captures_) {
        if (capture.cropped) {
            offset_x += capture.destination_origin.x;
            offset_y += capture.destination_origin.y;
        }
    }
    auto local = t;
    local.m11 *= density;
    local.m22 *= density;
    local.dx = t.dx * density + offset_x * (1 - density);
    local.dy = t.dy * density + offset_y * (1 - density);
    const auto& group = scene->raster_groups.at(index);
    result = replay_scene(this, scene, local, false, index, index + 1);
    if (SUCCEEDED(result)) result = replay_scene(this, scene, local, true, index + 1, group.end + 1);
    if (SUCCEEDED(result)) cache_group_raster(scene, index, local, group.bounds);
    if (SUCCEEDED(result)) result = d2d_context_->Flush();
    d2d_context_->SetTarget(previous.Get());
    d2d_context_->SetPrimitiveBlend(blend);
    if (FAILED(result)) return result;
    result = set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
    if (FAILED(result)) return result;
    return draw_group_raster(scene, index, t);
}

constexpr UINT32 SHARP_ATLAS_MARGIN = 256;

HRESULT Surface::retain_scene_overview(Scene* scene) noexcept {
    if (!scene) {
        overview_identity_.reset();
        return S_OK;
    }
    if (scene->recordable || scene->data->commands.empty()) return S_FALSE;
    const auto& background = scene->data->commands.front().command;
    if (background.type != SPDF_D2D_SCENE_FILL_RECT || background.flags != 0 ||
            background.uint_values[0] != 0xffffffff) return S_FALSE;
    const auto bounds = D2D1::RectF(background.values[0], background.values[1],
        background.values[2], background.values[3]);
    SceneRaster* best = nullptr;
    for (auto& cached : scene_rasters_) {
        if (cached.command_index != SIZE_MAX || cached.identity.lock() != scene->identity ||
                cached.dpi != dpi_ || (best && cached.used <= best->used)) continue;
        const auto& coverage = cached.coverage;
        if (coverage.left <= bounds.left && coverage.top <= bounds.top &&
                coverage.right >= bounds.right && coverage.bottom >= bounds.bottom) best = &cached;
    }
    if (!best) return S_FALSE;
    try {
        // Keep just the bitmap under a new identity so the scene's group
        // rasters and drawing resources can expire when the scene closes.
        overview_identity_ = std::make_shared<char>();
    } catch (const std::bad_alloc&) { return S_FALSE; }
    best->identity = overview_identity_;
    overview_bounds_ = bounds;
    return S_OK;
}

HRESULT Surface::draw_scene_preview(Scene* scene, const SpdfD2DTransform& t) noexcept {
    if (!drawing_ || (scene && (scene->recordable || scene->data->commands.empty())) ||
            t.m12 != 0 || t.m21 != 0 ||
            t.m11 <= 0 || t.m22 <= 0 || !std::isfinite(t.m11) ||
            !std::isfinite(t.m22) || !std::isfinite(t.dx) || !std::isfinite(t.dy) ||
            layer_depth_ || axis_clip_depth_ || !composite_captures_.empty() ||
            !mask_captures_.empty()) return S_FALSE;
    const auto& identity = scene ? scene->identity : overview_identity_;
    if (!identity) return S_FALSE;
    auto bounds = overview_bounds_;
    if (scene) {
        const auto& background = scene->data->commands.front().command;
        if (background.type != SPDF_D2D_SCENE_FILL_RECT) return S_FALSE;
        bounds = D2D1::RectF(background.values[0], background.values[1],
            background.values[2], background.values[3]);
    }
    SceneRaster* best = nullptr;
    SceneRaster* partial = nullptr;
    float overlap = 0.0f;
    for (auto& cached : scene_rasters_) {
        if (cached.command_index != SIZE_MAX || cached.identity.lock() != identity || cached.dpi != dpi_ ||
                cached.transform.m12 != 0 || cached.transform.m21 != 0 || cached.transform.m11 <= 0 ||
                cached.transform.m22 <= 0 || (best && cached.used <= best->used)) continue;
        if (covers_visible(cached.coverage, bounds, t)) best = &cached;
        else if (!best && dx12_native_ && compositor_ && cached.dx12_texture && cached.sharp &&
                 !(cached.tile_backends & 1u)) {
            // While zooming out, keep the visible portion of the previous atlas
            // at its correct page position until the worker fills the margins.
            const auto& c = cached.coverage;
            const float w = (std::min)(c.right * t.m11 + t.dx, compositor_->width() * 96.f / dpi_)
                          - (std::max)(c.left * t.m11 + t.dx, 0.f);
            const float h = (std::min)(c.bottom * t.m22 + t.dy, compositor_->height() * 96.f / dpi_)
                          - (std::max)(c.top * t.m22 + t.dy, 0.f);
            if (w > 0 && h > 0 && w * h > overlap) {
                partial = &cached;
                overlap = w * h;
            }
        }
    }
    if (!best) best = partial;
    if (!best) return S_FALSE;
    const float sx = t.m11 / best->transform.m11;
    const float sy = t.m22 / best->transform.m22;
    if (!std::isfinite(sx) || !std::isfinite(sy)) return S_FALSE;
    // Scale the cached page origin as well as its pixels, preserving the
    // cursor anchor even when the raster has a fractional-pixel border.
    const auto margin = best->sharp ? best->margin * 96.0f / best->dpi : 0.0f;
    if (dx12_native_ && scene && scene->dx12_full_page && (best->tile_backends & 1u))
        return S_FALSE;
    if (dx12_native_ && !worker_context_ && compositor_ && best->dx12_texture) {
        if (d2d_frame_active_ && FAILED(flush_d2d_frame_to_dx12())) return E_FAIL;
        const auto px = best->px_size();
        const float w_dip = static_cast<float>(px.width) * 96.0f / dpi_;
        const float h_dip = static_cast<float>(px.height) * 96.0f / dpi_;
        const SpdfD2DTransform preview_t{
            sx, 0.0f, 0.0f, sy,
            t.dx - (best->transform.dx + margin) * sx,
            t.dy - (best->transform.dy + margin) * sy};
        const HRESULT hr = compositor_->draw_texture(
            best->dx12_texture, preview_t, dpi_, 0.0f, 0.0f, w_dip, h_dip, 1.0f, true);
        if (FAILED(hr)) return hr;
        best->used = ++raster_clock_;
        drawn_tile_backends_ |= best->tile_backends;
        return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
    }
    if (dx12_native_ && scene && scene->dx12_full_page) return S_FALSE;
    if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
    d2d_context_->SetTransform(D2D1::Matrix3x2F(sx, 0, 0, sy,
        t.dx - (best->transform.dx + margin) * sx, t.dy - (best->transform.dy + margin) * sy));
    d2d_context_->DrawBitmap(best->bitmap.Get(), nullptr, 1.0f,
        D2D1_INTERPOLATION_MODE_LINEAR);
    best->used = ++raster_clock_;
    drawn_tile_backends_ |= best->tile_backends;
    return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
}

// Complex pages cannot use a command list because their blend operations read
// the backdrop. Cache their GPU-rendered pixels at the exact scale instead.
// Integer-pixel translations preserve coverage; other transforms replay normally.
HRESULT Surface::draw_cached_scene(Scene* scene, const SpdfD2DTransform& t,
        bool reuse_groups) noexcept {
    const auto budget = scene_cache_budget();
    scene_rasters_.erase(std::remove_if(scene_rasters_.begin(), scene_rasters_.end(),
        [](const SceneRaster& entry) { return entry.identity.expired(); }), scene_rasters_.end());
    std::uint64_t used = 0;
    for (const auto& entry : scene_rasters_) used += entry.bytes;
    while (used > budget && !scene_rasters_.empty()) {
        auto oldest = std::min_element(scene_rasters_.begin(), scene_rasters_.end(),
            [](const SceneRaster& a, const SceneRaster& b) { return a.retention_priority() < b.retention_priority(); });
        used -= oldest->bytes;
        scene_rasters_.erase(oldest);
    }
    if (scene->data->commands.size() < 256 || t.m12 != 0 || t.m21 != 0 ||
            t.m11 <= 0 || t.m22 <= 0 || !std::isfinite(t.dx) || !std::isfinite(t.dy) ||
            !std::isfinite(t.m11) || !std::isfinite(t.m22) ||
            layer_depth_ || axis_clip_depth_ || !composite_captures_.empty() ||
            !mask_captures_.empty()) return replay_scene(this, scene, t, reuse_groups);
    const auto& first = scene->data->commands.front().command;
    if (first.type != SPDF_D2D_SCENE_FILL_RECT || first.flags != 0 ||
            first.uint_values[0] != 0xffffffff || first.values[0] != 0 ||
            first.values[1] != 0) return replay_scene(this, scene, t, reuse_groups);
    const float ratio = dpi_ / 96.0f;
    const auto page_bounds = D2D1::RectF(0, 0, first.values[2], first.values[3]);
    for (auto& cached : scene_rasters_) {
        const float x = (t.dx - cached.transform.dx) * ratio;
        const float y = (t.dy - cached.transform.dy) * ratio;
        if (!cached.sharp && cached.command_index == SIZE_MAX && cached.approximate == reuse_groups &&
                cached.identity.lock() == scene->identity && cached.dpi == dpi_ &&
                cached.transform.m11 == t.m11 && cached.transform.m22 == t.m22 &&
                (!reuse_groups || covers_visible(cached.coverage, page_bounds, t)) &&
                std::abs(x - std::round(x)) < 0.0001f &&
                std::abs(y - std::round(y)) < 0.0001f) {
            cached.used = ++raster_clock_;
            d2d_context_->SetTransform(D2D1::Matrix3x2F::Translation(
                t.dx - cached.transform.dx,
                t.dy - cached.transform.dy));
            d2d_context_->DrawBitmap(cached.bitmap.Get(), nullptr, 1.0f,
                D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
        }
    }
    // Two pixels protect antialiased page edges. Align to the original pixel
    // phase so cached and direct output have identical sample positions.
    const float border = std::ceil(2 * ratio);
    float origin_x = (std::floor(t.dx * ratio) - border) / ratio;
    float origin_y = (std::floor(t.dy * ratio) - border) / ratio;
    float width = std::ceil(first.values[2] * t.m11 * ratio) + 2 * border + 1;
    float height = std::ceil(first.values[3] * t.m22 * ratio) + 2 * border + 1;
    if (reuse_groups) {
        ComPtr<ID2D1Image> target;
        ComPtr<ID2D1Bitmap1> bitmap;
        d2d_context_->GetTarget(&target);
        if (SUCCEEDED(target.As(&bitmap))) {
            const auto size = bitmap->GetSize();
            // A small margin helps pans reuse this raster without allocating
            // an enormous full-page bitmap at high zoom.
            const auto margin = 64.0f / ratio;
            const auto right = (std::min)(origin_x + width / ratio, size.width + margin);
            const auto bottom = (std::min)(origin_y + height / ratio, size.height + margin);
            origin_x = (std::max)(origin_x, -margin);
            origin_y = (std::max)(origin_y, -margin);
            width = std::ceil((right - origin_x) * ratio);
            height = std::ceil((bottom - origin_y) * ratio);
            if (width <= 0 || height <= 0) return S_OK;
        }
    }
    const auto limit = d2d_context_->GetMaximumBitmapSize();
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0 ||
            width > limit || height > limit || width * height * 4 >
                (std::min)(128ULL * 1024 * 1024, budget / 4))
        return replay_scene(this, scene, t, reuse_groups);
    SceneRaster cached;
    cached.bytes = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4;
    // Evict expired pages and least recently used scales before allocating.
    scene_rasters_.erase(std::remove_if(scene_rasters_.begin(), scene_rasters_.end(),
        [](const SceneRaster& entry) { return entry.identity.expired(); }), scene_rasters_.end());
    std::uint64_t total = cached.bytes;
    for (const auto& entry : scene_rasters_) total += entry.bytes;
    while (total > budget && !scene_rasters_.empty()) {
        auto oldest = std::min_element(scene_rasters_.begin(), scene_rasters_.end(),
            [](const SceneRaster& a, const SceneRaster& b) { return a.retention_priority() < b.retention_priority(); });
        total -= oldest->bytes;
        scene_rasters_.erase(oldest);
    }
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_, dpi_);
    auto result = d2d_context_->CreateBitmap(D2D1::SizeU(
        static_cast<UINT32>(width), static_cast<UINT32>(height)), nullptr, 0, properties, &cached.bitmap);
    if (FAILED(result)) return replay_scene(this, scene, t, reuse_groups);
    ComPtr<ID2D1Image> previous;
    d2d_context_->GetTarget(&previous);
    d2d_context_->SetTarget(cached.bitmap.Get());
    d2d_context_->Clear(D2D1::ColorF(0, 0, 0, 0));
    auto local = t;
    local.dx -= origin_x;
    local.dy -= origin_y;
    result = replay_scene(this, scene, local, reuse_groups);
    if (SUCCEEDED(result)) result = d2d_context_->Flush();
    d2d_context_->SetTarget(previous.Get());
    if (FAILED(result)) return result;
    cached.identity = scene->identity;
    cached.transform = t;
    // Store the raster origin directly in the translation fields.
    cached.transform.dx = t.dx - origin_x;
    cached.transform.dy = t.dy - origin_y;
    cached.coverage = D2D1::RectF(
        (origin_x - t.dx) / t.m11, (origin_y - t.dy) / t.m22,
        (origin_x + width / ratio - t.dx) / t.m11,
        (origin_y + height / ratio - t.dy) / t.m22);
    cached.dpi = dpi_;
    cached.used = ++raster_clock_;
    cached.approximate = reuse_groups;
    d2d_context_->SetTransform(D2D1::Matrix3x2F::Translation(origin_x, origin_y));
    d2d_context_->DrawBitmap(cached.bitmap.Get(), nullptr, 1.0f,
        D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    // Group snapshots may have been added while rendering this page bitmap.
    // Account for them again before retaining the completed whole-page raster.
    total = cached.bytes;
    for (const auto& entry : scene_rasters_) total += entry.bytes;
    while (total > budget && !scene_rasters_.empty()) {
        auto oldest = std::min_element(scene_rasters_.begin(), scene_rasters_.end(),
            [](const SceneRaster& a, const SceneRaster& b) { return a.retention_priority() < b.retention_priority(); });
        total -= oldest->bytes;
        scene_rasters_.erase(oldest);
    }
    try { scene_rasters_.push_back(std::move(cached)); }
    catch (const std::bad_alloc&) { /* This frame is still valid without caching. */ }
    return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
}

constexpr UINT32 SHARP_TILE_SIZE = 512;
constexpr UINT32 SHARP_TILE_BORDER = 2;
std::vector<UINT32> sharp_tile_edges(UINT32 size, UINT32 tile_size = SHARP_TILE_SIZE) {
    std::vector<UINT32> edges{0};
    // Anchor a full tile on the viewport center instead of placing its center
    // near a boundary of four tiles. Remaining edge strips stay <= tile_size px.
    const auto offset = (static_cast<int>(size / 2) - static_cast<int>(tile_size / 2)) %
        static_cast<int>(tile_size);
    const auto first = offset > 0 ? static_cast<UINT32>(offset) :
        static_cast<UINT32>(offset + tile_size);
    for (UINT32 position = first; position < size; position += tile_size) edges.push_back(position);
    edges.push_back(size);
    return edges;
}
struct SharpTile {
    D2D1_RECT_U bounds{};
    ComPtr<ID2D1Bitmap1> bitmap;
    std::shared_ptr<Surface::CpuBitmap> cpu_fallback;
    std::shared_ptr<leaflet_d3d12::SharedTileSlot> shared_slot;
    unsigned backend = 0;
};
struct SharpJob {
    // Tile publications can coalesce. The UI consumes all available tiles on wake.
    std::shared_ptr<void> event;
    void notify() const noexcept {
        if (event && !cancelled->load()) SetEvent(event.get());
    }
    void finish() noexcept {
        ready.store(true, std::memory_order_release);
        notify();
    }
    std::unique_ptr<Surface> renderer;
    std::unique_ptr<Scene> scene;
    std::weak_ptr<char> identity;
    std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    std::atomic<bool> ready{false};
    HRESULT result = S_OK;
    bool imported = false;
    SpdfD2DTransform transform{};
    UINT32 width = 0, height = 0;
    float dpi = 96;
    ComPtr<ID2D1Bitmap1> bitmap;
    std::shared_ptr<leaflet_d3d12::Dx12Texture> dx12_atlas;
    std::mutex tiles_mutex;
    std::vector<SharpTile> tiles; // Worker publishes immutable completed bitmaps.
    std::vector<D2D1_RECT_U> regions;
    UINT32 margin = 0;
    bool background = false;
    std::size_t tile_count = 0;
    std::uint64_t replay_ms = 0;
    unsigned tile_backends = 0; // UI thread, including copied atlas regions.
    std::vector<D2D1_RECT_U> coverage; // UI thread only, copied into the atlas.
    HRESULT import_result = S_OK;
};

#include "dx12_tiles.h"

HRESULT Surface::record_pattern(void* input,const D2D1_RECT_F& view,const D2D1_RECT_F& cell,std::unique_ptr<Pattern>& output) noexcept {
    auto* original=static_cast<Scene*>(input);
    if(!original||original->owner!=this||(!dx12_only()&&!original->recordable))return E_INVALIDARG;
    if(dx12_only()) {
        if(!d3d12_ || !original->dx12_full_page) return DXGI_ERROR_UNSUPPORTED;
        const float cw=cell.right-cell.left,ch=cell.bottom-cell.top;
        if(!(cw>0 && ch>0 && std::isfinite(cw) && std::isfinite(ch)))return E_INVALIDARG;
        try {
            // Rasterize one transparent cell once. The pattern sampler wraps its BGRA pixels.
            const UINT w=UINT(std::clamp(std::ceil(cw*8.f),1.f,512.f));
            const UINT h=UINT(std::clamp(std::ceil(ch*8.f),1.f,512.f));
            const float sx=w/cw,sy=h/ch;
            const auto& span=original->dx12_plan.spans.front();
            auto slot=d3d12_->acquire_tile(w,h,96.f,tile_pool_budget());
            if(!slot)return E_OUTOFMEMORY;
            auto page=get_shared_dx12_page(*original);
            if(!page)return E_FAIL;
            TileDx12Pass pass{};
            pass.dx12_begin=span.dx12_begin;pass.dx12_end=span.dx12_end;
            pass.sample_mode=span.sample_mode;pass.is_pure_dx12=true;pass.clear_background=0;
            const SpdfD2DTransform t{sx,0,0,sy,-cell.left*sx,-cell.top*sy};
            auto* device=d3d12_->device.Get();
            const auto desc=slot->d3d12_resource->GetDesc();
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            UINT64 bytes=0;
            device->GetCopyableFootprints(&desc,0,1,0,&footprint,nullptr,nullptr,&bytes);
            D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC buffer{};buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
            buffer.Width=bytes;buffer.Height=1;buffer.DepthOrArraySize=1;buffer.MipLevels=1;
            buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            ComPtr<ID3D12Resource> staging;
            ComPtr<ID3D12CommandAllocator> allocator;
            ComPtr<ID3D12GraphicsCommandList> list;
            HRESULT hr=device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,
                D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&staging));
            if(FAILED(hr))return hr;
            hr=device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator));
            if(FAILED(hr))return hr;
            hr=device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list));
            if(FAILED(hr))return hr;
            D3D12_TEXTURE_COPY_LOCATION dst{},src{};
            dst.pResource=staging.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst.PlacedFootprint=footprint;src.pResource=slot->d3d12_resource.Get();
            src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
            hr=list->Close();if(FAILED(hr))return hr;
            {
                std::lock_guard<std::mutex> lock(page->mutex);
                if(!page->renderer.prepare(*d3d12_,*original,original->dx12_plan) ||
                   !page->renderer.render_pass_affine(*d3d12_,pass,t,96.f,w,h,slot))return E_FAIL;
            }
            const auto fence=d3d12_->graphics_wait_copy_and_execute_and_signal(slot->copy_fence_value,list.Get());
            if(!fence)return E_FAIL;
            slot->graphics_fence_value=fence;
            d3d12_->wait_graphics_value(fence);
            hr=device->GetDeviceRemovedReason();if(FAILED(hr))return hr;
            auto cpu=std::make_shared<CpuBitmap>();cpu->width=w;cpu->height=h;
            cpu->bgra.resize(size_t(w)*h*4);
            void* mapped=nullptr;
            hr=staging->Map(0,nullptr,&mapped);if(FAILED(hr))return hr;
            const UINT cols=UINT(std::clamp(std::round((view.right-cell.left)*sx),0.f,float(w)));
            for(UINT y=0;y<h && y+.5f<(view.bottom-cell.top)*sy;++y)
                std::memcpy(cpu->bgra.data()+size_t(y)*w*4,
                    static_cast<const BYTE*>(mapped)+size_t(y)*footprint.Footprint.RowPitch,cols*4);
            D3D12_RANGE none{};staging->Unmap(0,&none);
            auto data=std::make_shared<PatternData>();data->cell=cell;data->cpu_bitmap=std::move(cpu);
            output=std::make_unique<Pattern>();output->owner=this;output->data=std::move(data);
            return S_OK;
        }catch(...){return E_OUTOFMEMORY;}
    }
    if(FAILED(ensure_d2d_offscreen()))return E_FAIL;
    try {
        // Recording uses its own context even during a main-context page clip.
        Surface recorder;recorder.d2d_device_=d2d_device_;recorder.d2d_factory_=d2d_factory_;
        recorder.d3d_device_=d3d_device_;recorder.dwrite_factory_=dwrite_factory_;
        auto result=d2d_device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&recorder.d2d_context_);
        if(FAILED(result))return result;
        recorder.d2d_context_.As(&recorder.d2d_context1_);recorder.d2d_context_->SetDpi(96,96);
        Scene scene;scene.owner=&recorder;scene.data=original->data;
        result=bind_scene(&scene);if(FAILED(result))return result;
        for(auto& binding:scene.bindings)if(binding.path)binding.path->fill_realization.Reset();
        ComPtr<ID2D1CommandList> commands;result=recorder.d2d_context_->CreateCommandList(&commands);
        if(FAILED(result))return result;
        recorder.d2d_context_->SetTarget(commands.Get());recorder.d2d_context_->BeginDraw();recorder.drawing_=true;
        recorder.d2d_context_->PushAxisAlignedClip(view,D2D1_ANTIALIAS_MODE_ALIASED);
        result=replay_scene(&recorder,&scene,SpdfD2DTransform{1,0,0,1,0,0});
        recorder.d2d_context_->PopAxisAlignedClip();const auto ended=recorder.d2d_context_->EndDraw();recorder.drawing_=false;
        recorder.d2d_context_->SetTarget(nullptr);if(SUCCEEDED(result))result=ended;
        if(SUCCEEDED(result))result=commands->Close();if(FAILED(result))return result;
        auto data=std::make_shared<PatternData>();data->source=commands;data->cell=cell;
        if (dx12_backend_available()) {
            const float cw = cell.right - cell.left;
            const float ch = cell.bottom - cell.top;
            if (cw > 0.0f && ch > 0.0f && std::isfinite(cw) && std::isfinite(ch)) {
                const UINT pw = (std::clamp)(static_cast<UINT>(std::ceil(cw * 8.0f)), 1u, 512u);
                const UINT ph = (std::clamp)(static_cast<UINT>(std::ceil(ch * 8.0f)), 1u, 512u);
                ComPtr<ID2D1Bitmap1> target, stage;
                const auto target_props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_TARGET,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                    96.0f, 96.0f);
                const auto read_props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                    96.0f, 96.0f);
                if (SUCCEEDED(recorder.d2d_context_->CreateBitmap(D2D1::SizeU(pw, ph), nullptr, 0, target_props, &target))) {
                    recorder.d2d_context_->SetTarget(target.Get());
                    recorder.d2d_context_->BeginDraw();
                    recorder.d2d_context_->Clear(D2D1::ColorF(0, 0.0f));
                    recorder.d2d_context_->SetTransform(
                        D2D1::Matrix3x2F::Translation(-cell.left, -cell.top) *
                        D2D1::Matrix3x2F::Scale(static_cast<float>(pw) / cw, static_cast<float>(ph) / ch));
                    recorder.d2d_context_->DrawImage(commands.Get());
                    const HRESULT draw_hr = recorder.d2d_context_->EndDraw();
                    recorder.d2d_context_->SetTarget(nullptr);
                    if (SUCCEEDED(draw_hr) &&
                            SUCCEEDED(recorder.d2d_context_->CreateBitmap(D2D1::SizeU(pw, ph), nullptr, 0, read_props, &stage)) &&
                            SUCCEEDED(stage->CopyFromBitmap(nullptr, target.Get(), nullptr))) {
                        D2D1_MAPPED_RECT mapped{};
                        if (SUCCEEDED(stage->Map(D2D1_MAP_OPTIONS_READ, &mapped))) {
                            auto cpu = std::make_shared<CpuBitmap>();
                            cpu->width = pw;
                            cpu->height = ph;
                            const auto row_bytes = static_cast<std::size_t>(pw) * 4;
                            cpu->bgra.resize(row_bytes * ph);
                            for (UINT r = 0; r < ph; ++r) {
                                std::memcpy(cpu->bgra.data() + static_cast<std::size_t>(r) * row_bytes,
                                            mapped.bits + static_cast<std::size_t>(r) * mapped.pitch, row_bytes);
                            }
                            stage->Unmap();
                            data->cpu_bitmap = std::move(cpu);
                        }
                    }
                }
            }
        }
        return bind_pattern(data,output);
    }catch(...){return E_OUTOFMEMORY;}
}

struct PureDx12Sync {
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t pending = 0;
    std::vector<std::size_t> failed_indices;
};

struct HybridDx12Batch {
    std::vector<TileDx12Pass> passes;
    std::vector<std::shared_ptr<leaflet_d3d12::SharedTileSlot>> slots;
    std::vector<bool> ok;
    SpdfD2DTransform local{};
    float dpi = 96.0f;
    UINT32 width = 0, height = 0;
    std::mutex mutex;
    std::condition_variable cv;
    bool ready = false;
};

struct Dx12Worker {
    struct PureBatchItem {
        std::size_t region_index = 0;
        D2D1_RECT_U region{};
        Dx12PageRenderer::BatchRenderItem item{};
    };

    struct Task {
        enum Type { Prepare, RenderPure, RenderPureBatch, RenderHybrid } type = Prepare;
        std::shared_ptr<SharpJob> job;
        std::shared_ptr<leaflet_d3d12::SharedD3D12Context> d3d12;
        std::shared_ptr<SharedDx12Page> shared_page;
        // Prepare fields:
        std::shared_ptr<char> identity;
        std::shared_ptr<const SceneData> scene_data;
        std::shared_ptr<const Scene::ReplayIndex> scene_replay;
        std::shared_ptr<const Scene::ScratchCache> scratch_cache;
        bool needs_backdrop_recovery = false;
        Dx12PagePlan page_plan;
        // Pure-tile fields:
        std::size_t region_index = 0;
        D2D1_RECT_U region{};
        TileDx12Pass pure_pass{};
        std::shared_ptr<leaflet_d3d12::SharedTileSlot> pure_slot;
        SpdfD2DTransform local{};
        float dpi = 96.0f;
        UINT32 width = 0, height = 0;
        std::shared_ptr<PureDx12Sync> pure_sync;
        // Pure-batch fields:
        std::vector<PureBatchItem> pure_batch;
        // Hybrid-tile fields:
        std::shared_ptr<HybridDx12Batch> hybrid;
    };

    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Task> tasks;
    std::thread thread;
    bool stop = false;
    bool started = false;

    void start() noexcept {
        if (started) return;
        started = true;
        thread = std::thread([this]() noexcept { run(); });
    }

    void enqueue(Task task) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            tasks.push_back(std::move(task));
        }
        cv.notify_one();
    }

    void shutdown() noexcept {
        if (!started) return;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
            tasks.clear();
        }
        cv.notify_all();
        if (thread.joinable()) thread.join();
        started = false;
    }

    void run() noexcept {
        const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&] { return stop || !tasks.empty(); });
                if (stop) break;
                task = std::move(tasks.front());
                tasks.pop_front();
            }
            const bool active = task.job && !task.job->cancelled->load() && !task.job->identity.expired();
            if (task.type == Task::Prepare) {
                if (active && task.d3d12 && task.shared_page) {
                    Scene snapshot;
                    snapshot.identity = std::move(task.identity);
                    snapshot.data = std::move(task.scene_data);
                    snapshot.replay = std::move(task.scene_replay);
                    snapshot.scratch_cache = std::move(task.scratch_cache);
                    snapshot.needs_backdrop_recovery = task.needs_backdrop_recovery;
                    std::lock_guard<std::mutex> page_lock(task.shared_page->mutex);
                    task.shared_page->renderer.prepare(*task.d3d12, snapshot, task.page_plan);
                }
            } else if (task.type == Task::RenderPure) {
                bool ok = false;
                if (active && task.d3d12 && task.pure_slot && task.shared_page) {
                    const auto id = task.job->identity.lock();
                    bool rendered = false;
                    {
                        std::lock_guard<std::mutex> page_lock(task.shared_page->mutex);
                        if (task.shared_page->renderer.ready_for(id)) {
                            rendered = task.shared_page->renderer.render_pass_affine(
                                *task.d3d12, task.pure_pass, task.local, task.dpi,
                                task.width, task.height, task.pure_slot);
                        }
                    }
                    if (rendered) {
                        SharpTile tile;
                        tile.bounds = task.region;
                        tile.shared_slot = std::move(task.pure_slot);
                        tile.backend = TILE_DX12;
                        try {
                            std::lock_guard<std::mutex> lock(task.job->tiles_mutex);
                            task.job->tiles.push_back(std::move(tile));
                            task.job->notify();
                            ok = true;
                        } catch (...) {
                            ok = false;
                        }
                    }
                }
                task.pure_slot.reset();
                if (task.pure_sync) {
                    {
                        std::lock_guard<std::mutex> lock(task.pure_sync->mutex);
                        if (!ok && active) {
                            try { task.pure_sync->failed_indices.push_back(task.region_index); }
                            catch (...) {}
                        }
                        if (task.pure_sync->pending > 0) --task.pure_sync->pending;
                    }
                    task.pure_sync->cv.notify_all();
                }
            } else if (task.type == Task::RenderPureBatch) {
                const auto count = task.pure_batch.size();
                bool batch_ok = false;
                if (active && count > 0 && task.d3d12 && task.shared_page) {
                    const auto id = task.job->identity.lock();
                    std::vector<Dx12PageRenderer::BatchRenderItem> items;
                    try {
                        items.reserve(count);
                        for (const auto& entry : task.pure_batch) {
                            items.push_back(entry.item);
                        }
                        std::lock_guard<std::mutex> page_lock(task.shared_page->mutex);
                        if (task.shared_page->renderer.ready_for(id)) {
                            batch_ok = task.shared_page->renderer.render_batch_affine(
                                *task.d3d12, items.data(), items.size());
                        }
                    } catch (...) {
                        batch_ok = false;
                    }
                }
                if (batch_ok) {
                    try {
                        std::lock_guard<std::mutex> lock(task.job->tiles_mutex);
                        task.job->tiles.reserve(task.job->tiles.size() + count);
                        for (auto& entry : task.pure_batch) {
                            SharpTile tile;
                            tile.bounds = entry.region;
                            tile.shared_slot = std::move(entry.item.slot);
                            tile.backend = TILE_DX12;
                            task.job->tiles.push_back(std::move(tile));
                            task.job->notify();
                        }
                    } catch (...) {
                        batch_ok = false;
                    }
                }
                for (auto& entry : task.pure_batch) {
                    entry.item.slot.reset();
                }
                if (task.pure_sync) {
                    {
                        std::lock_guard<std::mutex> lock(task.pure_sync->mutex);
                        if (!batch_ok && active) {
                            for (const auto& entry : task.pure_batch) {
                                try { task.pure_sync->failed_indices.push_back(entry.region_index); }
                                catch (...) {}
                            }
                        }
                        if (task.pure_sync->pending >= count) {
                            task.pure_sync->pending -= count;
                        } else {
                            task.pure_sync->pending = 0;
                        }
                    }
                    task.pure_sync->cv.notify_all();
                }
            } else if (task.type == Task::RenderHybrid) {
                if (task.hybrid) {
                    auto& hybrid = *task.hybrid;
                    if (active && task.d3d12 && task.shared_page) {
                        const auto id = task.job->identity.lock();
                        std::lock_guard<std::mutex> page_lock(task.shared_page->mutex);
                        if (task.shared_page->renderer.ready_for(id)) {
                            for (std::size_t p = 0; p < hybrid.passes.size(); ++p) {
                                if (task.job->cancelled->load() || task.job->identity.expired()) break;
                                hybrid.ok[p] = task.shared_page->renderer.render_pass_affine(
                                    *task.d3d12, hybrid.passes[p], hybrid.local, hybrid.dpi,
                                    hybrid.width, hybrid.height, hybrid.slots[p]);
                            }
                        }
                    }
                    {
                        std::lock_guard<std::mutex> lock(hybrid.mutex);
                        hybrid.ready = true;
                    }
                    hybrid.cv.notify_all();
                }
            }
        }
        if (SUCCEEDED(initialized)) CoUninitialize();
    }
};

struct SharpQueue {
    std::mutex mutex;
    std::condition_variable changed;
    std::shared_ptr<SharpJob> pending, active;
    std::unique_ptr<Surface> idle_renderer;
    std::unique_ptr<Scene> idle_scene;
    std::unique_ptr<Dx12TileRenderer> dx12;
    Dx12Worker dx12_worker;
    Dx12PagePlan page_plan;
    std::weak_ptr<char> dx12_identity;
    std::weak_ptr<char> idle_identity;
    float idle_dpi = 0;
    bool stop = false;
};

bool Surface::sharp_pending() const noexcept {
    return sharp_job_ && !sharp_job_->cancelled->load() &&
        !sharp_job_->ready.load(std::memory_order_acquire);
}

bool Surface::sharp_margin_pending() const noexcept {
    return sharp_pending() && sharp_job_->background;
}

std::unique_ptr<Scene> make_worker_scene(Surface* owner, const Scene& source) {
    auto result = std::make_unique<Scene>();
    result->owner = owner;
    result->data = source.data;
    result->replay = source.replay;
    result->scratch_cache = source.scratch_cache;
    result->recordable = source.recordable;
    result->needs_backdrop_recovery = source.needs_backdrop_recovery;
    result->dx12_full_page = source.dx12_full_page;
    result->dx12_plan = source.dx12_plan;
    return result;
}

// Estimate replay cost from a bounded sample of the retained scene. This plan
// changes only target boundaries; the ordered replay still owns all clipping,
// antialiasing borders, and transparency decisions.
struct GpuTileOrchestrator {
    static UINT32 motion_lod(const Scene& scene, UINT32 motion) noexcept {
        // Workload thresholds, independent of monitor refresh / target FPS.
        if (!motion || !scene.dx12_full_page || !scene.data || !scene.data->ink_page.empty()) return 0;
        const auto paths = scene.data->dx12_path_fills;
        if (paths < 256) return 0;
        return (motion >= 2 || paths >= 4096) ? 2u : 1u;
    }
    static void plan_regions(const Scene& scene, SharpJob& job,
                             const std::vector<D2D1_RECT_U>& uncovered);
    static Dx12Pass select_dx12_pass(const Scene& scene, const TilePlan& plan,
        const SpdfD2DTransform& transform, float dpi, UINT32 width, UINT32 height) noexcept;
};

void GpuTileOrchestrator::plan_regions(const Scene& scene, SharpJob& job,
        const std::vector<D2D1_RECT_U>& uncovered) {
    if (uncovered.empty() || !scene.replay || job.regions.size() <= 1) return;
    const auto& commands = scene.data->commands;
    // Very long streams with nested composition keep their established
    // progressive grid and its raster boundaries.
    if (commands.size() >= LARGE_SCENE_COMMANDS) return;
    // Bound working surfaces for pages which can hold several live captures
    // per tile. A wider strip can still fit in the same pixel budget.
    const auto max_pixels = commands.size() >= 8 * 1024 ? 512u * 512u : 768u * 768u;
    const auto& replay = *scene.replay;
    constexpr std::size_t samples = 192;
    const auto step = (std::max)(std::size_t{1}, (commands.size() + samples - 1) / samples);
    struct CostSample { D2D1_RECT_F bounds; unsigned weight; };
    std::array<CostSample, samples> costs;
    std::size_t count = 0;
    const auto to_pixels = job.dpi / 96.f;
    const auto& t = job.transform;
    const auto matrix = D2D1::Matrix3x2F(t.m11 * to_pixels, t.m12 * to_pixels,
        t.m21 * to_pixels, t.m22 * to_pixels, t.dx * to_pixels + float(job.margin),
        t.dy * to_pixels + float(job.margin));
    for (std::size_t i = step / 2; i < commands.size(); i += step) {
        auto bounds = replay.command_bounds[i];
        const auto scope = replay.scope_at[i];
        const auto type = commands[i].command.type;
        unsigned weight = 1;
        if (scope != UINT32_MAX) {
            bounds = replay.scopes[scope].bounds;
            weight = (type == SPDF_D2D_SCENE_COMPOSITE_PUSH ||
                      type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH ||
                      type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN) ? 6u : 2u;
        } else if (type == SPDF_D2D_SCENE_MESH || type == SPDF_D2D_SCENE_PATTERN ||
                   type == SPDF_D2D_SCENE_LINEAR_GRADIENT || type == SPDF_D2D_SCENE_RADIAL_GRADIENT) {
            weight = 3;
        }
        if (!(bounds.left <= bounds.right && bounds.top <= bounds.bottom)) continue;
        costs[count++] = {transformed_rect(bounds, matrix), weight};
    }
    if (count == 0) return;

    const auto cost = [&](const D2D1_RECT_U& rect) {
        unsigned total = 0;
        constexpr auto guard = float(2 * SHARP_TILE_BORDER);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& item = costs[i];
            if (item.bounds.left <= float(rect.right) + guard && item.bounds.right >= float(rect.left) - guard &&
                    item.bounds.top <= float(rect.bottom) + guard && item.bounds.bottom >= float(rect.top) - guard)
                total += item.weight;
        }
        return total;
    };
    std::vector<D2D1_RECT_U> planned;
    planned.reserve(job.regions.size());
    // Preserve the fast first visible tile even when a larger target would
    // reduce total replay. Adapt the remaining work after this tile.
    const auto first_tile = job.regions.front();
    planned.push_back(first_tile);
    const auto split = [&](auto&& visit, const D2D1_RECT_U& region, unsigned weight) -> void {
        const auto width = region.right - region.left, height = region.bottom - region.top;
        const bool too_large = width > 1024 || height > 1024 || std::uint64_t(width) * height > max_pixels;
        if (!too_large && (weight < 40 || (width < 384 && height < 384))) {
            planned.push_back(region);
            return;
        }
        unsigned best = UINT_MAX, first_cost = 0, second_cost = 0;
        D2D1_RECT_U first{}, second{};
        for (const auto horizontal : {true, false}) {
            const auto extent = horizontal ? width : height;
            if (extent < 384 || (too_large && extent < (std::max)(width, height) / 2)) continue;
            auto a = region, b = region;
            if (horizontal) a.right = b.left = region.left + width / 2;
            else a.bottom = b.top = region.top + height / 2;
            const auto a_cost = cost(a), b_cost = cost(b);
            const auto slowest = (std::max)(a_cost, b_cost);
            // Split dense local detail when both children get cheaper. When
            // both would replay the same wide group, keep the larger target.
            if (!too_large && (slowest * 5 > weight * 4 || (a_cost + b_cost) * 5 > weight * 6)) continue;
            const auto score = 2 * slowest + a_cost + b_cost;
            if (score >= best) continue;
            best = score;
            first = a; second = b;
            first_cost = a_cost; second_cost = b_cost;
        }
        if (best == UINT_MAX) { planned.push_back(region); return; }
        visit(visit, first, first_cost);
        visit(visit, second, second_cost);
    };
    const auto split_region = [&](const D2D1_RECT_U& region) {
        if (region.left < region.right && region.top < region.bottom) split(split, region, cost(region));
    };
    for (const auto& region : uncovered) {
        const auto left = (std::max)(region.left, first_tile.left);
        const auto top = (std::max)(region.top, first_tile.top);
        const auto right = (std::min)(region.right, first_tile.right);
        const auto bottom = (std::min)(region.bottom, first_tile.bottom);
        if (left >= right || top >= bottom) { split_region(region); continue; }
        split_region(D2D1::RectU(region.left, region.top, region.right, top));
        split_region(D2D1::RectU(region.left, bottom, region.right, region.bottom));
        split_region(D2D1::RectU(region.left, top, left, bottom));
        split_region(D2D1::RectU(right, top, region.right, bottom));
    }
    if (planned.size() > job.regions.size()) {
        const auto replay_cost = [&](const std::vector<D2D1_RECT_U>& regions) {
            std::uint64_t total = 0;
            for (const auto& region : regions) total += cost(region);
            return total;
        };
        // More submissions only pay off when they save enough repeated work.
        if (replay_cost(planned) * 10 > replay_cost(job.regions) * 9) return;
    }
    const auto distance = [&](const D2D1_RECT_U& rect) {
        const auto x = (rect.left + rect.right) * .5f - job.width * .5f;
        const auto y = (rect.top + rect.bottom) * .5f - job.height * .5f;
        return x * x + y * y;
    };
    std::stable_sort(planned.begin() + 1, planned.end(), [&](const auto& a, const auto& b) {
        return distance(a) < distance(b);
    });
    job.regions.swap(planned);
}

Dx12Pass GpuTileOrchestrator::select_dx12_pass(const Scene& scene, const TilePlan& plan,
        const SpdfD2DTransform& transform, float dpi, UINT32 width, UINT32 height) noexcept {
    const auto policy = tile_backend_policy();
    if (policy == TileBackendPolicy::d2d || width > 1028 || height > 1028 ||
            !dx12_transform_supported(transform, dpi, policy) || !dx12_backend_available()) return {};
    return plan_dx12_pass(scene, plan, policy);
}

void run_sharp_queue(const std::shared_ptr<SharpQueue>& queue) noexcept {
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        std::shared_ptr<SharpJob> job;
        {
            std::unique_lock<std::mutex> lock(queue->mutex);
            queue->changed.wait(lock, [&] { return queue->stop || queue->pending; });
            if (queue->stop) break;
            job = std::move(queue->pending);
            queue->active = job;
        }
        if (!job->cancelled->load() && !job->identity.expired()) {
            const auto began = std::chrono::steady_clock::now();
            job->renderer->set_cancel_token(job->cancelled);
            const auto job_id = job->identity.lock();
            const bool new_scene = queue->dx12_identity.lock() != job_id;
            if (new_scene) {
                queue->dx12.reset();
                queue->page_plan = {};
                queue->dx12_identity = job->identity;
            }
            const auto& cache = job->scene->scratch_cache;
            LUID adapter{};
            LARGE_INTEGER driver{};
            const bool hardware_cache = cache && job->renderer->hardware_accelerated() &&
                job->renderer->adapter_luid(adapter);
            const auto* api = dx12_backend_available() ? &dx12_tile_api() : nullptr;
            const auto probe = hardware_cache && api ? api->probe : nullptr;
            const bool raster_cache = probe && probe(adapter.LowPart, adapter.HighPart) &&
                job->renderer->adapter_driver_version(driver);
            bool saved_raster = false;

            const auto& d3d12 = job->renderer->shared_d3d12();
            const bool use_page_dx12 = api && d3d12 && job->renderer->hardware_accelerated() &&
                api->page_open && api->page_render_direct && api->page_close;

            // A full native page has a direct DX12 draw even when the optional
            // sharpening job cannot reserve a slot. Never cache a D2D substitute.
            const bool native_page = job->renderer->is_dx12_native() &&
                job->scene->dx12_full_page && tile_backend_policy() != TileBackendPolicy::d2d;
            if (native_page && !use_page_dx12) {
                job->result = E_NOTIMPL;
            } else if (use_page_dx12) {
                const auto policy = tile_backend_policy();
                if (new_scene && policy != TileBackendPolicy::d2d) {
                    queue->page_plan = job->scene->dx12_plan.valid
                        ? job->scene->dx12_plan : plan_dx12_page(*job->scene, policy);
                }
                const bool page_has_dx12 = policy != TileBackendPolicy::d2d &&
                    queue->page_plan.valid && !queue->page_plan.spans.empty() &&
                    (native_page || policy != TileBackendPolicy::draw_calls || prepare_dx12_device(*job->renderer));

                const auto shared_page = get_shared_dx12_page(*job->scene);
                if (page_has_dx12 && shared_page) {
                    queue->dx12_worker.start();
                    Dx12Worker::Task prep;
                    prep.type = Dx12Worker::Task::Prepare;
                    prep.job = job;
                    prep.d3d12 = d3d12;
                    prep.shared_page = shared_page;
                    prep.identity = job_id;
                    prep.scene_data = job->scene->data;
                    prep.scene_replay = job->scene->replay;
                    prep.scratch_cache = job->scene->scratch_cache;
                    prep.needs_backdrop_recovery = job->scene->needs_backdrop_recovery;
                    prep.page_plan = queue->page_plan;
                    queue->dx12_worker.enqueue(std::move(prep));
                }

                struct RegionWork {
                    D2D1_RECT_U region{};
                    SpdfD2DTransform local{};
                    UINT32 pixel_width = 0, pixel_height = 0;
                    bool planned = false;
                    TilePlan plan;
                    std::vector<TileDx12Pass> passes;
                    bool dispatched_pure = false;
                };

                std::vector<RegionWork> work;
                std::shared_ptr<PureDx12Sync> pure_sync;
                try {
                    work.resize(job->regions.size());
                    if (page_has_dx12) pure_sync = std::make_shared<PureDx12Sync>();
                } catch (...) {
                    job->result = E_OUTOFMEMORY;
                }

                const bool pure_fast_path = page_has_dx12 &&
                    queue->page_plan.spans.size() == 1 &&
                    queue->page_plan.spans.front().is_full_page &&
                    dx12_transform_supported(job->transform, job->dpi, policy);
                if (dx12_only() && !pure_fast_path && SUCCEEDED(job->result))
                    job->result = DXGI_ERROR_UNSUPPORTED;
                if (!pure_fast_path && !job->scene->replay && SUCCEEDED(job->result)) {
                    try { ensure_replay_index(job->scene.get()); }
                    catch (...) { job->result = E_OUTOFMEMORY; }
                }

                const auto tile_paper_clear = [&](const SpdfD2DTransform& local, UINT32 pw, UINT32 ph) noexcept -> bool {
                    if (job->scene->data->commands.empty()) return false;
                    const auto& paper = job->scene->data->commands.front().command;
                    if (!dx12_detail::is_opaque_white_paper(paper)) return false;
                    const float to_px = job->dpi / 96.0f;
                    const float m11 = local.m11 * to_px, m12 = local.m12 * to_px;
                    const float m21 = local.m21 * to_px, m22 = local.m22 * to_px;
                    const float dx = local.dx * to_px, dy = local.dy * to_px;
                    const float det = m11 * m22 - m12 * m21;
                    if (!std::isfinite(det) || std::fabs(det) <= 1e-12f) return false;
                    const float i11 = m22 / det, i12 = -m12 / det, i21 = -m21 / det, i22 = m11 / det;
                    const float ox = -(i11 * dx + i21 * dy), oy = -(i12 * dx + i22 * dy);
                    const float cx[2] = {0.0f, static_cast<float>(pw)};
                    const float cy[2] = {0.0f, static_cast<float>(ph)};
                    for (int yi = 0; yi < 2; ++yi) {
                        for (int xi = 0; xi < 2; ++xi) {
                            const float px = ox + cx[xi] * i11 + cy[yi] * i21;
                            const float py = oy + cx[xi] * i12 + cy[yi] * i22;
                            if (px < paper.values[0] || px > paper.values[2] ||
                                    py < paper.values[1] || py > paper.values[3]) {
                                return false;
                            }
                        }
                    }
                    return true;
                };

                std::vector<Dx12Worker::PureBatchItem> pure_batch;
                const auto flush_pure_batch = [&]() {
                    if (pure_batch.empty()) return;
                    const auto count = pure_batch.size();
                    {
                        std::lock_guard<std::mutex> lock(pure_sync->mutex);
                        pure_sync->pending += count;
                    }
                    Dx12Worker::Task task;
                    task.type = Dx12Worker::Task::RenderPureBatch;
                    task.job = job;
                    task.d3d12 = d3d12;
                    task.shared_page = shared_page;
                    task.pure_sync = pure_sync;
                    task.pure_batch = std::move(pure_batch);
                    pure_batch.clear();
                    try {
                        for (const auto& entry : task.pure_batch) {
                            work[entry.region_index].dispatched_pure = true;
                        }
                        queue->dx12_worker.enqueue(std::move(task));
                    } catch (...) {
                        for (const auto& entry : task.pure_batch) {
                            work[entry.region_index].dispatched_pure = false;
                        }
                        std::lock_guard<std::mutex> lock(pure_sync->mutex);
                        if (pure_sync->pending >= count) pure_sync->pending -= count;
                        else pure_sync->pending = 0;
                    }
                };

                const auto pool_budget = pure_fast_path ? job->renderer->tile_pool_budget() : 0;
                for (std::size_t r = 0; r < work.size() && SUCCEEDED(job->result); ++r) {
                    if (job->cancelled->load() || job->identity.expired()) break;
                    auto& rw = work[r];
                    rw.region = job->regions[r];
                    if (dx12_only() && (rw.region.left >= rw.region.right || rw.region.top >= rw.region.bottom ||
                        rw.region.right > job->width || rw.region.bottom > job->height ||
                        rw.region.right-rw.region.left > 1024 || rw.region.bottom-rw.region.top > 1024)) {
                        job->result = E_INVALIDARG;
                        break;
                    }
                    rw.pixel_width = rw.region.right - rw.region.left + 2 * SHARP_TILE_BORDER;
                    rw.pixel_height = rw.region.bottom - rw.region.top + 2 * SHARP_TILE_BORDER;
                    rw.local = job->transform;
                    rw.local.dx += (float(job->margin) + SHARP_TILE_BORDER - rw.region.left) * 96 / job->dpi;
                    rw.local.dy += (float(job->margin) + SHARP_TILE_BORDER - rw.region.top) * 96 / job->dpi;
                    if (pure_fast_path && rw.pixel_width <= 1028 && rw.pixel_height <= 1028) {
                        const auto& span = queue->page_plan.spans.front();
                        TileDx12Pass pass;
                        pass.dx12_begin = span.dx12_begin;
                        pass.dx12_end = span.dx12_end;
                        pass.sample_mode = span.sample_mode;
                        pass.is_pure_dx12 = true;
                        if (span.scene_begin == 0 &&
                                tile_paper_clear(rw.local, rw.pixel_width, rw.pixel_height) &&
                                pass.dx12_begin + 1 < pass.dx12_end) {
                            pass.clear_background = 0xffffffffu;
                            pass.dx12_begin += 1;
                        }
                        try { rw.passes.push_back(pass); }
                        catch (...) { rw.passes.clear(); }
                    } else {
                        if (dx12_only()) { job->result = DXGI_ERROR_UNSUPPORTED; break; }
                        if (!job->scene->replay) {
                            try { ensure_replay_index(job->scene.get()); }
                            catch (...) { job->result = E_FAIL; break; }
                        }
                        job->renderer->set_worker_target_size(rw.pixel_width, rw.pixel_height);
                        rw.planned = compile_tile_plan(job->renderer.get(), *job->scene, rw.local, rw.plan);
                        if (job->cancelled->load() || job->identity.expired()) break;
                        if (page_has_dx12 && rw.planned && rw.pixel_width <= 1028 && rw.pixel_height <= 1028 &&
                                dx12_transform_supported(rw.local, job->dpi, policy)) {
                            rw.passes = select_tile_dx12_passes(
                                queue->page_plan, *job->scene, rw.plan, policy,
                                rw.local, job->dpi, rw.pixel_width, rw.pixel_height);
                            if (GetEnvironmentVariableW(L"LEAFLET_DX12_TRACE", nullptr, 0)) {
                                std::fprintf(stderr, "DX12 tile[%zu]: plan=%d cmds=%zu passes=%zu pure=%d\n",
                                    r, rw.planned, rw.plan.commands.size(), rw.passes.size(),
                                    (!rw.passes.empty() && rw.passes.front().is_pure_dx12) ? 1 : 0);
                            }
                        }
                    }
                    if (rw.passes.size() == 1 && rw.passes.front().is_pure_dx12 && pure_sync && shared_page) {
                        if (auto slot = d3d12->acquire_tile(
                                rw.pixel_width, rw.pixel_height, job->dpi, pool_budget)) {
                            if (dx12_tile_api().page_render_batch_affine) {
                                Dx12Worker::PureBatchItem entry;
                                entry.region_index = r;
                                entry.region = rw.region;
                                entry.item.pass = rw.passes.front();
                                entry.item.local = rw.local;
                                entry.item.dpi = job->dpi;
                                entry.item.width = rw.pixel_width;
                                entry.item.height = rw.pixel_height;
                                entry.item.slot = std::move(slot);
                                try {
                                    pure_batch.push_back(std::move(entry));
                                    if (pure_batch.size() >= 4) flush_pure_batch();
                                } catch (...) {
                                    pure_batch.clear();
                                }
                            } else {
                                {
                                    std::lock_guard<std::mutex> lock(pure_sync->mutex);
                                    ++pure_sync->pending;
                                }
                                Dx12Worker::Task task;
                                task.type = Dx12Worker::Task::RenderPure;
                                task.job = job;
                                task.d3d12 = d3d12;
                                task.shared_page = shared_page;
                                task.region_index = r;
                                task.region = rw.region;
                                task.pure_pass = rw.passes.front();
                                task.pure_slot = std::move(slot);
                                task.local = rw.local;
                                task.dpi = job->dpi;
                                task.width = rw.pixel_width;
                                task.height = rw.pixel_height;
                                task.pure_sync = pure_sync;
                                try {
                                    queue->dx12_worker.enqueue(std::move(task));
                                    rw.dispatched_pure = true;
                                } catch (...) {
                                    std::lock_guard<std::mutex> lock(pure_sync->mutex);
                                    if (pure_sync->pending > 0) --pure_sync->pending;
                                }
                            }
                        }
                    }
                }
                flush_pure_batch();

                TilePlan remaining;
                const auto render_d2d_or_hybrid = [&](RegionWork& rw, bool allow_hybrid) {
                    if (FAILED(job->result) || job->cancelled->load() || job->identity.expired()) return;
                    if (dx12_only()) { job->result = E_FAIL; return; }
                    if (!job->scene->replay) {
                        try { ensure_replay_index(job->scene.get()); }
                        catch (...) { job->result = E_OUTOFMEMORY; return; }
                    }
                    if (!rw.planned) {
                        job->renderer->set_worker_target_size(rw.pixel_width, rw.pixel_height);
                        rw.planned = compile_tile_plan(job->renderer.get(), *job->scene, rw.local, rw.plan);
                        if (job->cancelled->load() || job->identity.expired()) return;
                    }
                    SharpTile tile;
                    tile.bounds = rw.region;
                    std::optional<RasterScratchKey> raster_key;
                    if (raster_cache && rw.planned && rw.passes.empty() && rw.plan.commands.size() >= 64) {
                        raster_key.emplace(*cache, adapter, driver, rw.local, job->dpi,
                            rw.pixel_width, rw.pixel_height);
                    }
                    const bool raster_hit = raster_key && load_scratch_raster(*job->renderer, *cache, *raster_key,
                        adapter, rw.pixel_width, rw.pixel_height, &tile.bitmap, &tile.shared_slot);
                    const auto tile_began = std::chrono::steady_clock::now();
                    if (raster_hit) {
                        tile.backend = 0u; // Scratch pixels have no recorded backend.
                    } else {
                        job->result = job->renderer->prepare_worker_target(rw.pixel_width, rw.pixel_height);
                        if (FAILED(job->result)) return;
                        const TilePlan* d2d_plan = rw.planned ? &rw.plan : nullptr;
                        (void)allow_hybrid;
                        if (SUCCEEDED(job->result)) {
                            try {
                                const auto* bind_plan = d2d_plan ? &d2d_plan->commands : nullptr;
                                job->result = bind_scene(job->scene.get(), bind_plan);
                            } catch (const std::bad_alloc&) {
                                job->result = E_OUTOFMEMORY;
                            } catch (...) {
                                job->result = E_FAIL;
                            }
                        }
                        if (SUCCEEDED(job->result) && !job->cancelled->load() && !job->identity.expired()) {
                            job->renderer->prepare_storage({});
                            if (d2d_plan) prepare_storage_plan(job->renderer.get(), job->scene.get(), rw.local, *d2d_plan);
                            job->result = job->renderer->begin_frame(0x00000000);
                        }
                        if (FAILED(job->result) || job->cancelled->load() || job->identity.expired()) {
                            return;
                        }
                        tile.backend = (rw.planned && rw.plan.commands.empty()) ? 0u : TILE_D2D;
                        job->result = replay_scene(job->renderer.get(), job->scene.get(), rw.local,
                            false, 0, SIZE_MAX, d2d_plan);
                        const auto ended = job->renderer->finish_worker(&tile.bitmap);
                        if (SUCCEEDED(job->result)) job->result = ended;
                        if (SUCCEEDED(job->result) && job->renderer->is_dx12_native() && tile.bitmap) {
                            ComPtr<ID2D1Bitmap1> readable;
                            D2D1_MAPPED_RECT mapped{};
                            if (SUCCEEDED(job->renderer->map_worker_bitmap(tile.bitmap.Get(), &readable, &mapped))) {
                                auto cpu = std::make_shared<Surface::CpuBitmap>();
                                cpu->width = rw.pixel_width;
                                cpu->height = rw.pixel_height;
                                const auto row_bytes = static_cast<std::size_t>(rw.pixel_width) * 4;
                                cpu->bgra.resize(row_bytes * rw.pixel_height);
                                for (UINT32 y = 0; y < rw.pixel_height; ++y) {
                                    std::memcpy(cpu->bgra.data() + static_cast<std::size_t>(y) * row_bytes,
                                                mapped.bits + static_cast<std::size_t>(y) * mapped.pitch,
                                                row_bytes);
                                }
                                readable->Unmap();
                                tile.cpu_fallback = std::move(cpu);
                            } else {
                                job->result = E_FAIL;
                            }
                        }
                    }
                    if (FAILED(job->result) || job->cancelled->load()) return;
                    ComPtr<ID2D1Bitmap1> to_save;
                    if (raster_key && !raster_hit && !saved_raster && tile.bitmap &&
                            std::chrono::steady_clock::now() - tile_began >= std::chrono::milliseconds(16)) {
                        to_save = tile.bitmap;
                        saved_raster = true;
                    }
                    if (job->renderer->is_dx12_native()) {
                        tile.bitmap.Reset();
                    }
                    try {
                        std::lock_guard<std::mutex> lock(job->tiles_mutex);
                        job->tiles.push_back(std::move(tile));
                        job->notify();
                    } catch (...) { job->result = E_OUTOFMEMORY; return; }
                    if (to_save && !job->cancelled->load())
                        store_scratch_raster(*job->renderer, *cache, *raster_key, to_save.Get());
                };

                for (auto& rw : work) {
                    if (FAILED(job->result) || job->cancelled->load() || job->identity.expired()) break;
                    if (!rw.dispatched_pure) {
                        if (native_page) { job->result = E_FAIL; break; }
                        render_d2d_or_hybrid(rw, true);
                    }
                }
                if (pure_sync) {
                    std::unique_lock<std::mutex> lock(pure_sync->mutex);
                    pure_sync->cv.wait(lock, [&] { return pure_sync->pending == 0; });
                    for (const auto idx : pure_sync->failed_indices) {
                        if (FAILED(job->result) || job->cancelled->load() || job->identity.expired()) break;
                        if (native_page) { job->result = E_FAIL; break; }
                        work[idx].passes.clear();
                        render_d2d_or_hybrid(work[idx], false);
                    }
                }
            } else {
                TilePlan plan, remaining;
                for (const auto& region : job->regions) {
                    if (FAILED(job->result) || job->cancelled->load() || job->identity.expired()) break;
                    const auto width = region.right - region.left;
                    const auto height = region.bottom - region.top;
                    job->result = job->renderer->prepare_worker_target(
                        width + 2 * SHARP_TILE_BORDER, height + 2 * SHARP_TILE_BORDER);
                    if (FAILED(job->result)) break;
                    auto local = job->transform;
                    local.dx += (float(job->margin) + SHARP_TILE_BORDER - region.left) * 96 / job->dpi;
                    local.dy += (float(job->margin) + SHARP_TILE_BORDER - region.top) * 96 / job->dpi;
                    const bool planned = compile_tile_plan(job->renderer.get(), *job->scene, local, plan);
                    if (job->cancelled->load() || job->identity.expired()) break;
                    SharpTile tile;
                    tile.bounds = region;
                    auto pass = api && planned && job->renderer->hardware_accelerated()
                        ? GpuTileOrchestrator::select_dx12_pass(*job->scene, plan, local,
                        job->dpi, width + 2 * SHARP_TILE_BORDER, height + 2 * SHARP_TILE_BORDER) : Dx12Pass{};
                    if (GetEnvironmentVariableW(L"LEAFLET_DX12_TRACE", nullptr, 0)) {
                        std::fprintf(stderr, "DX12 tile: plan=%d commands=%zu pass=%zu..%zu driver=%d runtime=%d\n",
                            planned, plan.commands.size(), pass.first, pass.end, job->renderer->hardware_accelerated(), dx12_backend_available());
                    }
                    // A cold DX12 device compiles its pipelines in the background.
                    // Draw this tile immediately through D2D until it is ready.
                    if (!pass.empty() && tile_backend_policy() == TileBackendPolicy::draw_calls &&
                            !prepare_dx12_device(*job->renderer)) pass = {};
                    const auto pixel_width = width + 2 * SHARP_TILE_BORDER;
                    const auto pixel_height = height + 2 * SHARP_TILE_BORDER;
                    std::optional<RasterScratchKey> raster_key;
                    if (raster_cache && planned && pass.empty() && plan.commands.size() >= 64) {
                        raster_key.emplace(*cache, adapter, driver, local, job->dpi, pixel_width, pixel_height);
                    }
                    const bool raster_hit = raster_key && load_scratch_raster(*job->renderer, *cache, *raster_key,
                        adapter, pixel_width, pixel_height, &tile.bitmap, &tile.shared_slot);
                    const auto tile_began = std::chrono::steady_clock::now();
                    ComPtr<ID2D1Bitmap1> dx12_bitmap;
                    std::shared_ptr<leaflet_d3d12::SharedTileSlot> dx12_slot;
                    if (!pass.empty()) {
                        if (!queue->dx12) queue->dx12.reset(new (std::nothrow) Dx12TileRenderer);
                        if (queue->dx12) queue->dx12->draw(*job->renderer, *job->scene, plan, pass, local,
                            job->dpi, width + 2 * SHARP_TILE_BORDER, height + 2 * SHARP_TILE_BORDER,
                            &dx12_bitmap, &dx12_slot);
                    }
                    if (raster_hit) {
                        tile.backend = 0u; // Scratch pixels have no recorded backend.
                    } else if (dx12_bitmap && pass.first == 0 && pass.end == plan.commands.size()) {
                        tile.bitmap = std::move(dx12_bitmap);
                        tile.shared_slot = std::move(dx12_slot);
                        tile.backend = TILE_DX12;
                    } else {
                        const auto* d2d_plan = planned ? &plan : nullptr;
                        if (dx12_bitmap) {
                            try {
                                remaining.commands.assign(plan.commands.begin(), plan.commands.begin() + pass.first);
                                remaining.commands.insert(remaining.commands.end(), plan.commands.begin() + pass.end,
                                    plan.commands.end());
                                d2d_plan = &remaining;
                            } catch (const std::bad_alloc&) {
                                dx12_bitmap.Reset();
                                dx12_slot.reset();
                            }
                        }
                        // Bind only commands selected for this tile, or the complete
                        // scene when a balanced tile plan could not be built.
                        try {
                            job->result = bind_scene(job->scene.get(), d2d_plan ? &d2d_plan->commands : nullptr);
                        } catch (const std::bad_alloc&) {
                            job->result = E_OUTOFMEMORY;
                        } catch (...) {
                            job->result = E_FAIL;
                        }
                        if (FAILED(job->result) || job->cancelled->load() || job->identity.expired()) break;
                        job->renderer->prepare_storage({});
                        if (d2d_plan) prepare_storage_plan(job->renderer.get(), job->scene.get(), local, *d2d_plan);
                        job->result = job->renderer->begin_frame(0x00000000);
                        if (FAILED(job->result)) break;
                        tile.backend = (planned && plan.commands.empty()) ? 0u : TILE_D2D;
                        job->result = replay_scene(job->renderer.get(), job->scene.get(), local,
                            false, 0, dx12_bitmap ? pass.first : SIZE_MAX, d2d_plan);
                        if (dx12_bitmap && SUCCEEDED(job->result)) {
                            job->renderer->composite_worker_tile(dx12_bitmap.Get());
                            tile.backend |= TILE_DX12;
                            job->result = replay_scene(job->renderer.get(), job->scene.get(), local,
                                false, pass.first, SIZE_MAX, d2d_plan);
                        }
                        const auto ended = job->renderer->finish_worker(&tile.bitmap);
                        if (SUCCEEDED(job->result)) job->result = ended;
                    }
                    if (FAILED(job->result) || job->cancelled->load()) break;
                    ComPtr<ID2D1Bitmap1> to_save;
                    if (raster_key && !raster_hit && !saved_raster &&
                            std::chrono::steady_clock::now() - tile_began >= std::chrono::milliseconds(16)) {
                        to_save = tile.bitmap;
                        saved_raster = true;
                    }
                    try {
                        std::lock_guard<std::mutex> lock(job->tiles_mutex);
                        job->tiles.push_back(std::move(tile));
                        job->notify();
                    } catch (...) { job->result = E_OUTOFMEMORY; break; }
                    if (to_save && !job->cancelled->load())
                        store_scratch_raster(*job->renderer, *cache, *raster_key, to_save.Get());
                }
            }
            job->replay_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - began).count();
        }
        {
            std::lock_guard<std::mutex> lock(queue->mutex);
            if (!queue->stop && SUCCEEDED(job->result) && !job->cancelled->load() && !job->identity.expired()) {
                // One context-owned scene only. Never share mutable brushes
                // between an active job and the foreground thread.
                job->renderer->park_worker();
                queue->idle_scene = std::move(job->scene);
                queue->idle_renderer = std::move(job->renderer);
                queue->idle_identity = job->identity;
                queue->idle_dpi = job->dpi;
            }
            queue->active.reset();
        }
        job->scene.reset();
        job->renderer.reset();
        job->finish();
    }
    queue->dx12_worker.shutdown();
    if (SUCCEEDED(initialized)) CoUninitialize();
}

Surface::~Surface() {
    cancel_sharp();
    for (const auto& queue : {sharp_queue_, margin_queue_}) {
        if (!queue) continue;
        {
            std::lock_guard<std::mutex> lock(queue->mutex);
            queue->stop = true;
            queue->pending.reset();
        }
        queue->changed.notify_one();
    }
    if (d3d12_ && !worker_context_) {
        release_swap_targets();
        scene_rasters_.clear();
        compositor_.reset();
        if (d3d12_.use_count() == 1) {
            d3d12_->clear_tile_pool();
            d3d12_->drain_all_queues();
        }
    }
}

void Surface::cancel_sharp() noexcept {
    if (sharp_job_) sharp_job_->cancelled->store(true);
    sharp_job_.reset();
    for (const auto& queue : {sharp_queue_, margin_queue_}) {
        if (!queue) continue;
        std::lock_guard<std::mutex> lock(queue->mutex);
        if (queue->active) queue->active->cancelled->store(true);
        if (queue->pending) queue->pending->cancelled->store(true);
        queue->pending.reset();
    }
}

void forget_worker_scene(const Scene* scene) noexcept {
    for (const auto& weak : {scene->worker_queue, scene->margin_queue}) {
        const auto queue = weak.lock();
        if (!queue) continue;
        std::lock_guard<std::mutex> lock(queue->mutex);
        if (queue->active && queue->active->identity.lock() == scene->identity)
            queue->active->cancelled->store(true);
        if (queue->pending && queue->pending->identity.lock() == scene->identity)
            queue->pending->cancelled->store(true);
        if (queue->idle_identity.lock() == scene->identity) {
            queue->idle_scene.reset();
            queue->idle_renderer.reset();
            queue->idle_identity.reset();
        }
    }
}

bool Surface::sharp_offset(Scene* scene, const SpdfD2DTransform& t, const SceneRaster& raster,
        float& dx, float& dy) const noexcept {
    if (!raster.sharp || raster.identity.lock() != scene->identity || raster.dpi != dpi_ ||
            raster.transform.m11 != t.m11 || raster.transform.m12 != t.m12 ||
            raster.transform.m21 != t.m21 || raster.transform.m22 != t.m22) return false;
    dx = (t.dx - raster.transform.dx) * (dpi_ / 96);
    dy = (t.dy - raster.transform.dy) * (dpi_ / 96);
    if (std::abs(dx - std::round(dx)) > .002f || std::abs(dy - std::round(dy)) > .002f) return false;
    dx = std::round(dx);
    dy = std::round(dy);
    return true;
}

bool Surface::import_sharp() noexcept {
    if (!sharp_job_ || sharp_job_->cancelled->load() || sharp_job_->identity.expired() ||
            sharp_job_->imported || FAILED(sharp_job_->import_result)) return false;
    auto& job = *sharp_job_;
    std::vector<SharpTile> completed;
    {
        std::lock_guard<std::mutex> lock(job.tiles_mutex);
        completed.swap(job.tiles);
    }
    bool changed = false;
    const bool use_dx12_atlas = dx12_native_ && !worker_context_ && compositor_;
    try {
        if (use_dx12_atlas) {
            if (!completed.empty() && !job.dx12_atlas) {
                job.import_result = compositor_->create_texture_2d(
                    job.width, job.height, DXGI_FORMAT_B8G8R8A8_UNORM,
                    D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, job.dx12_atlas);
            }
            std::vector<leaflet_d3d12::TileCopyItem> batch_items;
            std::vector<std::shared_ptr<leaflet_d3d12::SharedTileSlot>> batch_slots;
            batch_items.reserve(completed.size());
            batch_slots.reserve(completed.size());
            for (auto& tile : completed) {
                if (FAILED(job.import_result)) break;
                const UINT32 copy_w = tile.bounds.right - tile.bounds.left;
                const UINT32 copy_h = tile.bounds.bottom - tile.bounds.top;
                if (tile.shared_slot && tile.shared_slot->d3d12_resource) {
                    leaflet_d3d12::TileCopyItem item;
                    item.src = tile.shared_slot->d3d12_resource.Get();
                    item.src_x = SHARP_TILE_BORDER;
                    item.src_y = SHARP_TILE_BORDER;
                    item.dst_x = tile.bounds.left;
                    item.dst_y = tile.bounds.top;
                    item.w = copy_w;
                    item.h = copy_h;
                    item.copy_fence_value = tile.shared_slot->copy_fence_value;
                    batch_items.push_back(item);
                    batch_slots.push_back(std::move(tile.shared_slot));
                } else if (tile.cpu_fallback) {
                    const auto& cpu = *tile.cpu_fallback;
                    const std::size_t row_bytes = static_cast<std::size_t>(cpu.width) * 4;
                    const auto* src_ptr = cpu.bgra.data() +
                        (static_cast<std::size_t>(SHARP_TILE_BORDER) * cpu.width + SHARP_TILE_BORDER) * 4;
                    job.import_result = compositor_->upload_subrect(
                        *job.dx12_atlas, tile.bounds.left, tile.bounds.top,
                        src_ptr, copy_w, copy_h, static_cast<UINT32>(row_bytes));
                } else {
                    job.import_result = E_FAIL;
                }
                if (SUCCEEDED(job.import_result)) {
                    job.coverage.push_back(tile.bounds);
                    job.tile_backends |= tile.backend;
                    changed = true;
                }
            }
            if (!batch_items.empty() && SUCCEEDED(job.import_result) && job.dx12_atlas) {
                std::uint64_t sig = 0;
                job.import_result = compositor_->copy_tiles_batch(
                    *job.dx12_atlas, batch_items.data(), batch_items.size(), &sig, batch_slots);
                if (SUCCEEDED(job.import_result)) {
                    for (const auto& s : batch_slots) s->graphics_fence_value = sig;
                }
            }
        } else {
            if (!completed.empty() && !job.bitmap) {
                const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_, dpi_);
                job.import_result = d2d_context_->CreateBitmap(D2D1::SizeU(job.width, job.height),
                    nullptr, 0, properties, &job.bitmap);
            }
            for (auto& tile : completed) {
                if (FAILED(job.import_result)) break;
                const auto destination = D2D1::Point2U(tile.bounds.left, tile.bounds.top);
                const auto source = D2D1::RectU(SHARP_TILE_BORDER, SHARP_TILE_BORDER,
                    SHARP_TILE_BORDER + tile.bounds.right - tile.bounds.left,
                    SHARP_TILE_BORDER + tile.bounds.bottom - tile.bounds.top);
                job.import_result = job.bitmap->CopyFromBitmap(&destination, tile.bitmap.Get(), &source);
                if (SUCCEEDED(job.import_result)) {
                    job.coverage.push_back(tile.bounds);
                    job.tile_backends |= tile.backend;
                    changed = true;
                }
                tile.shared_slot.reset();
            }
        }
    } catch (...) { job.import_result = E_OUTOFMEMORY; }
    if (!job.ready.load(std::memory_order_acquire) || FAILED(job.result) ||
            FAILED(job.import_result) || (!job.bitmap && !job.dx12_atlas)) return changed;
    // The worker can finish while this poll is importing the preceding tile.
    if (job.coverage.size() != job.tile_count) return changed;
    SceneRaster raster;
    raster.identity = sharp_job_->identity;
    raster.bitmap = sharp_job_->bitmap;
    raster.dx12_texture = sharp_job_->dx12_atlas;
    raster.transform = sharp_job_->transform;
    raster.dpi = sharp_job_->dpi;
    raster.bytes = static_cast<std::uint64_t>(sharp_job_->width) * sharp_job_->height * 4;
    raster.used = ++raster_clock_;
    raster.replay_ms = job.replay_ms;
    raster.sharp = true;
    raster.margin = job.margin;
    raster.tile_backends = job.tile_backends;
    const auto& t = raster.transform;
    if (t.m12 == 0 && t.m21 == 0 && t.m11 > 0 && t.m22 > 0) {
        const auto margin = raster.margin * 96.0f / raster.dpi;
        const auto size = raster.dip_size(raster.dpi);
        raster.coverage = D2D1::RectF((-margin - t.dx) / t.m11, (-margin - t.dy) / t.m22,
            (size.width - margin - t.dx) / t.m11, (size.height - margin - t.dy) / t.m22);
    }
    const auto budget = scene_cache_budget();
    scene_rasters_.erase(std::remove_if(scene_rasters_.begin(), scene_rasters_.end(),
        [](const SceneRaster& entry) { return entry.identity.expired(); }), scene_rasters_.end());
    auto used = raster.bytes;
    for (const auto& entry : scene_rasters_) used += entry.bytes;
    while (used > budget && !scene_rasters_.empty()) {
        auto oldest = std::min_element(scene_rasters_.begin(), scene_rasters_.end(),
            [](const SceneRaster& a, const SceneRaster& b) { return a.retention_priority() < b.retention_priority(); });
        used -= oldest->bytes;
        scene_rasters_.erase(oldest);
    }
    try {
        scene_rasters_.push_back(std::move(raster));
        sharp_job_->imported = true;
        sharp_job_->bitmap.Reset();
        sharp_job_->dx12_atlas.reset();
    }
    catch (const std::bad_alloc&) { /* Preserve the fast frame. */ }
    return changed;
}

HRESULT Surface::draw_sharp_partial(Scene* scene, const SpdfD2DTransform& t) noexcept {
    import_sharp();
    if (!drawing_) return S_FALSE;
    // Overlay only the opaque page interior. Repainting a translucent page
    // edge over the fast frame would apply its coverage twice; other pages
    // behind transparent parts of this viewport atlas must also stay intact.
    if (t.m12 != 0 || t.m21 != 0 || scene->data->commands.empty()) return S_FALSE;
    const auto& background = scene->data->commands.front().command;
    if (background.type != SPDF_D2D_SCENE_FILL_RECT || background.flags != 0 ||
            background.uint_values[0] != 0xffffffff) return S_FALSE;
    const auto ratio = dpi_ / 96;
    const auto page = transformed_rect(D2D1::RectF(background.values[0], background.values[1],
        background.values[2], background.values[3]), D2D1::Matrix3x2F(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy));
    const auto interior = D2D1::RectF((std::ceil(page.left * ratio) + 1) / ratio,
        (std::ceil(page.top * ratio) + 1) / ratio,
        (std::floor(page.right * ratio) - 1) / ratio,
        (std::floor(page.bottom * ratio) - 1) / ratio);
    if (interior.right <= interior.left || interior.bottom <= interior.top) return S_FALSE;
    const bool use_dx12 = dx12_native_ && !worker_context_ && compositor_;
    if (use_dx12 && d2d_frame_active_ && FAILED(flush_d2d_frame_to_dx12())) return E_FAIL;
    const auto size = use_dx12
        ? D2D1::SizeF(compositor_->width() * 96.0f / dpi_, compositor_->height() * 96.0f / dpi_)
        : target_->GetSize();
    bool drawn = false;
    // Older frames can immediately sharpen the overlapping part of a new
    // viewport, even before the refinement request's idle timer fires.
    SceneRaster* best = nullptr;
    float best_area = 0, best_x = 0, best_y = 0;
    for (auto& raster : scene_rasters_) {
        float dx, dy;
        if (!sharp_offset(scene, t, raster, dx, dy)) continue;
        const auto x = (dx - raster.margin) / ratio, y = (dy - raster.margin) / ratio;
        const auto dimensions = raster.dip_size(dpi_);
        const auto width = (std::min)({size.width, interior.right, x + dimensions.width}) -
            (std::max)({0.0f, interior.left, x});
        const auto height = (std::min)({size.height, interior.bottom, y + dimensions.height}) -
            (std::max)({0.0f, interior.top, y});
        const auto area = width > 0 && height > 0 ? width * height : 0;
        if (area > best_area || (area > 0 && area == best_area && best && raster.used > best->used)) {
            best = &raster; best_area = area; best_x = x; best_y = y;
        }
    }
    if (use_dx12) {
        const LONG int_l = static_cast<LONG>(std::lround(interior.left * ratio));
        const LONG int_t = static_cast<LONG>(std::lround(interior.top * ratio));
        const LONG int_r = static_cast<LONG>(std::lround(interior.right * ratio));
        const LONG int_b = static_cast<LONG>(std::lround(interior.bottom * ratio));
        compositor_->set_scissor(int_l, int_t, int_r, int_b);
        if (best && best->dx12_texture) {
            const auto dims = best->dip_size(dpi_);
            const SpdfD2DTransform bt{1.0f, 0.0f, 0.0f, 1.0f, best_x, best_y};
            if (SUCCEEDED(compositor_->draw_texture(
                    best->dx12_texture, bt, dpi_, 0.0f, 0.0f, dims.width, dims.height, 1.0f, false))) {
                best->used = ++raster_clock_;
                drawn_tile_backends_ |= best->tile_backends;
                drawn = true;
            }
        }
        if (sharp_job_) {
            const auto& job = *sharp_job_;
            SceneRaster partial;
            partial.identity = job.identity;
            partial.transform = job.transform;
            partial.dpi = job.dpi;
            partial.sharp = true;
            float dx = 0, dy = 0;
            if (job.dx12_atlas && !job.cancelled->load() && job.identity.lock() == scene->identity &&
                    sharp_offset(scene, t, partial, dx, dy)) {
                const float ox = (dx - job.margin) / ratio;
                const float oy = (dy - job.margin) / ratio;
                const SpdfD2DTransform jt{1.0f, 0.0f, 0.0f, 1.0f, ox, oy};
                const float jw = static_cast<float>(job.dx12_atlas->width) / ratio;
                const float jh = static_cast<float>(job.dx12_atlas->height) / ratio;
                for (const auto& r : job.coverage) {
                    const LONG rl = (std::max)(int_l, static_cast<LONG>(std::lround(ox * ratio + r.left)));
                    const LONG rt = (std::max)(int_t, static_cast<LONG>(std::lround(oy * ratio + r.top)));
                    const LONG rr = (std::min)(int_r, static_cast<LONG>(std::lround(ox * ratio + r.right)));
                    const LONG rb = (std::min)(int_b, static_cast<LONG>(std::lround(oy * ratio + r.bottom)));
                    if (rr <= rl || rb <= rt) continue;
                    compositor_->set_scissor(rl, rt, rr, rb);
                    if (SUCCEEDED(compositor_->draw_texture(
                            job.dx12_atlas, jt, dpi_, 0.0f, 0.0f, jw, jh, 1.0f, false))) {
                        drawn_tile_backends_ |= job.tile_backends;
                        drawn = true;
                    }
                }
            }
        }
        compositor_->reset_scissor();
        const auto result = set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
        return FAILED(result) ? result : (drawn ? S_OK : S_FALSE);
    }
    d2d_context_->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d_context_->PushAxisAlignedClip(interior, D2D1_ANTIALIAS_MODE_ALIASED);
    if (best) {
        // A single best overlap avoids repeatedly painting hundreds of old
        // viewports while panning. The job can still copy from every atlas.
        d2d_context_->SetTransform(D2D1::Matrix3x2F::Translation(best_x, best_y));
        d2d_context_->DrawBitmap(best->bitmap.Get(), nullptr, 1, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        best->used = ++raster_clock_;
        drawn_tile_backends_ |= best->tile_backends;
        drawn = true;
    }
    if (sharp_job_) {
        const auto& job = *sharp_job_;
        SceneRaster partial;
        partial.identity = job.identity;
        partial.transform = job.transform;
        partial.dpi = job.dpi;
        partial.sharp = true;
        float dx = 0, dy = 0;
        if (job.bitmap && !job.cancelled->load() && job.identity.lock() == scene->identity &&
                sharp_offset(scene, t, partial, dx, dy)) {
            d2d_context_->SetTransform(D2D1::Matrix3x2F::Translation((dx - job.margin) / ratio, (dy - job.margin) / ratio));
            for (const auto& r : job.coverage) {
                const auto rect = D2D1::RectF(r.left / ratio, r.top / ratio, r.right / ratio, r.bottom / ratio);
                d2d_context_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED);
                d2d_context_->DrawBitmap(job.bitmap.Get(), nullptr, 1, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
                d2d_context_->PopAxisAlignedClip();
                drawn_tile_backends_ |= job.tile_backends;
                drawn = true;
            }
        }
    }
    d2d_context_->PopAxisAlignedClip();
    const auto result = set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
    return FAILED(result) ? result : (drawn ? S_OK : S_FALSE);
}

HRESULT Surface::draw_sharp(Scene* scene, const SpdfD2DTransform& t) noexcept {
    import_sharp();
    const bool use_dx12 = dx12_native_ && !worker_context_ && compositor_;
    const auto size = use_dx12
        ? D2D1::SizeF(compositor_->width() * 96.0f / dpi_, compositor_->height() * 96.0f / dpi_)
        : target_->GetSize();
    const auto ratio = dpi_ / 96;
    for (auto& raster : scene_rasters_) {
        float dx, dy;
        if (!sharp_offset(scene, t, raster, dx, dy)) continue;
        // Keep the border separate from large page translations to avoid
        // losing subpixel precision when zoomed pages have large coordinates.
        const auto x = (std::round(dx) - raster.margin) / ratio;
        const auto y = (std::round(dy) - raster.margin) / ratio;
        const auto pixels = raster.dip_size(dpi_);
        if (x > 0 || y > 0 || x + pixels.width < size.width || y + pixels.height < size.height) continue;
        if (drawing_) {
            if (use_dx12 && raster.dx12_texture) {
                if (d2d_frame_active_ && FAILED(flush_d2d_frame_to_dx12())) return E_FAIL;
                const SpdfD2DTransform bt{1.0f, 0.0f, 0.0f, 1.0f, x, y};
                const HRESULT hr = compositor_->draw_texture(
                    raster.dx12_texture, bt, dpi_, 0.0f, 0.0f, pixels.width, pixels.height, 1.0f, false);
                if (FAILED(hr)) return hr;
            } else {
                if (dx12_frame_direct() && FAILED(enter_d2d_frame())) return E_FAIL;
                d2d_context_->SetTransform(D2D1::Matrix3x2F::Translation(x, y));
                d2d_context_->DrawBitmap(raster.bitmap.Get(), nullptr, 1,
                    D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            }
            raster.used = ++raster_clock_;
            drawn_tile_backends_ |= raster.tile_backends;
            return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
        }
        return S_OK;
    }
    return S_FALSE;
}

HRESULT Surface::request_sharp(Scene* scene, const SpdfD2DTransform& t) noexcept {
    const bool use_dx12 = dx12_native_ && !worker_context_ && compositor_;
    if (drawing_ || (!target_ && !use_dx12) || scene->owner != this) return E_INVALIDARG;
    if (!std::isfinite(t.m11) || !std::isfinite(t.m12) || !std::isfinite(t.m21) ||
            !std::isfinite(t.m22) || !std::isfinite(t.dx) || !std::isfinite(t.dy)) return E_INVALIDARG;
    const auto policy = tile_backend_policy();
    // The async compositor has no inline replay path for small recordable pages.
    // They need the worker even when the legacy draw-count threshold is not met.
    if (scene->recordable && !(use_dx12 && compositor_->worker_enabled()) && !(hardware_accelerated() && policy != TileBackendPolicy::d2d &&
            dx12_transform_supported(t, dpi_, policy) && dx12_backend_available() &&
            scene->data->dx12_path_fills >= (policy == TileBackendPolicy::prefer_dx12 ? 1 :
                (policy == TileBackendPolicy::draw_calls ? DX12_MIN_FILLS : DX12_FLAT_PATH_FILLS))))
        return S_FALSE;
    import_sharp();
    // Start replacing the atlas while half its margin is still available.
    // The existing sharp image remains usable during this background work.
    const auto target_size = use_dx12
        ? D2D1::SizeU(compositor_->width(), compositor_->height())
        : target_->GetPixelSize();
    const auto guard = float(SHARP_ATLAS_MARGIN / 2);
    // A sub-tile viewport keeps the original padded replay so blend and clip
    // operations at fractional DPI see their usual surrounding pixels.
    UINT32 margin = target_size.width < SHARP_TILE_SIZE &&
        target_size.height < SHARP_TILE_SIZE ? SHARP_ATLAS_MARGIN : 0;
    bool background = false;
    for (const auto& raster : scene_rasters_) {
        float dx, dy;
        if (!sharp_offset(scene, t, raster, dx, dy)) continue;
        const auto pixels = raster.px_size();
        const auto x = dx - raster.margin, y = dy - raster.margin;
        if (x <= 0 && y <= 0 && x + pixels.width >= target_size.width && y + pixels.height >= target_size.height) {
            margin = SHARP_ATLAS_MARGIN;
            background = true;
        }
        if (x <= -guard && y <= -guard && x + pixels.width >= target_size.width + guard &&
                y + pixels.height >= target_size.height + guard) return S_FALSE;
    }
    const auto dimensions = target_size;
    if (sharp_job_ && !sharp_job_->imported && !sharp_job_->cancelled->load() && sharp_job_->identity.lock() == scene->identity &&
            std::memcmp(&sharp_job_->transform, &t, sizeof(t)) == 0 && sharp_job_->dpi == dpi_ &&
            sharp_job_->width == dimensions.width + 2 * margin && sharp_job_->height == dimensions.height + 2 * margin)
        return S_OK;
    const auto bytes = static_cast<std::uint64_t>(dimensions.width + 2 * margin) * (dimensions.height + 2 * margin) * 4;
    if (bytes > (std::min)(128ULL * 1024 * 1024, scene_cache_budget() / 4)) return S_FALSE;
    // Drop speculative work before allocating or copying the new viewport.
    if (!background && sharp_margin_pending()) cancel_sharp();
    if (background && sharp_pending() && !sharp_margin_pending()) return S_FALSE;
    try {
        auto job = std::make_shared<SharpJob>();
        if (!sharp_event_) {
            if (HANDLE h = CreateEventW(nullptr, FALSE, FALSE, nullptr))
                sharp_event_ = std::shared_ptr<void>(h, CloseHandle);
        }
        job->event = sharp_event_;
        job->margin = margin;
        job->background = background;
        job->width = dimensions.width + 2 * margin;
        job->height = dimensions.height + 2 * margin;
        job->dpi = dpi_;
        job->transform = t;
        job->identity = scene->identity;
        const UINT32 sharp_tile_size = (!vram_pressure_ && use_dx12 && d3d12_ && policy != TileBackendPolicy::d2d &&
            dx12_transform_supported(t, dpi_, policy) && dx12_backend_available() &&
            dx12_tile_api().page_open) ? 1024u : SHARP_TILE_SIZE;
        const auto xs = sharp_tile_edges(job->width, sharp_tile_size), ys = sharp_tile_edges(job->height, sharp_tile_size);
        for (std::size_t row = 1; row < ys.size(); ++row)
            for (std::size_t col = 1; col < xs.size(); ++col)
                job->regions.push_back(D2D1::RectU(xs[col - 1], ys[row - 1], xs[col], ys[row]));
        const auto distance = [&](const D2D1_RECT_U& r) {
            const auto x = (r.left + r.right) * .5f - job->width * .5f;
            const auto y = (r.top + r.bottom) * .5f - job->height * .5f;
            return x * x + y * y;
        };
        std::stable_sort(job->regions.begin(), job->regions.end(), [&](const auto& a, const auto& b) {
            return distance(a) < distance(b);
        });
        job->tile_count = job->regions.size();
        job->coverage.reserve(job->tile_count);
        job->tiles.reserve(job->tile_count);
        // Cached atlases are contiguous. Copy each overlap before dividing the
        // exposed strips into worker tiles, so tile edges do not split GPU copies.
        std::vector<D2D1_RECT_U> needed{D2D1::RectU(0, 0, job->width, job->height)};
        bool reusing_panned_view = false;
        for (auto& raster : scene_rasters_) {
            float dx, dy;
            if (!sharp_offset(scene, t, raster, dx, dy)) continue;
            dx += float(margin) - raster.margin;
            dy += float(margin) - raster.margin;
            const auto size = raster.px_size();
            std::vector<D2D1_RECT_U> remaining;
            for (const auto& part : needed) {
                const auto left = (std::max)(float(part.left), dx);
                const auto top = (std::max)(float(part.top), dy);
                const auto right = (std::min)(float(part.right), dx + size.width);
                const auto bottom = (std::min)(float(part.bottom), dy + size.height);
                if (!(left < right && top < bottom)) { remaining.push_back(part); continue; }
                const auto copied = D2D1::RectU(static_cast<UINT32>(left), static_cast<UINT32>(top),
                    static_cast<UINT32>(right), static_cast<UINT32>(bottom));
                const auto source = D2D1::RectU(static_cast<UINT32>(left - dx), static_cast<UINT32>(top - dy),
                    static_cast<UINT32>(right - dx), static_cast<UINT32>(bottom - dy));
                if (use_dx12) {
                    if (!raster.dx12_texture) { remaining.push_back(part); continue; }
                    if (!job->dx12_atlas) {
                        const auto result = compositor_->create_texture_2d(
                            job->width, job->height, DXGI_FORMAT_B8G8R8A8_UNORM,
                            D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, job->dx12_atlas);
                        if (FAILED(result)) return result;
                    }
                    if (FAILED(compositor_->copy_subrect(
                            *job->dx12_atlas, copied.left, copied.top,
                            *raster.dx12_texture, source.left, source.top,
                            copied.right - copied.left, copied.bottom - copied.top))) {
                        remaining.push_back(part); continue;
                    }
                } else {
                    if (!job->bitmap) {
                        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_, dpi_);
                        const auto result = d2d_context_->CreateBitmap(D2D1::SizeU(job->width, job->height),
                            nullptr, 0, properties, &job->bitmap);
                        if (FAILED(result)) return result;
                    }
                    const auto destination = D2D1::Point2U(copied.left, copied.top);
                    if (FAILED(job->bitmap->CopyFromBitmap(&destination, raster.bitmap.Get(), &source))) {
                        remaining.push_back(part); continue;
                    }
                }
                job->coverage.push_back(copied);
                job->tile_backends |= raster.tile_backends;
                reusing_panned_view = reusing_panned_view ||
                    (size.width == dimensions.width + 2 * raster.margin &&
                     size.height == dimensions.height + 2 * raster.margin &&
                     (raster.transform.dx != t.dx || raster.transform.dy != t.dy));
                raster.used = ++raster_clock_;
                if (part.top < copied.top) remaining.push_back(D2D1::RectU(part.left, part.top, part.right, copied.top));
                if (copied.bottom < part.bottom) remaining.push_back(D2D1::RectU(part.left, copied.bottom, part.right, part.bottom));
                if (part.left < copied.left) remaining.push_back(D2D1::RectU(part.left, copied.top, copied.left, copied.bottom));
                if (copied.right < part.right) remaining.push_back(D2D1::RectU(copied.right, copied.top, part.right, copied.bottom));
            }
            needed.swap(remaining);
            if (needed.empty() || needed.size() > 128) break;
        }
        if (!job->coverage.empty()) {
            // A pan can expose one narrow strip. Replay its blend groups once
            // and bound the target size so large moves still yield per tile.
            const auto strip = needed.size() == 1 ? needed.front() : D2D1_RECT_U{};
            const auto width = strip.right - strip.left;
            const auto height = strip.bottom - strip.top;
            // A thin exposed strip can still exceed the DX12 slot on its long
            // axis. Keep the grid intersections for those pans (1024 + borders).
            const auto max_extent = dx12_only() ? sharp_tile_size : 2 * sharp_tile_size;
            const auto max_pixels = max_extent * sharp_tile_size;
            if (!margin && reusing_panned_view && width && height && width <= max_extent &&
                    height <= max_extent && width * height <= max_pixels) {
                job->regions.assign(1, strip);
            } else {
                std::vector<D2D1_RECT_U> missing;
                missing.reserve(job->tile_count);
                for (const auto& tile : job->regions) {
                    for (const auto& part : needed) {
                        const auto area = D2D1::RectU((std::max)(tile.left, part.left),
                            (std::max)(tile.top, part.top), (std::min)(tile.right, part.right),
                            (std::min)(tile.bottom, part.bottom));
                        if (area.left < area.right && area.top < area.bottom) missing.push_back(area);
                    }
                }
                job->regions.swap(missing);
            }
        }
        if (!((sharp_tile_size == 1024u || dx12_only()) && scene->dx12_full_page)) {
            try { GpuTileOrchestrator::plan_regions(*scene, *job, needed); }
            catch (const std::bad_alloc&) { /* Keep the original partition under memory pressure. */ }
        }
        job->tile_count = job->coverage.size() + job->regions.size();
        if (job->regions.empty()) {
            cancel_sharp();
            job->finish();
            sharp_job_ = job;
            return S_OK;
        }
        auto& queue = background ? margin_queue_ : sharp_queue_;
        if (queue) {
            std::lock_guard<std::mutex> lock(queue->mutex);
            if (queue->idle_identity.lock() == scene->identity && queue->idle_dpi == dpi_) {
                job->renderer = std::move(queue->idle_renderer);
                job->scene = std::move(queue->idle_scene);
            } else {
                queue->idle_scene.reset();
                queue->idle_renderer.reset();
            }
        }
        if (!job->renderer) {
            job->renderer = std::make_unique<Surface>();
            const auto result = job->renderer->initialize_worker(*this, 1, 1);
            if (FAILED(result)) return result;
            job->scene = make_worker_scene(job->renderer.get(), *scene);
        }
        if (!job->scene) return E_FAIL;
        cancel_sharp();
        if (!queue) {
            queue = std::make_shared<SharpQueue>();
            std::thread(run_sharp_queue, queue).detach();
        }
        (background ? scene->margin_queue : scene->worker_queue) = queue;
        sharp_job_ = job;
        {
            std::lock_guard<std::mutex> lock(queue->mutex);
            queue->pending = job;
        }
        queue->changed.notify_one();
        return S_OK;
    } catch (...) { return E_OUTOFMEMORY; }
}

std::int32_t Surface::sharp_status() noexcept {
    if (!sharp_job_) return 0;
    if (sharp_job_->cancelled->load() || sharp_job_->identity.expired()) { cancel_sharp(); return 0; }
    const bool changed = import_sharp();
    if (FAILED(sharp_job_->import_result)) return static_cast<std::int32_t>(sharp_job_->import_result);
    if (!sharp_job_->ready.load(std::memory_order_acquire)) return changed ? 3 : 1;
    if (FAILED(sharp_job_->result)) return static_cast<std::int32_t>(sharp_job_->result);
    return sharp_job_->imported ? 2 : (changed ? 3 : 1);
}

void Surface::memory_statistics(std::uint64_t* values) noexcept {
    std::fill(values, values + 8, 0);
    for (const auto& raster : scene_rasters_) values[0] += raster.bytes;
    values[1] = scratch_bytes_;
    values[2] = storage_bytes_;
    values[3] = composite_bytes_;
    if (sharp_job_) {
        if (sharp_job_->bitmap || sharp_job_->dx12_atlas)
            values[4] = std::uint64_t(sharp_job_->width) * sharp_job_->height * 4;
        std::lock_guard<std::mutex> lock(sharp_job_->tiles_mutex);
        for (const auto& tile : sharp_job_->tiles) {
            if (tile.bitmap) {
                const auto size = tile.bitmap->GetPixelSize();
                values[5] += std::uint64_t(size.width) * size.height * 4;
            } else if (tile.shared_slot) {
                values[5] += tile.shared_slot->bytes;
            } else if (tile.cpu_fallback) {
                values[5] += static_cast<std::uint64_t>(tile.cpu_fallback->width) * tile.cpu_fallback->height * 4;
            }
        }
    }
    values[6] = scene_rasters_.size();
    if (sharp_queue_) {
        std::lock_guard<std::mutex> lock(sharp_queue_->mutex);
        values[7] = sharp_queue_->idle_renderer ? 1 : 0;
    }
}

HRESULT Surface::draw_scene_dx12(Scene* scene, const SpdfD2DTransform& t, bool reuse_groups, UINT32 lod) noexcept {
    if (!drawing_ || !dx12_frame_direct() || !d3d12_ || !compositor_ || !scene || !scene->data) {
        return S_FALSE;
    }
    if (!scene->dx12_full_page || !scene->dx12_plan.valid || scene->dx12_plan.spans.size() != 1) {
        return S_FALSE;
    }
    const auto& span = scene->dx12_plan.spans.front();
    if (!span.is_full_page) return S_FALSE;
    const auto policy = tile_backend_policy();
    if (policy == TileBackendPolicy::d2d || !dx12_transform_supported(t, dpi_, policy)) {
        return S_FALSE;
    }
    const auto shared_page = get_shared_dx12_page(*scene);
    if (!shared_page) return S_FALSE;

    const auto render_to_texture = [&](const SpdfD2DTransform& base_t, UINT32 tex_w, UINT32 tex_h,
                                       leaflet_d3d12::Dx12Texture& dst_tex) noexcept -> HRESULT {
        const auto pool_budget = tile_pool_budget();
        const UINT32 kTile = vram_pressure_ ? 512u : 1024u;
        std::vector<Dx12PageRenderer::BatchRenderItem> batch_items;
        std::vector<leaflet_d3d12::TileCopyItem> copy_items;
        std::vector<std::shared_ptr<leaflet_d3d12::SharedTileSlot>> held_slots;
        {
            std::lock_guard<std::mutex> page_lock(shared_page->mutex);
            if (!shared_page->renderer.ready_for(scene->identity)) {
                if (!shared_page->renderer.prepare(*d3d12_, *scene, scene->dx12_plan)) {
                    return S_FALSE;
                }
            }
            for (UINT32 ty = 0; ty < tex_h; ty += kTile) {
                const UINT32 th = (std::min)(kTile, tex_h - ty);
                for (UINT32 tx = 0; tx < tex_w; tx += kTile) {
                    const UINT32 tw = (std::min)(kTile, tex_w - tx);
                    auto slot = d3d12_->acquire_tile(tw, th, dpi_, pool_budget);
                    if (!slot) return S_FALSE;
                    SpdfD2DTransform sub_t = base_t;
                    sub_t.dx -= static_cast<float>(tx) * 96.0f / dpi_;
                    sub_t.dy -= static_cast<float>(ty) * 96.0f / dpi_;
                    TileDx12Pass pass;
                    pass.dx12_begin = span.dx12_begin;
                    pass.dx12_end = span.dx12_end;
                    pass.sample_mode = span.sample_mode | (lod << 8);
                    pass.clear_background = 0x00000000u;
                    pass.is_pure_dx12 = true;
                    Dx12PageRenderer::BatchRenderItem b_item;
                    b_item.pass = pass;
                    b_item.local = sub_t;
                    b_item.dpi = dpi_;
                    b_item.width = tw;
                    b_item.height = th;
                    b_item.slot = slot;
                    batch_items.push_back(std::move(b_item));
                    leaflet_d3d12::TileCopyItem item;
                    item.src = slot->d3d12_resource.Get();
                    item.src_x = 0;
                    item.src_y = 0;
                    item.dst_x = tx;
                    item.dst_y = ty;
                    item.w = tw;
                    item.h = th;
                    item.copy_fence_value = 0;
                    copy_items.push_back(item);
                    held_slots.push_back(std::move(slot));
                }
            }
            if (!shared_page->renderer.render_batch_affine(
                    *d3d12_, batch_items.data(), batch_items.size())) {
                return S_FALSE;
            }
            for (std::size_t i = 0; i < held_slots.size(); ++i) {
                copy_items[i].copy_fence_value = held_slots[i]->copy_fence_value;
            }
        }
        std::uint64_t sig = 0;
        const HRESULT hr = compositor_->copy_tiles_batch(
            dst_tex, copy_items.data(), copy_items.size(), &sig, held_slots);
        if (FAILED(hr)) return hr;
        for (const auto& s : held_slots) s->graphics_fence_value = sig;
        return S_OK;
    };

    const bool cacheable = !scene->recordable && scene->data->commands.size() >= 256 &&
        t.m12 == 0.0f && t.m21 == 0.0f && t.m11 > 0.0f && t.m22 > 0.0f &&
        std::isfinite(t.dx) && std::isfinite(t.dy) && std::isfinite(t.m11) && std::isfinite(t.m22) &&
        !layer_depth_ && !axis_clip_depth_ && composite_captures_.empty() && mask_captures_.empty() &&
        !scene->data->commands.empty() &&
        scene->data->commands.front().command.type == SPDF_D2D_SCENE_FILL_RECT &&
        scene->data->commands.front().command.flags == 0 &&
        scene->data->commands.front().command.uint_values[0] == 0xffffffff &&
        scene->data->commands.front().command.values[0] == 0.0f &&
        scene->data->commands.front().command.values[1] == 0.0f;

    const float ratio = dpi_ / 96.0f;
    if (cacheable) {
        trim_scene_rasters();
        const auto budget = scene_cache_budget();
        const auto& first = scene->data->commands.front().command;
        const auto page_bounds = D2D1::RectF(0, 0, first.values[2], first.values[3]);
        for (auto& cached : scene_rasters_) {
            const float x = (t.dx - cached.transform.dx) * ratio;
            const float y = (t.dy - cached.transform.dy) * ratio;
            if (!cached.sharp && cached.dx12_texture && cached.command_index == SIZE_MAX &&
                    cached.approximate == reuse_groups &&
                    cached.identity.lock() == scene->identity && cached.dpi == dpi_ &&
                    cached.transform.m11 == t.m11 && cached.transform.m22 == t.m22 &&
                    (!reuse_groups || covers_visible(cached.coverage, page_bounds, t)) &&
                    std::abs(x - std::round(x)) < 0.0001f &&
                    std::abs(y - std::round(y)) < 0.0001f) {
                cached.used = ++raster_clock_;
                const auto dims = cached.dip_size(dpi_);
                const SpdfD2DTransform blit_t{
                    1.0f, 0.0f, 0.0f, 1.0f,
                    t.dx - cached.transform.dx, t.dy - cached.transform.dy};
                const HRESULT hr = compositor_->draw_texture(
                    cached.dx12_texture, blit_t, dpi_, 0.0f, 0.0f,
                    dims.width, dims.height, 1.0f, false);
                if (FAILED(hr)) return hr;
                record_dx12_draw();
                return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
            }
        }
        const float border = std::ceil(2.0f * ratio);
        float origin_x = (std::floor(t.dx * ratio) - border) / ratio;
        float origin_y = (std::floor(t.dy * ratio) - border) / ratio;
        float width = std::ceil(first.values[2] * t.m11 * ratio) + 2.0f * border + 1.0f;
        float height = std::ceil(first.values[3] * t.m22 * ratio) + 2.0f * border + 1.0f;
        if (reuse_groups) {
            const float vp_w = static_cast<float>(compositor_->width()) / ratio;
            const float vp_h = static_cast<float>(compositor_->height()) / ratio;
            const float margin = 64.0f / ratio;
            const float right = (std::min)(origin_x + width / ratio, vp_w + margin);
            const float bottom = (std::min)(origin_y + height / ratio, vp_h + margin);
            origin_x = (std::max)(origin_x, -margin);
            origin_y = (std::max)(origin_y, -margin);
            width = std::ceil((right - origin_x) * ratio);
            height = std::ceil((bottom - origin_y) * ratio);
            if (width <= 0.0f || height <= 0.0f) return S_OK;
        }
        const float max_tex = static_cast<float>(D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
        // Motion can read an existing raster but writes only the transient viewport.
        if (!lod && std::isfinite(width) && std::isfinite(height) && width > 0.0f && height > 0.0f &&
                width <= max_tex && height <= max_tex &&
                static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4 <=
                    (std::min)(128ULL * 1024 * 1024, budget / 4)) {
            SceneRaster cached;
            const UINT32 tex_w = static_cast<UINT32>(width);
            const UINT32 tex_h = static_cast<UINT32>(height);
            cached.bytes = static_cast<std::uint64_t>(tex_w) * tex_h * 4;
            scene_rasters_.erase(std::remove_if(scene_rasters_.begin(), scene_rasters_.end(),
                [](const SceneRaster& entry) { return entry.identity.expired(); }), scene_rasters_.end());
            std::uint64_t total = cached.bytes;
            for (const auto& entry : scene_rasters_) total += entry.bytes;
            while (total > budget && !scene_rasters_.empty()) {
                auto oldest = std::min_element(scene_rasters_.begin(), scene_rasters_.end(),
                    [](const SceneRaster& a, const SceneRaster& b) {
                        return a.retention_priority() < b.retention_priority();
                    });
                total -= oldest->bytes;
                scene_rasters_.erase(oldest);
            }
            if (SUCCEEDED(compositor_->create_texture_2d(
                    tex_w, tex_h, DXGI_FORMAT_B8G8R8A8_UNORM,
                    D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON,
                    cached.dx12_texture))) {
                auto local = t;
                local.dx -= origin_x;
                local.dy -= origin_y;
                const HRESULT rhr = render_to_texture(local, tex_w, tex_h, *cached.dx12_texture);
                if (FAILED(rhr)) return rhr;
                if (rhr == S_OK) {
                    cached.identity = scene->identity;
                    cached.transform = t;
                    cached.transform.dx = t.dx - origin_x;
                    cached.transform.dy = t.dy - origin_y;
                    cached.coverage = D2D1::RectF(
                        (origin_x - t.dx) / t.m11, (origin_y - t.dy) / t.m22,
                        (origin_x + width / ratio - t.dx) / t.m11,
                        (origin_y + height / ratio - t.dy) / t.m22);
                    cached.dpi = dpi_;
                    cached.used = ++raster_clock_;
                    cached.approximate = reuse_groups;
                    cached.tile_backends = TILE_DX12;
                    const SpdfD2DTransform blit_t{1.0f, 0.0f, 0.0f, 1.0f, origin_x, origin_y};
                    const HRESULT hr = compositor_->draw_texture(
                        cached.dx12_texture, blit_t, dpi_, 0.0f, 0.0f,
                        width / ratio, height / ratio, 1.0f, false);
                    if (FAILED(hr)) return hr;
                    try { scene_rasters_.push_back(std::move(cached)); }
                    catch (const std::bad_alloc&) {}
                    record_dx12_draw();
                    return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
                }
            }
        }
    }

    const UINT32 vp_w = compositor_->width();
    const UINT32 vp_h = compositor_->height();
    auto tex = compositor_->acquire_transient_texture(vp_w, vp_h);
    if (!tex) return S_FALSE;
    const HRESULT rhr = render_to_texture(t, vp_w, vp_h, *tex);
    if (rhr != S_OK) return rhr;
    const SpdfD2DTransform id{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    const HRESULT dhr = compositor_->draw_texture(
        tex, id, dpi_, 0.0f, 0.0f,
        static_cast<float>(vp_w) / ratio, static_cast<float>(vp_h) / ratio, 1.0f, false);
    if (FAILED(dhr)) return dhr;
    record_dx12_draw();
    return set_transform(t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
}

}  // namespace

std::int32_t spdf_d2d_memory_statistics(void* surface, std::uint64_t* values, std::uint32_t count) noexcept {
    if (!surface || !values || count != 8) return static_cast<std::int32_t>(E_INVALIDARG);
    static_cast<Surface*>(surface)->memory_statistics(values);
    return S_OK;
}

std::uint32_t spdf_d2d_abi_version() noexcept {
    return SPDF_D2D_ABI_VERSION;
}

std::int32_t spdf_d2d_probe(SpdfD2DInfo* info) noexcept {
    if (info == nullptr || info->struct_size < sizeof(SpdfD2DInfo)) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    reset_info(info);

    if (dx12_backend_available() && leaflet_d3d12::dx12_present_enabled()) {
        if (auto d3d12 = leaflet_d3d12::SharedD3D12Context::create_hardware()) {
            info->driver = SPDF_D2D_DRIVER_HARDWARE;
            info->feature_level = static_cast<std::uint32_t>(d3d12->feature_level);
            wcsncpy_s(info->adapter_name, SPDF_D2D_ADAPTER_NAME_LENGTH,
                d3d12->adapter_name, _TRUNCATE);
            info->last_hresult = S_OK;
            return S_OK;
        }
    }

    if (dx12_only()) return DXGI_ERROR_UNSUPPORTED;
    ComPtr<ID3D11Device> d3d_device;
    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_10_0;
    auto result = create_d3d_device(D3D_DRIVER_TYPE_HARDWARE, d3d_device, feature_level);
    if (SUCCEEDED(result)) {
        info->driver = SPDF_D2D_DRIVER_HARDWARE;
    } else {
        result = create_d3d_device(D3D_DRIVER_TYPE_WARP, d3d_device, feature_level);
        if (FAILED(result)) {
            info->last_hresult = static_cast<std::int32_t>(result);
            return static_cast<std::int32_t>(result);
        }
        info->driver = SPDF_D2D_DRIVER_WARP;
    }
    info->feature_level = static_cast<std::uint32_t>(feature_level);
    set_adapter_name(d3d_device.Get(), info);

    ComPtr<IDXGIDevice> dxgi_device;
    result = d3d_device.As(&dxgi_device);
    if (FAILED(result)) {
        info->last_hresult = static_cast<std::int32_t>(result);
        return static_cast<std::int32_t>(result);
    }

    D2D1_FACTORY_OPTIONS options{};
    ComPtr<ID2D1Factory1> d2d_factory;
    result = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1),
        &options,
        reinterpret_cast<void**>(d2d_factory.GetAddressOf()));
    if (FAILED(result)) {
        info->last_hresult = static_cast<std::int32_t>(result);
        return static_cast<std::int32_t>(result);
    }

    ComPtr<ID2D1Device> d2d_device;
    result = d2d_factory->CreateDevice(dxgi_device.Get(), &d2d_device);
    if (FAILED(result)) {
        info->last_hresult = static_cast<std::int32_t>(result);
        return static_cast<std::int32_t>(result);
    }

    ComPtr<ID2D1DeviceContext> d2d_context;
    result = d2d_device->CreateDeviceContext(
        D2D1_DEVICE_CONTEXT_OPTIONS_NONE,
        &d2d_context);
    if (FAILED(result)) {
        info->last_hresult = static_cast<std::int32_t>(result);
        return static_cast<std::int32_t>(result);
    }

    ComPtr<IDWriteFactory> dwrite_factory;
    result = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite_factory.GetAddressOf()));
    info->last_hresult = static_cast<std::int32_t>(result);
    return static_cast<std::int32_t>(result);
}

std::int32_t spdf_d2d_create_surface(
    std::uintptr_t hwnd,
    std::uint32_t width,
    std::uint32_t height,
    float dpi,
    SpdfD2DInfo* info,
    void** surface) noexcept {
    if (hwnd == 0 || info == nullptr || info->struct_size < sizeof(SpdfD2DInfo) ||
            surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    *surface = nullptr;
    reset_info(info);

    auto context = new (std::nothrow) Surface();
    if (context == nullptr) {
        info->last_hresult = static_cast<std::int32_t>(E_OUTOFMEMORY);
        return static_cast<std::int32_t>(E_OUTOFMEMORY);
    }
    const auto result = context->initialize(
        reinterpret_cast<HWND>(hwnd), width, height, dpi, info);
    info->last_hresult = static_cast<std::int32_t>(result);
    if (FAILED(result)) {
        delete context;
        return static_cast<std::int32_t>(result);
    }
    if (tile_backend_policy() == TileBackendPolicy::draw_calls) prepare_dx12_device(*context);
    *surface = context;
    return static_cast<std::int32_t>(S_OK);
}

std::int32_t spdf_d2d_resize_surface(
    void* surface,
    std::uint32_t width,
    std::uint32_t height,
    float dpi) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->resize(width, height, dpi));
}

std::int32_t spdf_d2d_clear_surface(void* surface, std::uint32_t argb) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->clear(argb));
}

std::int32_t spdf_d2d_begin_frame(void* surface, std::uint32_t argb) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->begin_frame(argb));
}

std::int32_t spdf_d2d_video_memory(void* surface, std::uint64_t* budget, std::uint64_t* usage) noexcept {
    return surface ? static_cast<std::int32_t>(static_cast<Surface*>(surface)->video_memory(budget, usage))
                   : static_cast<std::int32_t>(E_INVALIDARG);
}

std::int32_t spdf_d2d_set_document_night_lut(void* surface, const unsigned char* data,
    std::uint32_t size, std::uint32_t edge) noexcept {
    return surface ? static_cast<std::int32_t>(static_cast<Surface*>(surface)->set_document_night_lut(data,size,edge))
                   : static_cast<std::int32_t>(E_INVALIDARG);
}

std::int32_t spdf_document_night_pixels(const unsigned char* source, std::uint32_t width,
    std::uint32_t height, std::uint32_t stride, const unsigned char* coverage,
    unsigned char* output, std::uint32_t output_stride) noexcept {
    if(!source || !coverage || !output || !width || !height ||
        static_cast<std::uint64_t>(width)*height>6'000'000 || stride<width*4 || output_stride<width*4)
        return static_cast<std::int32_t>(E_INVALIDARG);
    for(std::uint32_t y=0;y<height;++y) {
        const auto* input=source+static_cast<std::size_t>(y)*stride;
        auto* destination=output+static_cast<std::size_t>(y)*output_stride;
        for(std::uint32_t x=0;x<width;++x,input+=4,destination+=4) {
            const auto alpha=coverage[static_cast<std::size_t>(y)*width+x];
            if(!alpha || !input[3]) {
                std::memcpy(destination,input,4);
                continue;
            }
            unsigned char mapped[3];
            document_night_color(input,mapped);
            for(int channel=0;channel<3;++channel)
                destination[channel]=static_cast<unsigned char>(
                    (input[channel]*(255-alpha)+mapped[channel]*alpha+127)/255);
            destination[3]=input[3];
        }
    }
    return static_cast<std::int32_t>(S_OK);
}

std::int32_t spdf_document_night_mask(const unsigned char* source, std::uint32_t width,
    std::uint32_t height, std::uint32_t stride, unsigned char* coverage, std::uint32_t* flags) noexcept {
    if(!source || !coverage || !flags || !width || !height || width>512 || height>512 || stride<width*4)
        return static_cast<std::int32_t>(E_INVALIDARG);
    try {
        const auto count=width*height;
        std::vector<unsigned char> candidate(count);
        std::uint32_t paper=0, colored=0, midtones=0, border=0, dark_border=0;
        for(std::uint32_t y=0;y<height;++y) {
            const auto* row=source+static_cast<std::size_t>(y)*stride;
            for(std::uint32_t x=0;x<width;++x) {
                const auto* pixel=row+x*4;
                const auto sum=static_cast<unsigned int>(pixel[0])+pixel[1]+pixel[2];
                const auto chroma=(std::max)({pixel[0],pixel[1],pixel[2]})-
                    (std::min)({pixel[0],pixel[1],pixel[2]});
                if(sum>597 && chroma<46)++paper;
                if(chroma>46)++colored;
                if(sum>115 && sum<597)++midtones;
                candidate[y*width+x]=static_cast<unsigned char>(sum<550 || chroma>51);
                if(x==0 || y==0 || x+1==width || y+1==height) {
                    ++border;if(sum<383)++dark_border;
                }
            }
        }
        if(paper<count*.03 || (paper<count*.25 && dark_border>border/2)) {
            std::memset(coverage,0,count);return static_cast<std::int32_t>(S_FALSE);
        }
        *flags=(paper>count*.55 && colored<count*.02 && midtones<count*.15)?1U:0U;
        std::memset(coverage,255,count);
        std::vector<std::uint32_t> pending;
        pending.reserve(count/8+1);
        for(std::uint32_t start=0;start<count;++start) {
            if(!candidate[start])continue;
            pending.clear();pending.push_back(start);candidate[start]=0;
            auto left=start%width, right=left, top=start/width, bottom=top;
            std::uint32_t pixels=0;
            while(!pending.empty()) {
                const auto index=pending.back();pending.pop_back();++pixels;
                const auto x=index%width,y=index/width;
                left=(std::min)(left,x);right=(std::max)(right,x);
                top=(std::min)(top,y);bottom=(std::max)(bottom,y);
                const auto visit=[&](std::uint32_t neighbor) {
                    if(candidate[neighbor]){candidate[neighbor]=0;pending.push_back(neighbor);}
                };
                if(x)visit(index-1);if(x+1<width)visit(index+1);
                if(y)visit(index-width);if(y+1<height)visit(index+width);
            }
            const auto box_width=right-left+1,box_height=bottom-top+1;
            // Dense two-dimensional fields are backgrounds/artwork. Thin
            // glyphs and paragraph strokes remain eligible for night text.
            if(box_width>=12 && box_height>=12 && pixels*100ULL>=box_width*box_height*72ULL) {
                const auto ink=[&](std::uint32_t x,std::uint32_t y) {
                    const auto* pixel=source+static_cast<std::size_t>(y)*stride+x*4;
                    const auto sum=static_cast<unsigned int>(pixel[0])+pixel[1]+pixel[2];
                    return sum<550 || (std::max)({pixel[0],pixel[1],pixel[2]})-
                        (std::min)({pixel[0],pixel[1],pixel[2]})>51;
                };
                std::uint32_t boundary=0,filled=0;
                for(auto x=left;x<=right;++x){boundary+=2;filled+=ink(x,top)+ink(x,bottom);}
                for(auto y=top+1;y<bottom;++y){boundary+=2;filled+=ink(left,y)+ink(right,y);}
                // Rounded glyphs must not be mistaken for a filled dark panel.
                if(filled*4>=boundary*3)
                    for(auto y=top;y<=bottom;++y)
                        std::memset(coverage+y*width+left,0,box_width);
            }
        }
        return static_cast<std::int32_t>(S_OK);
    } catch(const std::bad_alloc&) {
        return static_cast<std::int32_t>(E_OUTOFMEMORY);
    }
}

std::int32_t spdf_d2d_apply_document_night(void* surface,
    const SpdfD2DNightPage* pages, std::uint32_t count) noexcept {
    return surface ? static_cast<std::int32_t>(static_cast<Surface*>(surface)->apply_document_night(pages,count))
                   : static_cast<std::int32_t>(E_INVALIDARG);
}

std::int32_t spdf_d2d_set_transform(
    void* surface,
    float m11,
    float m12,
    float m21,
    float m22,
    float dx,
    float dy) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->set_transform(
        m11, m12, m21, m22, dx, dy));
}

std::int32_t spdf_d2d_create_bitmap(
    void* surface,
    const void* bgra_pixels,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t stride,
    void** bitmap) noexcept {
    if (surface == nullptr || bitmap == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->create_bitmap(
        bgra_pixels,
        width,
        height,
        stride,
        reinterpret_cast<Surface::Bitmap**>(bitmap)));
}

std::int32_t spdf_d2d_create_path(
    void* surface,
    const SpdfD2DPathCommand* commands,
    std::uint32_t command_count,
    std::uint32_t even_odd,
    void** path) noexcept {
    if (surface == nullptr || path == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->create_path(
        commands,
        command_count,
        even_odd != 0,
        reinterpret_cast<Surface::Path**>(path)));
}

std::int32_t spdf_d2d_create_geometry_group(
    void* surface,
    void* const* paths,
    const SpdfD2DTransform* transforms,
    std::uint32_t path_count,
    std::uint32_t even_odd,
    void** group) noexcept {
    if (surface == nullptr || paths == nullptr || transforms == nullptr ||
            group == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->create_geometry_group(
            reinterpret_cast<Surface::Path* const*>(paths), transforms,
            path_count, even_odd != 0,
            reinterpret_cast<Surface::Path**>(group)));
}

std::int32_t spdf_d2d_create_stroke_style(
    void* surface,
    std::uint32_t start_cap,
    std::uint32_t dash_cap,
    std::uint32_t end_cap,
    std::uint32_t line_join,
    float miter_limit,
    float dash_offset,
    const float* dashes,
    std::uint32_t dash_count,
    void** stroke_style) noexcept {
    if (surface == nullptr || stroke_style == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->create_stroke_style(
            start_cap, dash_cap, end_cap, line_join, miter_limit, dash_offset,
            dashes, dash_count,
            reinterpret_cast<Surface::StrokeStyle**>(stroke_style)));
}

std::int32_t spdf_d2d_create_stroked_path(
    void* surface,
    void* path,
    float width,
    void* stroke_style,
    void** stroked_path) noexcept {
    if (surface == nullptr || path == nullptr || stroked_path == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->create_stroked_path(
            static_cast<Surface::Path*>(path), width,
            static_cast<Surface::StrokeStyle*>(stroke_style),
            reinterpret_cast<Surface::Path**>(stroked_path)));
}

std::int32_t spdf_d2d_push_clip_path(void* surface, void* path) noexcept {
    if (surface == nullptr || path == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->push_clip_path(
            static_cast<Surface::Path*>(path)));
}

std::int32_t spdf_d2d_pop_clip(void* surface) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->pop_clip());
}

std::int32_t spdf_d2d_push_opacity_layer(
    void* surface,
    float opacity) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->push_opacity_layer(opacity));
}

std::int32_t spdf_d2d_pop_layer(void* surface) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->pop_layer());
}

std::int32_t spdf_d2d_begin_mask(
    void* surface,
    float left,
    float top,
    float right,
    float bottom,
    std::uint32_t luminosity,
    std::uint32_t background_argb) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->begin_mask(
            left, top, right, bottom, luminosity != 0, background_argb));
}

std::int32_t spdf_d2d_end_mask(
    void* surface, const float* alpha_transfer, std::uint32_t transfer_count) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->end_mask(alpha_transfer, transfer_count));
}

std::int32_t spdf_d2d_begin_composite_group(
    void* surface, std::uint32_t mode, float opacity, std::uint32_t group_flags) noexcept {
    if (surface == nullptr || (group_flags & ~3U) != 0)
        return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->begin_composite_group(
            mode, opacity, nullptr, false, (group_flags & 1) != 0, nullptr,
            (group_flags & 2) != 0));
}

std::int32_t spdf_d2d_end_composite_group(void* surface) noexcept {
    if (surface == nullptr) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->end_composite_group());
}

std::int32_t spdf_d2d_begin_clip_group(void* surface, void* path) noexcept {
    if (surface == nullptr || path == nullptr) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->begin_composite_group(
        0, 1.0f, static_cast<Surface::Path*>(path)));
}

std::int32_t spdf_d2d_end_clip_group(void* surface) noexcept {
    if (surface == nullptr) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->end_composite_group(true));
}

std::int32_t spdf_d2d_begin_composite_mask(
    void* surface, float left, float top, float right, float bottom,
    std::uint32_t luminosity, std::uint32_t background_argb) noexcept {
    if (surface == nullptr) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->begin_composite_mask(
        left, top, right, bottom, luminosity != 0, background_argb));
}

std::int32_t spdf_d2d_end_composite_mask(
    void* surface, const float* alpha_transfer, std::uint32_t transfer_count) noexcept {
    if (surface == nullptr) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->end_composite_mask(
        alpha_transfer, transfer_count));
}

std::int32_t spdf_d2d_set_luminosity_lut(
    void* surface, const unsigned char* data, std::uint32_t size, std::uint32_t edge) noexcept {
    if (surface == nullptr) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->set_luminosity_lut(
        data, size, edge));
}

std::int32_t spdf_d2d_read_pixels(
    void* surface, void* pixels, std::size_t size) noexcept {
    if (surface == nullptr) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->read_pixels(pixels, size));
}

std::int32_t spdf_d2d_draw_bitmap(
    void* surface,
    void* bitmap,
    float left,
    float top,
    float right,
    float bottom,
    float opacity, std::uint32_t interpolate) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->draw_bitmap(
        static_cast<Surface::Bitmap*>(bitmap),
        left,
        top,
        right,
        bottom,
        opacity, interpolate != 0));
}

std::int32_t spdf_d2d_fill_rect(
    void* surface,
    float left,
    float top,
    float right,
    float bottom,
    std::uint32_t argb) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->fill_rect(
        left, top, right, bottom, argb));
}

std::int32_t spdf_d2d_stroke_rect(
    void* surface,
    float left,
    float top,
    float right,
    float bottom,
    std::uint32_t argb,
    float width) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->stroke_rect(
        left, top, right, bottom, argb, width));
}

std::int32_t spdf_d2d_fill_path(
    void* surface,
    void* path,
    std::uint32_t argb) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->fill_path(
        static_cast<Surface::Path*>(path), argb));
}

std::int32_t spdf_d2d_stroke_path(
    void* surface,
    void* path,
    std::uint32_t argb,
    float width) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->stroke_path(
        static_cast<Surface::Path*>(path), argb, width));
}

std::int32_t spdf_d2d_stroke_path_styled(
    void* surface,
    void* path,
    std::uint32_t argb,
    float width,
    void* stroke_style) noexcept {
    if (surface == nullptr || stroke_style == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->stroke_path(
        static_cast<Surface::Path*>(path), argb, width,
        static_cast<Surface::StrokeStyle*>(stroke_style)));
}

std::int32_t spdf_d2d_fill_linear_gradient(
    void* surface,
    void* path,
    float start_x,
    float start_y,
    float end_x,
    float end_y,
    const SpdfD2DGradientStop* stops,
    std::uint32_t stop_count) noexcept {
    if (surface == nullptr || path == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->fill_linear_gradient(
            static_cast<Surface::Path*>(path), start_x, start_y,
            end_x, end_y, stops, stop_count));
}

std::int32_t spdf_d2d_fill_radial_gradient(
    void* surface,
    void* path,
    float center_x,
    float center_y,
    float origin_x,
    float origin_y,
    float radius_x,
    float radius_y,
    const SpdfD2DGradientStop* stops,
    std::uint32_t stop_count) noexcept {
    if (surface == nullptr || path == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(
        static_cast<Surface*>(surface)->fill_radial_gradient(
        static_cast<Surface::Path*>(path), center_x, center_y,
            origin_x, origin_y, radius_x, radius_y, stops, stop_count));
}

std::int32_t spdf_d2d_create_scene(
    void* surface,
    const SpdfD2DSceneCommand* commands,
    std::uint32_t command_count,
    void** scene) noexcept {
    if (surface == nullptr || commands == nullptr || command_count == 0 || scene == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    *scene = nullptr;
    try {
        auto created = std::make_unique<Scene>();
        created->owner = static_cast<Surface*>(surface);
        auto data = std::make_shared<SceneData>();
        data->commands.reserve(command_count);
        for (std::uint32_t index = 0; index < command_count; ++index) {
            SceneCommand stored{};
            stored.command = commands[index];
            stored.command.data = nullptr;
            stored.command.resource = nullptr;
            stored.command.stroke_style = nullptr;
            const auto type = commands[index].type;
            if (type < SPDF_D2D_SCENE_FILL_RECT ||
                    type > SPDF_D2D_SCENE_PATTERN) {
                return static_cast<std::int32_t>(E_INVALIDARG);
            }
            if (type == SPDF_D2D_SCENE_COMPOSITE_PUSH ||
                    type == SPDF_D2D_SCENE_COMPOSITE_POP ||
                    type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH ||
                    type == SPDF_D2D_SCENE_CLIP_GROUP_POP ||
                    type == SPDF_D2D_SCENE_MASK_BEGIN ||
                    type == SPDF_D2D_SCENE_MASK_END ||
                    type == SPDF_D2D_SCENE_COMPOSITE_MASK_BEGIN ||
                    type == SPDF_D2D_SCENE_COMPOSITE_MASK_END) {
                created->recordable = false;
            }
            if(type==SPDF_D2D_SCENE_BACKDROP_BITMAP)created->recordable=false;
            if(type==SPDF_D2D_SCENE_COVERAGE_BEGIN||type==SPDF_D2D_SCENE_COVERAGE_END){created->recordable=false;created->needs_backdrop_recovery=true;}
            if (type == SPDF_D2D_SCENE_BITMAP || type == SPDF_D2D_SCENE_BACKDROP_BITMAP) {
                const auto* source = static_cast<Surface::Bitmap*>(commands[index].resource);
                if (source == nullptr || source->owner != created->owner ||
                        (!source->resource && !source->jpeg && !source->planes && !source->cpu_bitmap) ||
                        (type == SPDF_D2D_SCENE_BACKDROP_BITMAP && !source->resource && !source->cpu_bitmap)) {
                    return static_cast<std::int32_t>(E_INVALIDARG);
                }
                stored.bitmap = source->resource;
                stored.jpeg = source->jpeg;
                stored.planes = source->planes;
                stored.cpu_bitmap = source->cpu_bitmap;
                if (stored.cpu_bitmap) ++data->dx12_path_fills;
            } else if(type==SPDF_D2D_SCENE_PATTERN){
                const auto* pattern=static_cast<Surface::Pattern*>(commands[index].resource);
                if(!pattern||pattern->owner!=created->owner||!pattern->data)return static_cast<int32_t>(E_INVALIDARG);
                stored.pattern=pattern->data;
                if (stored.pattern->cpu_bitmap) ++data->dx12_path_fills;
            } else if (type == SPDF_D2D_SCENE_CLIP_PUSH ||
                    type == SPDF_D2D_SCENE_CLIP_GROUP_PUSH ||
                    type == SPDF_D2D_SCENE_PATH_FILL ||
                    type == SPDF_D2D_SCENE_PATH_STROKE ||
                    type == SPDF_D2D_SCENE_LINEAR_GRADIENT ||
                    type == SPDF_D2D_SCENE_RADIAL_GRADIENT) {
                const auto* source = static_cast<Surface::Path*>(commands[index].resource);
                if (source == nullptr || source->owner != created->owner || (!source->resource && !source->tile_path)) {
                    return static_cast<std::int32_t>(E_INVALIDARG);
                }
                stored.geometry = source->resource;
                stored.fill_realization = source->fill_realization;
                stored.rectangle = source->rectangle;
                stored.tile_path = source->tile_path;
                stored.even_odd = source->even_odd;
                stored.stroke = source->stroke;
                if ((type == SPDF_D2D_SCENE_PATH_FILL || type == SPDF_D2D_SCENE_LINEAR_GRADIENT ||
                        type == SPDF_D2D_SCENE_RADIAL_GRADIENT) && stored.tile_path) {
                    ++data->dx12_path_fills;
                }
            }
            if (type == SPDF_D2D_SCENE_PATH_STROKE) {
                stored.even_odd = false;
                if (commands[index].stroke_style != nullptr) {
                    const auto* source = static_cast<Surface::StrokeStyle*>(commands[index].stroke_style);
                    if (source->owner != created->owner || (!source->resource && !dx12_only())) {
                        return static_cast<std::int32_t>(E_INVALIDARG);
                    }
                    stored.stroke = source->stroke;
                    stored.stroke_style = source->resource;
                    stored.hairline = source->hairline;
                    stored.dash_offset = source->dash_offset;
                    stored.dashes = source->dashes;
                }
                if (dx12_only() && !stored.hairline && stored.tile_path && stored.command.values[0] > 0) {
                    stored.stroke.width = stored.command.values[0];
                    ++data->dx12_path_fills;
                } else if (stored.hairline || dx12_only()) {
                    stored.hairline = true;
                    if (stored.tile_path && !stored.tile_path->empty()) {
                        ++data->dx12_path_fills;
                    }
                } else {
                    if (dx12_backend_available() && stored.command.values[0] > 0.0f &&
                            SUCCEEDED(data->ensure_command_geometry(created->owner, stored)) &&
                            stored.geometry) {
                        stored.tile_path.reset();
                        float tol = 0.05f;
                        if (stored.command.flags & SPDF_D2D_SCENE_HAS_TRANSFORM) {
                            const auto& t = stored.command.transform;
                            const float sx = std::hypot(t.m11, t.m12);
                            const float sy = std::hypot(t.m21, t.m22);
                            const float min_scale = (std::min)(sx, sy);
                            if (min_scale > 1e-6f && min_scale < 1.0f) {
                                tol = (std::min)(0.05f / min_scale, 100.0f);
                            }
                        }
                        Surface::PathCaptureSink sink;
                        const HRESULT whr = stored.geometry->Widen(
                            stored.command.values[0], stored.stroke_style.Get(),
                            nullptr, tol, &sink);
                        if (SUCCEEDED(whr) && SUCCEEDED(sink.Close()) &&
                                !sink.figure_open && !sink.overflowed && !sink.commands.empty()) {
                            stored.tile_path = std::make_shared<const std::vector<SpdfD2DPathCommand>>(
                                std::move(sink.commands));
                            ++data->dx12_path_fills;
                        } else if (GetEnvironmentVariableW(L"LEAFLET_DX12_TRACE", nullptr, 0)) {
                            std::fprintf(stderr,
                                "DX12 Widen failed idx=%u hr=0x%08lx open=%d over=%d cmds=%zu sw=%.3f tol=%.3f\n",
                                index, static_cast<unsigned long>(whr),
                                sink.figure_open ? 1 : 0, sink.overflowed ? 1 : 0,
                                sink.commands.size(), stored.command.values[0], tol);
                        }
                    } else {
                        stored.tile_path.reset();
                    }
                }
            }
            if (commands[index].data_count != 0 && commands[index].data == nullptr) {
                return static_cast<std::int32_t>(E_INVALIDARG);
            }
            if (commands[index].type == SPDF_D2D_SCENE_LINEAR_GRADIENT ||
                    commands[index].type == SPDF_D2D_SCENE_RADIAL_GRADIENT) {
                if (commands[index].data_count < 2 ||
                        commands[index].data_count > 256) {
                    return static_cast<std::int32_t>(E_INVALIDARG);
                }
                const auto* first = static_cast<const SpdfD2DGradientStop*>(commands[index].data);
                if (commands[index].data_count != 0) {
                    stored.stops.assign(first, first + commands[index].data_count);
                }
            } else if (commands[index].type == SPDF_D2D_SCENE_MASK_END ||
                    commands[index].type == SPDF_D2D_SCENE_COMPOSITE_MASK_END) {
                if (commands[index].data_count == 1) {
                    return static_cast<std::int32_t>(E_INVALIDARG);
                }
                const auto* first = static_cast<const float*>(commands[index].data);
                if (commands[index].data_count != 0) {
                    stored.transfer.assign(first, first + commands[index].data_count);
                }
            } else if(type==SPDF_D2D_SCENE_MESH) {
                if(commands[index].data_count==0||commands[index].data_count%18||commands[index].data_count>65536*18)return E_INVALIDARG;
                stored.mesh_vertices.resize(commands[index].data_count);
                std::memcpy(stored.mesh_vertices.data(),commands[index].data,stored.mesh_vertices.size()*sizeof(float));
                for(const auto value:stored.mesh_vertices)if(!std::isfinite(value))return E_INVALIDARG;
                ++data->dx12_path_fills;
            } else if (!index && type==SPDF_D2D_SCENE_FILL_RECT && commands[index].data_count && dx12_only()) {
                const auto n=commands[index].data_count;
                const auto* first=static_cast<const uint8_t*>(commands[index].data);
                if(!first || n<(83521+4913)*4 || n>4194304 || (n&3))return E_INVALIDARG;
                data->ink_page.assign(first,first+n);
                stored.command.data_count=0;
            } else if (commands[index].data_count != 0) {
                return static_cast<std::int32_t>(E_INVALIDARG);
            }
            data->commands.push_back(std::move(stored));
        }
        compact_empty_layers(*data);
        for (std::size_t index = 0; index < data->commands.size(); ++index) {
            auto& stored = data->commands[index];
            if (!stored.bitmap && !stored.cpu_bitmap && !stored.jpeg && !stored.planes &&
                    !stored.pattern && !stored.geometry && !stored.tile_path &&
                    !stored.stroke_style && stored.mesh_vertices.empty()) continue;
            stored.binding_index = static_cast<std::uint32_t>(data->binding_commands.size());
            data->binding_commands.push_back(static_cast<std::uint32_t>(index));
        }
        // No mutable aliases survive publication to UI/worker scenes.
        created->data = std::move(data);
        const auto policy = tile_backend_policy();
        const bool dx12_native = created->owner->is_dx12_native();
        const bool try_dx12 = created->owner->hardware_accelerated() && dx12_backend_available() &&
            policy != TileBackendPolicy::d2d &&
            (!created->recordable || created->data->dx12_path_fills >=
                (policy == TileBackendPolicy::prefer_dx12 ? 1 :
                    (policy == TileBackendPolicy::draw_calls ? DX12_MIN_FILLS : DX12_FLAT_PATH_FILLS)));
        if (try_dx12 || (dx12_native && policy != TileBackendPolicy::d2d)) {
            created->dx12_plan = plan_dx12_page(*created, policy, dx12_native);
            created->dx12_full_page = created->dx12_plan.valid &&
                created->dx12_plan.spans.size() == 1 &&
                created->dx12_plan.spans.front().is_full_page;
        }
        // Pure DX12 pages execute directly on GPU compute without D2D COM binding or spatial indexing.
        if (dx12_only() && !created->dx12_full_page) return DXGI_ERROR_UNSUPPORTED;
        if (!created->dx12_full_page) {
            const auto bound = bind_scene(created.get());
            if (FAILED(bound)) return static_cast<std::int32_t>(bound);
            if (!created->recordable || try_dx12 || dx12_native) {
                ensure_replay_index(created.get());
                if ((try_dx12 || dx12_native) && !created->dx12_plan.valid) {
                    created->dx12_plan = plan_dx12_page(*created, policy, dx12_native);
                }
            }
        }
        *scene = created.release();
        return static_cast<std::int32_t>(S_OK);
    } catch (const std::bad_alloc&) {
        return static_cast<std::int32_t>(E_OUTOFMEMORY);
    } catch (...) {
        return static_cast<std::int32_t>(E_FAIL);
    }
}

std::int32_t spdf_d2d_draw_scene_cached(
    void* surface, void* scene, const SpdfD2DTransform* transform) noexcept {
    return spdf_d2d_draw_scene_motion(surface, scene, transform, 0);
}

std::int32_t spdf_d2d_draw_scene_motion(
    void* surface, void* scene, const SpdfD2DTransform* transform, std::uint32_t motion) noexcept {
    if (!surface || !scene || !transform) return static_cast<std::int32_t>(E_INVALIDARG);
    auto* context = static_cast<Surface*>(surface);
    auto* retained = static_cast<Scene*>(scene);
    if (retained->owner != context) return static_cast<std::int32_t>(E_INVALIDARG);
    const auto lod = GpuTileOrchestrator::motion_lod(*retained, motion);
    if (retained->recordable && !lod) return spdf_d2d_draw_scene(surface, scene, transform);
    const bool native_page = context->is_dx12_native() && retained->dx12_full_page &&
        tile_backend_policy() != TileBackendPolicy::d2d;
    if (native_page && !context->dx12_frame_direct()) {
        const auto flush = context->flush_d2d_frame_to_dx12();
        if (FAILED(flush)) return flush;
    }
    if (context->dx12_frame_direct()) {
        const auto dx_hr = context->draw_scene_dx12(retained, *transform, true, lod);
        if (dx_hr == S_OK) {
            context->record_dx12_draw();
            return static_cast<std::int32_t>(S_OK);
        }
        if (FAILED(dx_hr)) return static_cast<std::int32_t>(dx_hr);
    }
    if (native_page) return static_cast<std::int32_t>(DXGI_ERROR_UNSUPPORTED);
    if (FAILED(context->ensure_d2d_offscreen())) return static_cast<std::int32_t>(E_FAIL);
    const auto bound = bind_scene(retained);
    if (FAILED(bound)) return static_cast<std::int32_t>(bound);
    if (!retained->replay) {
        try { ensure_replay_index(retained); }
        catch (const std::bad_alloc&) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
        catch (...) { return static_cast<std::int32_t>(E_FAIL); }
    }
    if (context->dx12_frame_direct() && FAILED(context->enter_d2d_frame())) {
        return static_cast<std::int32_t>(E_FAIL);
    }
    context->record_d2d_draw();
    return static_cast<std::int32_t>(context->draw_cached_scene(retained, *transform, true));
}

std::int32_t spdf_d2d_draw_scene_preview(
    void* surface,
    void* scene,
    const SpdfD2DTransform* transform) noexcept {
    if (!surface || !transform) return static_cast<std::int32_t>(E_INVALIDARG);
    auto* context = static_cast<Surface*>(surface);
    auto* retained = static_cast<Scene*>(scene);
    if (retained && retained->owner != context) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(context->draw_scene_preview(retained, *transform));
}

std::int32_t spdf_d2d_retain_scene_overview(void* surface, void* scene) noexcept {
    if (!surface) return static_cast<std::int32_t>(E_INVALIDARG);
    auto* context = static_cast<Surface*>(surface);
    auto* retained = static_cast<Scene*>(scene);
    if (retained && retained->owner != context) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(context->retain_scene_overview(retained));
}

std::int32_t spdf_d2d_draw_scene(
    void* surface,
    void* scene,
    const SpdfD2DTransform* transform) noexcept {
    if (surface == nullptr || scene == nullptr || transform == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    auto* context = static_cast<Surface*>(surface);
    auto* retained = static_cast<Scene*>(scene);
    if (retained->owner != context) return static_cast<std::int32_t>(E_INVALIDARG);
    const bool native_page = context->is_dx12_native() && retained->dx12_full_page &&
        tile_backend_policy() != TileBackendPolicy::d2d;
    if (native_page && !context->dx12_frame_direct()) {
        const auto flush = context->flush_d2d_frame_to_dx12();
        if (FAILED(flush)) return flush;
    }
    if (context->dx12_frame_direct()) {
        const auto dx_hr = context->draw_scene_dx12(retained, *transform, false);
        if (dx_hr == S_OK) {
            context->record_dx12_draw();
            return static_cast<std::int32_t>(S_OK);
        }
        if (FAILED(dx_hr)) return static_cast<std::int32_t>(dx_hr);
    }
    if (native_page) return static_cast<std::int32_t>(DXGI_ERROR_UNSUPPORTED);
    if (FAILED(context->ensure_d2d_offscreen())) return static_cast<std::int32_t>(E_FAIL);
    const auto bound = bind_scene(retained);
    if (FAILED(bound)) return static_cast<std::int32_t>(bound);
    if (context->dx12_frame_direct() && FAILED(context->enter_d2d_frame())) {
        return static_cast<std::int32_t>(E_FAIL);
    }
    context->record_d2d_draw();
    if (!retained->recordable) {
        if (!retained->replay) {
            try { ensure_replay_index(retained); }
            catch (const std::bad_alloc&) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
            catch (...) { return static_cast<std::int32_t>(E_FAIL); }
        }
        return static_cast<std::int32_t>(context->draw_cached_scene(retained, *transform));
    }
    // A command list recorded at identity can embed coarse realizations.
    // Replay original geometry at high zoom so curves refine at target density.
    if (!context->geometry_realization_is_sharp(*transform)) {
        return static_cast<std::int32_t>(replay_scene(context, retained, *transform));
    }
    if (!retained->display_list) {
        ComPtr<ID2D1Image> previous_target;
        ComPtr<ID2D1CommandList> commands;
        auto result = context->begin_scene_recording(&previous_target, &commands);
        if (FAILED(result)) return static_cast<std::int32_t>(result);
        const SpdfD2DTransform identity{1, 0, 0, 1, 0, 0};
        result = replay_scene(context, retained, identity);
        const auto close_result = context->end_scene_recording(
            previous_target.Get(), commands.Get());
        if (FAILED(result)) return static_cast<std::int32_t>(result);
        if (FAILED(close_result)) return static_cast<std::int32_t>(close_result);
        retained->display_list = commands;
    }
    return static_cast<std::int32_t>(
        context->draw_command_list(retained->display_list.Get(), *transform));
}

std::int32_t spdf_d2d_request_sharp(void* surface, void* scene,
        const SpdfD2DTransform* transform) noexcept {
    if (!surface || !scene || !transform) return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->request_sharp(static_cast<Scene*>(scene), *transform));
}

std::int32_t spdf_d2d_draw_sharp(void* surface, void* scene,
        const SpdfD2DTransform* transform) noexcept {
    if (!surface || !scene || !transform || static_cast<Scene*>(scene)->owner != surface)
        return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->draw_sharp(static_cast<Scene*>(scene), *transform));
}

std::int32_t spdf_d2d_draw_sharp_partial(void* surface, void* scene,
        const SpdfD2DTransform* transform) noexcept {
    if (!surface || !scene || !transform || static_cast<Scene*>(scene)->owner != surface)
        return static_cast<std::int32_t>(E_INVALIDARG);
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->draw_sharp_partial(static_cast<Scene*>(scene), *transform));
}

std::uint32_t spdf_gpu_blocked_dx12_accesses() noexcept {
    return blocked_dx12_accesses.load();
}

std::uint32_t spdf_gpu_blocked_d2d_accesses() noexcept {
    return blocked_d2d_accesses.load();
}

std::uint32_t spdf_gpu_backend_resources(void* surface) noexcept {
    return surface ? static_cast<Surface*>(surface)->backend_resources() : 0;
}

void* spdf_d2d_sharp_event(void* surface) noexcept {
    return surface ? static_cast<Surface*>(surface)->duplicate_sharp_event() : nullptr;
}

std::uint32_t spdf_d2d_take_drawn_tile_backends(void* surface) noexcept {
    return surface ? static_cast<Surface*>(surface)->take_drawn_tile_backends() : 0;
}

void spdf_d2d_set_scene_scratch_cache(void* scene, const wchar_t* root, const char* key,
                                      std::uint64_t budget) noexcept {
    if (!scene || !root || !key || std::strlen(key) != 64 || !budget) return;
    try {
        auto cache = std::make_shared<Scene::ScratchCache>();
        cache->root = root;
        std::copy_n(key, cache->key.size(), cache->key.begin());
        cache->budget = budget;
        static_cast<Scene*>(scene)->scratch_cache = std::move(cache);
    } catch (const std::bad_alloc&) { /* A scene remains usable without the scratch cache. */ }
}

std::int32_t spdf_d2d_sharp_status(void* surface) noexcept {
    return surface ? static_cast<Surface*>(surface)->sharp_status() : static_cast<std::int32_t>(E_INVALIDARG);
}

std::int32_t spdf_d2d_sharp_margin_pending(void* surface) noexcept {
    return surface && static_cast<Surface*>(surface)->sharp_margin_pending();
}

void spdf_d2d_cancel_sharp(void* surface) noexcept {
    if (surface) static_cast<Surface*>(surface)->cancel_sharp();
}

std::int32_t spdf_d2d_end_frame(void* surface) noexcept {
    if (surface == nullptr) {
        return static_cast<std::int32_t>(E_INVALIDARG);
    }
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->end_frame());
}

extern "C" __declspec(dllexport) std::int32_t spdf_d2d_end_frame_timed(
    void* surface, double* timings) noexcept {
    if (!surface || !timings) return static_cast<std::int32_t>(E_INVALIDARG);
    timings[0] = timings[1] = -1;
    return static_cast<std::int32_t>(static_cast<Surface*>(surface)->end_frame(timings));
}

void spdf_d2d_destroy_bitmap(void* bitmap) noexcept {
    delete static_cast<Surface::Bitmap*>(bitmap);
}

void spdf_d2d_destroy_path(void* path) noexcept {
    delete static_cast<Surface::Path*>(path);
}

void spdf_d2d_destroy_stroke_style(void* stroke_style) noexcept {
    delete static_cast<Surface::StrokeStyle*>(stroke_style);
}

void spdf_d2d_destroy_scene(void* scene) noexcept {
    auto* retained = static_cast<Scene*>(scene);
    if (retained) forget_worker_scene(retained);
    delete retained;
}

void spdf_d2d_destroy_surface(void* surface) noexcept {
    delete static_cast<Surface*>(surface);
}

#include "rust_scene_import.h"

extern "C" __declspec(dllexport) HANDLE leaflet_frame_event(HWND hwnd) noexcept {
    using C = leaflet_d3d12::Dx12Compositor;
    std::lock_guard<std::mutex> lock(C::registry_mutex);
    const auto it = C::registry.find(hwnd);
    return it == C::registry.end() ? nullptr : it->second->enable_delivery();
}

extern "C" __declspec(dllexport) HRESULT leaflet_frame_status(HWND hwnd) noexcept {
    using C = leaflet_d3d12::Dx12Compositor;
    std::lock_guard<std::mutex> lock(C::registry_mutex);
    const auto it = C::registry.find(hwnd);
    return it == C::registry.end() ? E_HANDLE : it->second->delivery_status();
}

extern "C" __declspec(dllexport) DWORD leaflet_frame_thread(HWND hwnd) noexcept {
    using C = leaflet_d3d12::Dx12Compositor;
    std::lock_guard<std::mutex> lock(C::registry_mutex);
    const auto it = C::registry.find(hwnd);
    return it == C::registry.end() ? 0 : it->second->delivery_thread();
}

extern "C" __declspec(dllexport) void leaflet_hold_frame(HWND hwnd) noexcept {
    using C = leaflet_d3d12::Dx12Compositor;
    std::lock_guard<std::mutex> lock(C::registry_mutex);
    const auto it = C::registry.find(hwnd);
    if (it != C::registry.end()) it->second->hold_current_frame();
}
