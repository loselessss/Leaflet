#pragma once

#include <d2d1_1.h>
#include <d3d11_1.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

namespace leaflet_d3d12 {

using Microsoft::WRL::ComPtr;

inline bool d3d11on12_enabled() noexcept {
    static const bool enabled = [] {
        wchar_t value[2]{};
        const auto length = GetEnvironmentVariableW(L"LEAFLET_D3D11ON12", value, 2);
        return !(length == 1 && value[0] == L'0');
    }();
    return enabled;
}

struct SharedD3D12Handles {
    void* device;
    void* graphics_queue;
    void* compute_queue;
    void* copy_queue;
    void* compute_fence;
    void* copy_fence;
    std::atomic<std::uint64_t>* dx12_vram_bytes;
};

static_assert(sizeof(std::atomic<std::uint64_t>) == sizeof(std::uint64_t),
              "Unexpected atomic<uint64_t> size");
static_assert(alignof(std::atomic<std::uint64_t>) == alignof(std::uint64_t),
              "Unexpected atomic<uint64_t> alignment");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
              "atomic<uint64_t> must be lock-free for cross-FFI sharing");

struct SharedTileSlot {
    ComPtr<ID3D12Resource> d3d12_resource;
    ComPtr<ID3D11Resource> wrapped_resource;
    ComPtr<ID2D1Bitmap1> bitmap;
    UINT32 width = 0;
    UINT32 height = 0;
    float dpi = 96.0f;
    std::uint64_t bytes = 0;
    std::uint64_t copy_fence_value = 0;
    std::uint64_t graphics_fence_value = 0;
    bool in_use = false;
    bool retired = false;
};

class SharedD3D12Context : public std::enable_shared_from_this<SharedD3D12Context> {
public:
    ComPtr<IDXGIFactory4> dxgi_factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIAdapter3> adapter3;
    LUID adapter_luid{};
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> graphics_queue;
    ComPtr<ID3D12CommandQueue> compute_queue;
    ComPtr<ID3D12CommandQueue> copy_queue;
    ComPtr<ID3D11Device> d3d11_device;
    ComPtr<ID3D11DeviceContext> d3d11_immediate;
    ComPtr<ID3D11On12Device> d3d11on12;
    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;

    ComPtr<ID3D12Fence> graphics_fence;
    ComPtr<ID3D12Fence> compute_fence;
    ComPtr<ID3D12Fence> copy_fence;
    std::mutex graphics_fence_mutex;
    std::uint64_t graphics_serial = 0;
    HANDLE graphics_event = nullptr;

    std::atomic<std::uint64_t> dx12_bytes{0};
    std::atomic<std::uint64_t> tile_pool_bytes{0};

    ~SharedD3D12Context() {
        clear_tile_pool();
        drain_all_queues();
        if (graphics_event) {
            CloseHandle(graphics_event);
            graphics_event = nullptr;
        }
    }

    static std::shared_ptr<SharedD3D12Context> create_hardware() noexcept {
        if (!d3d11on12_enabled()) {
            return nullptr;
        }
        static std::mutex singleton_mutex;
        static std::weak_ptr<SharedD3D12Context> singleton;
        std::lock_guard<std::mutex> guard(singleton_mutex);
        if (auto existing = singleton.lock()) {
            if (existing->device && SUCCEEDED(existing->device->GetDeviceRemovedReason())) {
                return existing;
            }
        }
        static const auto fn_d3d12_create = []() noexcept -> PFN_D3D12_CREATE_DEVICE {
            const HMODULE mod = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!mod) return nullptr;
            const auto addr = GetProcAddress(mod, "D3D12CreateDevice");
            PFN_D3D12_CREATE_DEVICE fn = nullptr;
            std::memcpy(&fn, &addr, sizeof(fn));
            return fn;
        }();
        static const auto fn_d3d11on12_create = []() noexcept -> PFN_D3D11ON12_CREATE_DEVICE {
            const HMODULE mod = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!mod) return nullptr;
            const auto addr = GetProcAddress(mod, "D3D11On12CreateDevice");
            PFN_D3D11ON12_CREATE_DEVICE fn = nullptr;
            std::memcpy(&fn, &addr, sizeof(fn));
            return fn;
        }();
        if (!fn_d3d12_create || !fn_d3d11on12_create) {
            return nullptr;
        }

        auto ctx = std::shared_ptr<SharedD3D12Context>(new (std::nothrow) SharedD3D12Context());
        if (!ctx) return nullptr;

        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&ctx->dxgi_factory)))) {
            return nullptr;
        }

        ComPtr<IDXGIFactory6> factory6;
        const bool has_factory6 = SUCCEEDED(ctx->dxgi_factory.As(&factory6));
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> candidate;
            const HRESULT enum_hr = has_factory6
                ? factory6->EnumAdapterByGpuPreference(
                    index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&candidate))
                : ctx->dxgi_factory->EnumAdapters1(index, &candidate);
            if (FAILED(enum_hr)) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(candidate->GetDesc1(&desc))) {
                continue;
            }
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
                continue;
            }
            ComPtr<ID3D12Device> candidate_device;
            if (SUCCEEDED(fn_d3d12_create(
                    candidate.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&candidate_device)))) {
                ctx->adapter = std::move(candidate);
                ctx->adapter.As(&ctx->adapter3);
                ctx->adapter_luid = desc.AdapterLuid;
                ctx->device = std::move(candidate_device);
                break;
            }
        }
        if (!ctx->device) {
            return nullptr;
        }

        auto make_queue = [&](D3D12_COMMAND_LIST_TYPE type, ComPtr<ID3D12CommandQueue>& out) noexcept {
            D3D12_COMMAND_QUEUE_DESC qdesc{};
            qdesc.Type = type;
            qdesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
            qdesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
            return SUCCEEDED(ctx->device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&out)));
        };
        if (!make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT, ctx->graphics_queue) ||
            !make_queue(D3D12_COMMAND_LIST_TYPE_COMPUTE, ctx->compute_queue) ||
            !make_queue(D3D12_COMMAND_LIST_TYPE_COPY, ctx->copy_queue)) {
            return nullptr;
        }

        if (FAILED(ctx->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&ctx->graphics_fence))) ||
            FAILED(ctx->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&ctx->compute_fence))) ||
            FAILED(ctx->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&ctx->copy_fence)))) {
            return nullptr;
        }
        ctx->graphics_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ctx->graphics_event) {
            return nullptr;
        }

        constexpr D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
        };
        IUnknown* queues[] = {ctx->graphics_queue.Get()};
        if (FAILED(fn_d3d11on12_create(
                ctx->device.Get(),
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels,
                static_cast<UINT>(std::size(levels)),
                queues,
                1,
                0,
                &ctx->d3d11_device,
                &ctx->d3d11_immediate,
                &ctx->feature_level))) {
            return nullptr;
        }
        if (FAILED(ctx->d3d11_device.As(&ctx->d3d11on12))) {
            return nullptr;
        }
        ComPtr<ID3D10Multithread> d3d11_mt;
        if (SUCCEEDED(ctx->d3d11_device.As(&d3d11_mt))) {
            d3d11_mt->SetMultithreadProtected(TRUE);
        }
        singleton = ctx;
        return ctx;
    }

    SharedD3D12Handles handles() noexcept {
        return SharedD3D12Handles{
            device.Get(),
            graphics_queue.Get(),
            compute_queue.Get(),
            copy_queue.Get(),
            compute_fence.Get(),
            copy_fence.Get(),
            &dx12_bytes,
        };
    }

    std::uint64_t query_total_managed_bytes(std::uint64_t d2d_owned_bytes) const noexcept {
        return d2d_owned_bytes +
            dx12_bytes.load(std::memory_order_relaxed) +
            tile_pool_bytes.load(std::memory_order_relaxed);
    }

    std::uint64_t signal_graphics() noexcept {
        if (!graphics_queue || !graphics_fence) return 0;
        std::lock_guard<std::mutex> lock(graphics_fence_mutex);
        const auto value = ++graphics_serial;
        if (FAILED(graphics_queue->Signal(graphics_fence.Get(), value))) {
            return 0;
        }
        return value;
    }

    void wait_graphics_value(std::uint64_t value) noexcept {
        if (!graphics_fence || value == 0) return;
        const auto completed = graphics_fence->GetCompletedValue();
        if (completed == UINT64_MAX || completed >= value) return;
        std::lock_guard<std::mutex> lock(graphics_fence_mutex);
        const auto recheck = graphics_fence->GetCompletedValue();
        if (recheck == UINT64_MAX || recheck >= value) return;
        if (graphics_event && SUCCEEDED(graphics_fence->SetEventOnCompletion(value, graphics_event))) {
            WaitForSingleObject(graphics_event, INFINITE);
        }
    }

    void wait_graphics_idle() noexcept {
        wait_graphics_value(signal_graphics());
    }

    void graphics_wait_copy(std::uint64_t copy_value) noexcept {
        if (copy_value > 0 && graphics_queue && copy_fence) {
            std::lock_guard<std::mutex> lock(graphics_fence_mutex);
            graphics_queue->Wait(copy_fence.Get(), copy_value);
        }
    }

    void drain_all_queues() noexcept {
        wait_graphics_idle();
        if (!device) return;
        ComPtr<ID3D12Fence> drain_fence;
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&drain_fence)))) {
            return;
        }
        const HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!evt) return;
        UINT64 seq = 0;
        for (ID3D12CommandQueue* q : {compute_queue.Get(), copy_queue.Get()}) {
            if (!q) continue;
            ++seq;
            if (SUCCEEDED(q->Signal(drain_fence.Get(), seq))) {
                const auto done = drain_fence->GetCompletedValue();
                if (done != UINT64_MAX && done < seq &&
                    SUCCEEDED(drain_fence->SetEventOnCompletion(seq, evt))) {
                    WaitForSingleObject(evt, 5000);
                }
            }
        }
        CloseHandle(evt);
    }

    std::shared_ptr<SharedTileSlot> acquire_tile(
        ID2D1DeviceContext* d2d_ctx,
        ID2D1Multithread* mt,
        UINT32 width,
        UINT32 height,
        float dpi,
        std::uint64_t pool_budget_bytes) noexcept {
        if (!device || !d3d11on12 || !d2d_ctx || width == 0 || height == 0) {
            return nullptr;
        }
        const std::uint64_t bytes = static_cast<std::uint64_t>(width) * height * 4;
        const std::uint64_t budget_cap = (std::min)(64ULL * 1024 * 1024,
                                                    (std::max)(bytes * 4, pool_budget_bytes));
        const auto completed_graphics = graphics_fence ? graphics_fence->GetCompletedValue() : 0;

        SharedTileSlot* chosen = nullptr;
        std::uint64_t wait_value = 0;
        {
            std::lock_guard<std::mutex> lock(pool_mutex_);
            if (pool_cleared_) return nullptr;

            // 1. Prefer an idle matching slot whose previous D2D read already retired on GPU.
            for (const auto& slot : slots_) {
                if (!slot->in_use && !slot->retired &&
                    slot->width == width && slot->height == height && slot->dpi == dpi &&
                    (completed_graphics == UINT64_MAX || completed_graphics >= slot->graphics_fence_value)) {
                    slot->in_use = true;
                    chosen = slot.get();
                    break;
                }
            }

            // 2. Evict completed unused slots of mismatched dimensions if pool grows large.
            if (!chosen) {
                for (auto it = slots_.begin(); it != slots_.end();) {
                    const auto& slot = *it;
                    if (!slot->in_use &&
                        (slot->width != width || slot->height != height || slot->dpi != dpi) &&
                        (completed_graphics == UINT64_MAX || completed_graphics >= slot->graphics_fence_value)) {
                        tile_pool_bytes.fetch_sub(slot->bytes, std::memory_order_relaxed);
                        it = slots_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            // 3. Allocate a new slot if within pool cap.
            if (!chosen &&
                slots_.size() < 48 &&
                tile_pool_bytes.load(std::memory_order_relaxed) + bytes <= budget_cap) {
                auto created = create_slot(d2d_ctx, mt, width, height, dpi, bytes);
                if (created) {
                    created->in_use = true;
                    chosen = created.get();
                    tile_pool_bytes.fetch_add(bytes, std::memory_order_relaxed);
                    slots_.push_back(std::move(created));
                }
            }

            // 4. Otherwise reuse the oldest idle matching slot after waiting for its fence.
            if (!chosen) {
                for (const auto& slot : slots_) {
                    if (!slot->in_use && !slot->retired &&
                        slot->width == width && slot->height == height && slot->dpi == dpi) {
                        if (!chosen || slot->graphics_fence_value < chosen->graphics_fence_value) {
                            chosen = slot.get();
                        }
                    }
                }
                if (chosen) {
                    chosen->in_use = true;
                    wait_value = chosen->graphics_fence_value;
                }
            }
        }

        if (!chosen) return nullptr;
        if (wait_value > 0) {
            wait_graphics_value(wait_value);
        }

        try {
            auto self = shared_from_this();
            return std::shared_ptr<SharedTileSlot>(chosen, [self](SharedTileSlot* slot) noexcept {
                self->release_tile(slot);
            });
        } catch (...) {
            release_tile(chosen);
            return nullptr;
        }
    }

    void clear_tile_pool() noexcept {
        wait_graphics_idle();
        std::lock_guard<std::mutex> lock(pool_mutex_);
        pool_cleared_ = true;
        for (auto it = slots_.begin(); it != slots_.end();) {
            if (!(*it)->in_use) {
                tile_pool_bytes.fetch_sub((*it)->bytes, std::memory_order_relaxed);
                it = slots_.erase(it);
            } else {
                (*it)->retired = true;
                ++it;
            }
        }
    }

private:
    SharedD3D12Context() = default;

    std::unique_ptr<SharedTileSlot> create_slot(
        ID2D1DeviceContext* d2d_ctx,
        ID2D1Multithread* mt,
        UINT32 width,
        UINT32 height,
        float dpi,
        std::uint64_t bytes) noexcept {
        auto slot = std::unique_ptr<SharedTileSlot>(new (std::nothrow) SharedTileSlot());
        if (!slot) return nullptr;
        slot->width = width;
        slot->height = height;
        slot->dpi = dpi;
        slot->bytes = bytes;

        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc = {1, 0};
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        if (FAILED(device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COMMON, nullptr,
                IID_PPV_ARGS(&slot->d3d12_resource)))) {
            return nullptr;
        }

        D3D11_RESOURCE_FLAGS d3d11_flags{};
        d3d11_flags.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

        if (mt) mt->Enter();
        HRESULT hr = d3d11on12->CreateWrappedResource(
            slot->d3d12_resource.Get(),
            &d3d11_flags,
            D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_STATE_COMMON,
            IID_PPV_ARGS(&slot->wrapped_resource));
        ComPtr<IDXGISurface> surface;
        if (SUCCEEDED(hr)) {
            hr = slot->wrapped_resource.As(&surface);
        }
        if (SUCCEEDED(hr)) {
            const auto props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                dpi, dpi);
            hr = d2d_ctx->CreateBitmapFromDxgiSurface(surface.Get(), &props, &slot->bitmap);
        }
        if (mt) mt->Leave();

        if (FAILED(hr) || !slot->bitmap) {
            return nullptr;
        }
        return slot;
    }

    void release_tile(SharedTileSlot* target) noexcept {
        if (!target) return;
        std::lock_guard<std::mutex> lock(pool_mutex_);
        target->in_use = false;
        if (target->retired || pool_cleared_) {
            for (auto it = slots_.begin(); it != slots_.end(); ++it) {
                if (it->get() == target) {
                    tile_pool_bytes.fetch_sub((*it)->bytes, std::memory_order_relaxed);
                    slots_.erase(it);
                    break;
                }
            }
        }
    }

    std::mutex pool_mutex_;
    std::vector<std::unique_ptr<SharedTileSlot>> slots_;
    bool pool_cleared_ = false;
};

}  // namespace leaflet_d3d12
