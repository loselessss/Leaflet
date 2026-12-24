#pragma once

#include "power_mode.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

namespace leaflet_d3d12 {

using Microsoft::WRL::ComPtr;

inline bool dx12_present_enabled() noexcept {
    static const bool enabled = [] {
        auto is_zero = [](const wchar_t* name) noexcept -> bool {
            wchar_t value[2]{};
            const auto length = GetEnvironmentVariableW(name, value, 2);
            return length == 1 && value[0] == L'0';
        };
        return !is_zero(L"LEAFLET_DX12_TILES") &&
            !is_zero(L"LEAFLET_DX12_PRESENT") &&
            !is_zero(L"LEAFLET_D3D11ON12");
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
    wchar_t adapter_name[128]{};
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> graphics_queue;
    ComPtr<ID3D12CommandQueue> compute_queue;
    ComPtr<ID3D12CommandQueue> copy_queue;
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize_root_signature = nullptr;
    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;

    ComPtr<ID3D12Fence> graphics_fence;
    ComPtr<ID3D12Fence> compute_fence;
    ComPtr<ID3D12Fence> copy_fence;
    std::mutex graphics_queue_mutex;
    std::mutex graphics_wait_mutex;
    std::mutex copy_wait_mutex;
    std::uint64_t graphics_serial = 0;
    HANDLE graphics_event = nullptr;
    HANDLE copy_event = nullptr;

    std::atomic<std::uint64_t> dx12_bytes{0};
    std::atomic<std::uint64_t> tile_pool_bytes{0};

    ~SharedD3D12Context() {
        clear_tile_pool();
        drain_all_queues();
        if (graphics_event) {
            CloseHandle(graphics_event);
            graphics_event = nullptr;
        }
        if (copy_event) {
            CloseHandle(copy_event);
            copy_event = nullptr;
        }
    }

    static std::shared_ptr<SharedD3D12Context> create_hardware() noexcept {
        if (!dx12_present_enabled()) {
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
        static const HMODULE d3d12_mod = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!d3d12_mod) {
            return nullptr;
        }
        static const auto fn_d3d12_create = []() noexcept -> PFN_D3D12_CREATE_DEVICE {
            const auto addr = GetProcAddress(d3d12_mod, "D3D12CreateDevice");
            PFN_D3D12_CREATE_DEVICE fn = nullptr;
            std::memcpy(&fn, &addr, sizeof(fn));
            return fn;
        }();
        static const auto fn_serialize_root_sig = []() noexcept -> PFN_D3D12_SERIALIZE_ROOT_SIGNATURE {
            const auto addr = GetProcAddress(d3d12_mod, "D3D12SerializeRootSignature");
            PFN_D3D12_SERIALIZE_ROOT_SIGNATURE fn = nullptr;
            std::memcpy(&fn, &addr, sizeof(fn));
            return fn;
        }();
        if (!fn_d3d12_create || !fn_serialize_root_sig) {
            return nullptr;
        }

        auto ctx = std::shared_ptr<SharedD3D12Context>(new (std::nothrow) SharedD3D12Context());
        if (!ctx) return nullptr;
        ctx->serialize_root_signature = fn_serialize_root_sig;

        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&ctx->dxgi_factory)))) {
            return nullptr;
        }

        ComPtr<IDXGIFactory6> factory6;
        const bool has_factory6 = SUCCEEDED(ctx->dxgi_factory.As(&factory6));
        const DXGI_GPU_PREFERENCE gpu_pref = spdf_power::prefer_minimum_power_gpu()
            ? DXGI_GPU_PREFERENCE_MINIMUM_POWER
            : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> candidate;
            const HRESULT enum_hr = has_factory6
                ? factory6->EnumAdapterByGpuPreference(
                    index, gpu_pref, IID_PPV_ARGS(&candidate))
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
                wcsncpy_s(ctx->adapter_name, std::size(ctx->adapter_name), desc.Description, _TRUNCATE);
                ctx->device = std::move(candidate_device);
                constexpr D3D_FEATURE_LEVEL requested[] = {
                    D3D_FEATURE_LEVEL_12_1,
                    D3D_FEATURE_LEVEL_12_0,
                    D3D_FEATURE_LEVEL_11_1,
                    D3D_FEATURE_LEVEL_11_0,
                };
                D3D12_FEATURE_DATA_FEATURE_LEVELS levels_data{};
                levels_data.NumFeatureLevels = static_cast<UINT>(std::size(requested));
                levels_data.pFeatureLevelsRequested = requested;
                if (SUCCEEDED(ctx->device->CheckFeatureSupport(
                        D3D12_FEATURE_FEATURE_LEVELS, &levels_data, sizeof(levels_data)))) {
                    ctx->feature_level = levels_data.MaxSupportedFeatureLevel;
                } else {
                    ctx->feature_level = D3D_FEATURE_LEVEL_11_0;
                }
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
        ctx->copy_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ctx->graphics_event || !ctx->copy_event) {
            return nullptr;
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

    std::uint64_t query_total_managed_bytes(std::uint64_t extra_bytes) const noexcept {
        return extra_bytes +
            dx12_bytes.load(std::memory_order_relaxed) +
            tile_pool_bytes.load(std::memory_order_relaxed);
    }

    std::uint64_t signal_graphics() noexcept {
        if (!graphics_queue || !graphics_fence) return 0;
        std::lock_guard<std::mutex> lock(graphics_queue_mutex);
        const auto value = ++graphics_serial;
        if (FAILED(graphics_queue->Signal(graphics_fence.Get(), value))) {
            return 0;
        }
        return value;
    }

    void execute_graphics(ID3D12CommandList* list) noexcept {
        if (!graphics_queue || !list) return;
        std::lock_guard<std::mutex> lock(graphics_queue_mutex);
        ID3D12CommandList* lists[] = {list};
        graphics_queue->ExecuteCommandLists(1, lists);
    }

    std::uint64_t execute_graphics_and_signal(ID3D12CommandList* list) noexcept {
        if (!graphics_queue || !graphics_fence || !list) return 0;
        std::lock_guard<std::mutex> lock(graphics_queue_mutex);
        ID3D12CommandList* lists[] = {list};
        graphics_queue->ExecuteCommandLists(1, lists);
        const auto value = ++graphics_serial;
        if (FAILED(graphics_queue->Signal(graphics_fence.Get(), value))) {
            return 0;
        }
        return value;
    }

    std::uint64_t graphics_wait_copy_and_execute_and_signal(
        std::uint64_t copy_value,
        ID3D12CommandList* list) noexcept {
        if (!graphics_queue || !graphics_fence || !list) return 0;
        std::lock_guard<std::mutex> lock(graphics_queue_mutex);
        if (copy_value > 0 && copy_fence) {
            graphics_queue->Wait(copy_fence.Get(), copy_value);
        }
        ID3D12CommandList* lists[] = {list};
        graphics_queue->ExecuteCommandLists(1, lists);
        const auto value = ++graphics_serial;
        if (FAILED(graphics_queue->Signal(graphics_fence.Get(), value))) {
            return 0;
        }
        return value;
    }

    void wait_fence_event(ID3D12Fence* fence, HANDLE evt, std::uint64_t value) noexcept {
        if (!fence || !evt || value == 0) return;
        if (FAILED(fence->SetEventOnCompletion(value, evt))) return;
        auto progress = fence->GetCompletedValue();
        unsigned stalled_intervals = 0;
        for (;;) {
            const auto done = fence->GetCompletedValue();
            if (done == UINT64_MAX || done >= value) return;
            if (device && FAILED(device->GetDeviceRemovedReason())) return;
            const DWORD waited = WaitForSingleObject(evt, 10000);
            if (waited == WAIT_OBJECT_0) continue;
            if (waited != WAIT_TIMEOUT) return;
            const auto current = fence->GetCompletedValue();
            // A long dispatch may retire no fence until its final pixel.
            stalled_intervals = current == progress ? stalled_intervals + 1 : 0;
            if (stalled_intervals >= 12 && current < value && device) {
                ComPtr<ID3D12Device5> stalled;
                if (SUCCEEDED(device.As(&stalled))) {
                    stalled->RemoveDevice();
                    return;
                }
            }
            progress = current;
        }
    }

    void wait_graphics_value(std::uint64_t value) noexcept {
        if (!graphics_fence || value == 0) return;
        const auto completed = graphics_fence->GetCompletedValue();
        if (completed == UINT64_MAX || completed >= value) return;
        std::lock_guard<std::mutex> lock(graphics_wait_mutex);
        const auto recheck = graphics_fence->GetCompletedValue();
        if (recheck == UINT64_MAX || recheck >= value) return;
        wait_fence_event(graphics_fence.Get(), graphics_event, value);
    }

    void wait_copy_value(std::uint64_t value) noexcept {
        if (!copy_fence || value == 0) return;
        const auto completed = copy_fence->GetCompletedValue();
        if (completed == UINT64_MAX || completed >= value) return;
        std::lock_guard<std::mutex> lock(copy_wait_mutex);
        const auto recheck = copy_fence->GetCompletedValue();
        if (recheck == UINT64_MAX || recheck >= value) return;
        wait_fence_event(copy_fence.Get(), copy_event, value);
    }

    void wait_graphics_idle() noexcept {
        wait_graphics_value(signal_graphics());
    }

    void graphics_wait_copy(std::uint64_t copy_value) noexcept {
        if (copy_value > 0 && graphics_queue && copy_fence) {
            std::lock_guard<std::mutex> lock(graphics_queue_mutex);
            graphics_queue->Wait(copy_fence.Get(), copy_value);
        }
    }

    void graphics_wait_copy_batch(std::uint64_t max_copy_value) noexcept {
        graphics_wait_copy(max_copy_value);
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
                wait_fence_event(drain_fence.Get(), evt, seq);
            }
        }
        CloseHandle(evt);
    }

    std::shared_ptr<SharedTileSlot> acquire_tile(
        UINT32 width,
        UINT32 height,
        float dpi,
        std::uint64_t pool_budget_bytes) noexcept {
        if (!device || !width || !height || width > 1028 || height > 1028 ||
            !(dpi > 0.f) || !std::isfinite(dpi)) {
            return nullptr;
        }
        const std::uint64_t bytes = static_cast<std::uint64_t>(width) * height * 4;
        const std::uint64_t budget_cap = (std::min)(64ULL * 1024 * 1024,
                                                    (std::max)(bytes * 4, pool_budget_bytes));
        const auto completed_graphics = graphics_fence ? graphics_fence->GetCompletedValue() : 0;
        const auto completed_copy = copy_fence ? copy_fence->GetCompletedValue() : 0;
        if (completed_graphics == UINT64_MAX || completed_copy == UINT64_MAX) return nullptr;
        const auto slot_done = [&](const SharedTileSlot& s) noexcept {
            return (completed_graphics == UINT64_MAX || completed_graphics >= s.graphics_fence_value) &&
                   (completed_copy == UINT64_MAX || completed_copy >= s.copy_fence_value);
        };

        SharedTileSlot* chosen = nullptr;
        std::uint64_t wait_gfx = 0;
        std::uint64_t wait_copy = 0;
        {
            std::lock_guard<std::mutex> lock(pool_mutex_);
            if (pool_cleared_) return nullptr;

            // 1. Prefer an idle matching slot whose previous copy and read already retired on GPU.
            for (const auto& slot : slots_) {
                if (!slot->in_use && !slot->retired &&
                    slot->width == width && slot->height == height && slot->dpi == dpi &&
                    slot_done(*slot)) {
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
                        slot_done(*slot)) {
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
                auto created = create_slot(width, height, dpi, bytes);
                if (created) {
                    created->in_use = true;
                    chosen = created.get();
                    tile_pool_bytes.fetch_add(bytes, std::memory_order_relaxed);
                    slots_.push_back(std::move(created));
                }
            }

            // 4. Otherwise reuse the oldest idle matching slot after waiting for both fences.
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
                    wait_gfx = chosen->graphics_fence_value;
                    wait_copy = chosen->copy_fence_value;
                }
            }
        }

        if (!chosen) return nullptr;
        if (wait_gfx > 0) {
            wait_graphics_value(wait_gfx);
        }
        if (wait_copy > 0) {
            wait_copy_value(wait_copy);
        }
        if ((wait_gfx || wait_copy) && FAILED(device->GetDeviceRemovedReason())) {
            release_tile(chosen);
            return nullptr;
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
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        if (FAILED(device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COMMON, nullptr,
                IID_PPV_ARGS(&slot->d3d12_resource)))) {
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
