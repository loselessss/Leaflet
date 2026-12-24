#pragma once

#include "d3d12_shared.h"
#include "power_mode.h"
#include "leaflet_dx12_quad_vs.h"
#include "leaflet_dx12_solid_ps.h"
#include "leaflet_dx12_tex_nearest_ps.h"
#include "leaflet_dx12_tex_linear_ps.h"
#include "leaflet_dx12_night_ps.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <deque>
#include <condition_variable>
#include <unordered_map>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace leaflet_d3d12 {

struct Dx12Texture {
    ComPtr<ID3D12Resource> resource;
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 depth = 1;
    DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    std::uint64_t bytes = 0;
    std::uint64_t last_fence = 0;
};

struct TileCopyItem {
    ID3D12Resource* src = nullptr;
    UINT32 src_x = 0;
    UINT32 src_y = 0;
    UINT32 dst_x = 0;
    UINT32 dst_y = 0;
    UINT32 w = 0;
    UINT32 h = 0;
    std::uint64_t copy_fence_value = 0;
};

class Dx12Compositor {
public:
    static constexpr UINT SWAP_BUFFER_COUNT = 2;
    static constexpr UINT SRV_PER_FRAME = 1024;
    static constexpr UINT TOTAL_SRVS = SWAP_BUFFER_COUNT * SRV_PER_FRAME;

    // Only Qt reader surfaces opt in. Direct ABI and readback clients stay synchronous.
    static inline std::mutex registry_mutex;
    static inline std::unordered_map<HWND, Dx12Compositor*> registry;
    void register_window(HWND hwnd) {
        std::lock_guard<std::mutex> lock(registry_mutex);
        registry[hwnd] = this;
        window_ = hwnd;
    }

    HANDLE enable_delivery() noexcept {
        if (!ready_) {
            ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!ready_) return nullptr;
            try {
                presenter_ = std::thread([this] { present_loop(); });
            } catch (...) {
                CloseHandle(ready_);
                ready_ = nullptr;
                return nullptr;
            }
        }
        HANDLE copy = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), ready_, GetCurrentProcess(),
                             &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) return nullptr;
        asynchronous_ = true;
        return copy;
    }

    void hold_current_frame() noexcept {
        if (asynchronous_ && frame_open_) hold_next_ = true;
    }

    bool worker_enabled() const noexcept { return asynchronous_; }
    DWORD delivery_thread() const noexcept { return delivery_tid_.load(); }

    HRESULT delivery_status() noexcept {
        std::lock_guard<std::mutex> lock(delivery_mutex_);
        return busy_ ? E_PENDING : delivery_result_;
    }

    ~Dx12Compositor() {
        if (window_) {
            std::lock_guard<std::mutex> lock(registry_mutex);
            auto it = registry.find(window_);
            if (it != registry.end() && it->second == this) registry.erase(it);
        }
        if (presenter_.joinable()) {
            {
                std::lock_guard<std::mutex> lock(delivery_mutex_);
                quitting_ = true;
            }
            delivery_cv_.notify_one();
            presenter_.join();
        }
        if (ready_) CloseHandle(ready_);
        if (ctx_) {
            ctx_->wait_graphics_idle();
        }
        retired_.clear();
        for (auto& refs : frame_refs_) refs.clear();
        for (auto& bb : back_buffers_) bb.Reset();
        night_source_copy_.reset();
        night_mask_rt_.reset();
        night_lut_3d_.reset();
        transient_pool_.clear();
        readback_buf_.Reset();
    }

    UINT32 width() const noexcept { return width_; }
    UINT32 height() const noexcept { return height_; }
    bool has_draws() const noexcept { return has_draws_; }
    bool night_lut_ready() const noexcept { return night_lut_3d_ != nullptr && night_lut_edge_ >= 2; }

    HRESULT initialize(std::shared_ptr<SharedD3D12Context> ctx,
                       IDXGISwapChain3* swap_chain,
                       UINT32 width,
                       UINT32 height) noexcept {
        if (!ctx || !ctx->device || !ctx->serialize_root_signature || !swap_chain) {
            return E_INVALIDARG;
        }
        ctx_ = std::move(ctx);
        auto* dev = ctx_->device.Get();

        HRESULT hr = create_pipelines(dev);
        if (FAILED(hr)) return hr;

        D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
        rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtv_desc.NumDescriptors = 4;
        hr = dev->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap_));
        if (FAILED(hr)) return hr;
        rtv_stride_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

        D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
        srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srv_desc.NumDescriptors = TOTAL_SRVS;
        srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hr = dev->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&srv_heap_));
        if (FAILED(hr)) return hr;
        srv_stride_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        for (UINT i = 0; i < SWAP_BUFFER_COUNT; ++i) {
            hr = dev->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame_alloc_[i]));
            if (FAILED(hr)) return hr;
        }
        hr = dev->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, frame_alloc_[0].Get(), nullptr,
            IID_PPV_ARGS(&frame_list_));
        if (FAILED(hr)) return hr;
        frame_list_->Close();

        hr = dev->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&copy_alloc_));
        if (FAILED(hr)) return hr;
        hr = dev->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, copy_alloc_.Get(), nullptr,
            IID_PPV_ARGS(&copy_list_));
        if (FAILED(hr)) return hr;
        copy_list_->Close();

        return recreate_back_buffers(swap_chain, width, height);
    }

    void release_back_buffers() noexcept {
        if (asynchronous_) {
            // Shutdown only. Present may synchronously message the HWND owner.
            while (delivery_status() == E_PENDING) {
                if (MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_SENDMESSAGE) == WAIT_OBJECT_0) {
                    MSG msg{};
                    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
                }
            }
        }
        drain_copies();
        if (frame_open_) {
            frame_list_->Close();
            frame_open_ = false;
        }
        if (ctx_) ctx_->wait_graphics_idle();
        for (UINT i = 0; i < SWAP_BUFFER_COUNT; ++i) {
            back_buffers_[i].Reset();
            frame_refs_[i].clear();
            frame_fences_[i] = 0;
        }
        night_source_copy_.reset();
        night_mask_rt_.reset();
        retired_.clear();
    }

    HRESULT recreate_back_buffers(IDXGISwapChain3* swap_chain,
                                  UINT32 width,
                                  UINT32 height) noexcept {
        if (!ctx_ || !ctx_->device || !swap_chain || width == 0 || height == 0) {
            return E_INVALIDARG;
        }
        auto* dev = ctx_->device.Get();
        const auto base = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < SWAP_BUFFER_COUNT; ++i) {
            const HRESULT hr = swap_chain->GetBuffer(i, IID_PPV_ARGS(&back_buffers_[i]));
            if (FAILED(hr)) return hr;
            D3D12_CPU_DESCRIPTOR_HANDLE rtv{base.ptr + static_cast<SIZE_T>(i) * rtv_stride_};
            dev->CreateRenderTargetView(back_buffers_[i].Get(), nullptr, rtv);
        }
        width_ = width;
        height_ = height;
        if (asynchronous_) {
            const auto status = delivery_status();
            if (FAILED(status)) return status;
        }
        hold_next_ = false;
        current_back_buffer_ = swap_chain->GetCurrentBackBufferIndex();
        return S_OK;
    }

    HRESULT create_texture_2d(UINT32 width,
                              UINT32 height,
                              DXGI_FORMAT format,
                              D3D12_RESOURCE_FLAGS flags,
                              D3D12_RESOURCE_STATES initial_state,
                              std::shared_ptr<Dx12Texture>& out) noexcept {
        out.reset();
        if (!ctx_ || !ctx_->device || width == 0 || height == 0) return E_INVALIDARG;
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
        desc.Format = format;
        desc.SampleDesc = {1, 0};
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = flags;

        ComPtr<ID3D12Resource> res;
        const HRESULT hr = ctx_->device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state, nullptr, IID_PPV_ARGS(&res));
        if (FAILED(hr)) return hr;

        try {
            auto tex = std::make_shared<Dx12Texture>();
            tex->resource = std::move(res);
            tex->width = width;
            tex->height = height;
            tex->depth = 1;
            tex->format = format;
            tex->state = initial_state;
            const std::uint64_t bpp = (format == DXGI_FORMAT_A8_UNORM) ? 1 : 4;
            tex->bytes = static_cast<std::uint64_t>(width) * height * bpp;
            out = std::move(tex);
            return S_OK;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    std::shared_ptr<Dx12Texture> acquire_transient_texture(UINT32 width, UINT32 height) noexcept {
        if (!ctx_ || width == 0 || height == 0) return nullptr;
        const auto completed = ctx_->graphics_fence ? ctx_->graphics_fence->GetCompletedValue() : 0;
        std::shared_ptr<Dx12Texture> chosen;
        for (auto it = transient_pool_.begin(); it != transient_pool_.end();) {
            auto& entry = *it;
            if (!entry) {
                it = transient_pool_.erase(it);
                continue;
            }
            const bool done = (completed == UINT64_MAX || completed >= entry->last_fence);
            if (!chosen && done && entry.use_count() == 1 &&
                    entry->width == width && entry->height == height) {
                chosen = entry;
                break;
            }
            if (done && entry.use_count() == 1 && transient_pool_.size() > 6 &&
                    (entry->width != width || entry->height != height)) {
                it = transient_pool_.erase(it);
                continue;
            }
            ++it;
        }
        if (chosen) return chosen;
        if (create_texture_2d(width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, chosen) != S_OK) {
            return nullptr;
        }
        try {
            if (transient_pool_.size() >= 12) {
                for (auto it = transient_pool_.begin(); it != transient_pool_.end();) {
                    const bool done = (*it) && (completed == UINT64_MAX || completed >= (*it)->last_fence);
                    if (done && it->use_count() == 1) {
                        it = transient_pool_.erase(it);
                        if (transient_pool_.size() < 12) break;
                    } else {
                        ++it;
                    }
                }
            }
            transient_pool_.push_back(chosen);
        } catch (...) {}
        return chosen;
    }

    HRESULT upload_texture_2d(const void* pixels,
                              UINT32 width,
                              UINT32 height,
                              UINT32 stride,
                              DXGI_FORMAT format,
                              std::shared_ptr<Dx12Texture>& out) noexcept {
        out.reset();
        if (!ctx_ || !ctx_->device || !pixels || width == 0 || height == 0) return E_INVALIDARG;
        const UINT32 bpp = (format == DXGI_FORMAT_A8_UNORM) ? 1u : 4u;
        if (stride < width * bpp) return E_INVALIDARG;

        std::shared_ptr<Dx12Texture> tex;
        HRESULT hr = create_texture_2d(
            width, height, format, D3D12_RESOURCE_FLAG_NONE,
            D3D12_RESOURCE_STATE_COPY_DEST, tex);
        if (FAILED(hr)) return hr;

        const UINT64 row_bytes = static_cast<UINT64>(width) * bpp;
        const UINT64 aligned_pitch = (row_bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
            ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) - 1);
        const UINT64 upload_size = aligned_pitch * height;

        ComPtr<ID3D12Resource> staging;
        hr = create_buffer(upload_size, D3D12_HEAP_TYPE_UPLOAD,
            D3D12_RESOURCE_STATE_GENERIC_READ, staging);
        if (FAILED(hr)) return hr;

        void* mapped = nullptr;
        const D3D12_RANGE no_read{0, 0};
        hr = staging->Map(0, &no_read, &mapped);
        if (FAILED(hr)) return hr;
        const auto* src = static_cast<const std::uint8_t*>(pixels);
        auto* dst = static_cast<std::uint8_t*>(mapped);
        for (UINT32 y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<std::size_t>(y) * aligned_pitch,
                        src + static_cast<std::size_t>(y) * stride,
                        static_cast<std::size_t>(row_bytes));
        }
        staging->Unmap(0, nullptr);

        std::lock_guard<std::mutex> lock(copy_mutex_);
        if (!copy_list_) {
            const auto acquired = acquire_copy_list();
            if (FAILED(acquired)) return acquired;
        }
        ctx_->wait_graphics_value(copy_fence_val_);
        reap_retired_locked();
        hr = copy_alloc_->Reset();
        if (SUCCEEDED(hr)) hr = copy_list_->Reset(copy_alloc_.Get(), nullptr);
        if (FAILED(hr)) return hr;

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = tex->resource.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = staging.Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset = 0;
        src_loc.PlacedFootprint.Footprint.Format = format;
        src_loc.PlacedFootprint.Footprint.Width = width;
        src_loc.PlacedFootprint.Footprint.Height = height;
        src_loc.PlacedFootprint.Footprint.Depth = 1;
        src_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(aligned_pitch);

        copy_list_->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
        transition_res(copy_list_.Get(), tex->resource.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        tex->state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        hr = copy_list_->Close();
        if (FAILED(hr)) return hr;
        if (asynchronous_) {
            hr = enqueue_copy(tex->resource, staging, 0, nullptr);
            if (FAILED(hr)) return hr;
        } else {
            copy_fence_val_ =
                ctx_->execute_graphics_and_signal(copy_list_.Get());
            tex->last_fence = copy_fence_val_;
            retire_locked(std::move(staging), copy_fence_val_);
            retire_locked(tex->resource, copy_fence_val_);
        }
        out = std::move(tex);
        return S_OK;
    }

    HRESULT upload_subrect(Dx12Texture& dst_tex,
                           UINT32 dst_x,
                           UINT32 dst_y,
                           const void* pixels,
                           UINT32 width,
                           UINT32 height,
                           UINT32 stride) noexcept {
        if (!ctx_ || !ctx_->device || !dst_tex.resource || !pixels ||
                width == 0 || height == 0 || stride < width * 4) {
            return E_INVALIDARG;
        }
        const UINT64 row_bytes = static_cast<UINT64>(width) * 4;
        const UINT64 aligned_pitch = (row_bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
            ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) - 1);
        const UINT64 upload_size = aligned_pitch * height;

        ComPtr<ID3D12Resource> staging;
        HRESULT hr = create_buffer(upload_size, D3D12_HEAP_TYPE_UPLOAD,
            D3D12_RESOURCE_STATE_GENERIC_READ, staging);
        if (FAILED(hr)) return hr;

        void* mapped = nullptr;
        const D3D12_RANGE no_read{0, 0};
        hr = staging->Map(0, &no_read, &mapped);
        if (FAILED(hr)) return hr;
        const auto* src = static_cast<const std::uint8_t*>(pixels);
        auto* dst = static_cast<std::uint8_t*>(mapped);
        for (UINT32 y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<std::size_t>(y) * aligned_pitch,
                        src + static_cast<std::size_t>(y) * stride,
                        static_cast<std::size_t>(row_bytes));
        }
        staging->Unmap(0, nullptr);

        std::lock_guard<std::mutex> lock(copy_mutex_);
        if (!copy_list_) {
            const auto acquired = acquire_copy_list();
            if (FAILED(acquired)) return acquired;
        }
        ctx_->wait_graphics_value(copy_fence_val_);
        reap_retired_locked();
        hr = copy_alloc_->Reset();
        if (SUCCEEDED(hr)) hr = copy_list_->Reset(copy_alloc_.Get(), nullptr);
        if (FAILED(hr)) return hr;

        if (dst_tex.state != D3D12_RESOURCE_STATE_COPY_DEST) {
            transition_res(copy_list_.Get(), dst_tex.resource.Get(),
                dst_tex.state, D3D12_RESOURCE_STATE_COPY_DEST);
            dst_tex.state = D3D12_RESOURCE_STATE_COPY_DEST;
        }

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = dst_tex.resource.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = staging.Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset = 0;
        src_loc.PlacedFootprint.Footprint.Format = dst_tex.format;
        src_loc.PlacedFootprint.Footprint.Width = width;
        src_loc.PlacedFootprint.Footprint.Height = height;
        src_loc.PlacedFootprint.Footprint.Depth = 1;
        src_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(aligned_pitch);

        copy_list_->CopyTextureRegion(&dst_loc, dst_x, dst_y, 0, &src_loc, nullptr);
        transition_res(copy_list_.Get(), dst_tex.resource.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        dst_tex.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        hr = copy_list_->Close();
        if (FAILED(hr)) return hr;
        if (asynchronous_) {
            hr = enqueue_copy(dst_tex.resource, staging, 0, nullptr);
            if (FAILED(hr)) return hr;
        } else {
            copy_fence_val_ =
                ctx_->execute_graphics_and_signal(copy_list_.Get());
            dst_tex.last_fence = copy_fence_val_;
            retire_locked(std::move(staging), copy_fence_val_);
            retire_locked(dst_tex.resource, copy_fence_val_);
        }
        return S_OK;
    }

    HRESULT upload_texture_3d(const unsigned char* rgba, UINT32 edge) noexcept {
        if (!rgba && edge == 0) {
            night_lut_3d_.reset();
            night_lut_edge_ = 0;
            return S_OK;
        }
        if (!ctx_ || !ctx_->device || !rgba || edge < 2 || edge > 65) return E_INVALIDARG;

        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        desc.Width = edge;
        desc.Height = edge;
        desc.DepthOrArraySize = static_cast<UINT16>(edge);
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc = {1, 0};
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        ComPtr<ID3D12Resource> res;
        HRESULT hr = ctx_->device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&res));
        if (FAILED(hr)) return hr;

        const UINT64 row_bytes = static_cast<UINT64>(edge) * 4;
        const UINT64 aligned_pitch = (row_bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
            ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) - 1);
        const UINT64 slice_pitch = aligned_pitch * edge;
        const UINT64 upload_size = slice_pitch * edge;

        ComPtr<ID3D12Resource> staging;
        hr = create_buffer(upload_size, D3D12_HEAP_TYPE_UPLOAD,
            D3D12_RESOURCE_STATE_GENERIC_READ, staging);
        if (FAILED(hr)) return hr;

        void* mapped = nullptr;
        const D3D12_RANGE no_read{0, 0};
        hr = staging->Map(0, &no_read, &mapped);
        if (FAILED(hr)) return hr;
        auto* dst = static_cast<std::uint8_t*>(mapped);
        for (UINT32 z = 0; z < edge; ++z) {
            for (UINT32 y = 0; y < edge; ++y) {
                const auto src_off = (static_cast<std::size_t>(z) * edge + y) * row_bytes;
                const auto dst_off = static_cast<std::size_t>(z) * slice_pitch +
                    static_cast<std::size_t>(y) * aligned_pitch;
                std::memcpy(dst + dst_off, rgba + src_off, static_cast<std::size_t>(row_bytes));
            }
        }
        staging->Unmap(0, nullptr);

        std::lock_guard<std::mutex> lock(copy_mutex_);
        if (!copy_list_) {
            const auto acquired = acquire_copy_list();
            if (FAILED(acquired)) return acquired;
        }
        ctx_->wait_graphics_value(copy_fence_val_);
        reap_retired_locked();
        hr = copy_alloc_->Reset();
        if (SUCCEEDED(hr)) hr = copy_list_->Reset(copy_alloc_.Get(), nullptr);
        if (FAILED(hr)) return hr;

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = res.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = staging.Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset = 0;
        src_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        src_loc.PlacedFootprint.Footprint.Width = edge;
        src_loc.PlacedFootprint.Footprint.Height = edge;
        src_loc.PlacedFootprint.Footprint.Depth = edge;
        src_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(aligned_pitch);

        copy_list_->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
        transition_res(copy_list_.Get(), res.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        hr = copy_list_->Close();
        if (FAILED(hr)) return hr;
        if (asynchronous_) {
            hr = enqueue_copy(res, staging, 0, nullptr);
            if (FAILED(hr)) return hr;
        } else {
            copy_fence_val_ =
                ctx_->execute_graphics_and_signal(copy_list_.Get());
            retire_locked(std::move(staging), copy_fence_val_);
            retire_locked(res, copy_fence_val_);
        }

        try {
            auto tex = std::make_shared<Dx12Texture>();
            tex->resource = std::move(res);
            tex->width = edge;
            tex->height = edge;
            tex->depth = edge;
            tex->format = DXGI_FORMAT_R8G8B8A8_UNORM;
            tex->state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            tex->bytes = static_cast<std::uint64_t>(edge) * edge * edge * 4;
            tex->last_fence = copy_fence_val_;
            night_lut_3d_ = std::move(tex);
            night_lut_edge_ = edge;
            return S_OK;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT copy_subrect(Dx12Texture& dst,
                         UINT32 dst_x,
                         UINT32 dst_y,
                         Dx12Texture& src,
                         UINT32 src_x,
                         UINT32 src_y,
                         UINT32 w,
                         UINT32 h) noexcept {
        if (!ctx_ || !dst.resource || !src.resource || w == 0 || h == 0) return E_INVALIDARG;
        if (src_x + w > src.width || src_y + h > src.height ||
                dst_x + w > dst.width || dst_y + h > dst.height) {
            return E_INVALIDARG;
        }
        std::lock_guard<std::mutex> lock(copy_mutex_);
        if (!copy_list_) {
            const auto acquired = acquire_copy_list();
            if (FAILED(acquired)) return acquired;
        }
        ctx_->wait_graphics_value(copy_fence_val_);
        reap_retired_locked();
        HRESULT hr = copy_alloc_->Reset();
        if (SUCCEEDED(hr)) hr = copy_list_->Reset(copy_alloc_.Get(), nullptr);
        if (FAILED(hr)) return hr;

        if (dst.state != D3D12_RESOURCE_STATE_COPY_DEST) {
            transition_res(copy_list_.Get(), dst.resource.Get(),
                dst.state, D3D12_RESOURCE_STATE_COPY_DEST);
            dst.state = D3D12_RESOURCE_STATE_COPY_DEST;
        }
        if (src.state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
            transition_res(copy_list_.Get(), src.resource.Get(),
                src.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            src.state = D3D12_RESOURCE_STATE_COPY_SOURCE;
        }

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = dst.resource.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = src.resource.Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

        D3D12_BOX box{src_x, src_y, 0, src_x + w, src_y + h, 1};
        copy_list_->CopyTextureRegion(&dst_loc, dst_x, dst_y, 0, &src_loc, &box);

        transition_res(copy_list_.Get(), dst.resource.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        dst.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        transition_res(copy_list_.Get(), src.resource.Get(),
            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        src.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        hr = copy_list_->Close();
        if (FAILED(hr)) return hr;
        if (asynchronous_) {
            hr = enqueue_copy(dst.resource, src.resource, 0, nullptr);
            if (FAILED(hr)) return hr;
        } else {
            copy_fence_val_ =
                ctx_->execute_graphics_and_signal(copy_list_.Get());
            dst.last_fence = copy_fence_val_;
            src.last_fence = copy_fence_val_;
            retire_locked(dst.resource, copy_fence_val_);
            retire_locked(src.resource, copy_fence_val_);
        }
        return S_OK;
    }

    HRESULT copy_tiles_batch(Dx12Texture& dst,
                             const TileCopyItem* items,
                             std::size_t count,
                             std::uint64_t* out_signal,
                             const std::vector<std::shared_ptr<SharedTileSlot>>& slots) noexcept {
        if (out_signal) *out_signal = 0;
        if (count == 0) return S_OK;
        if (!ctx_ || !dst.resource || !items) return E_INVALIDARG;

        std::uint64_t max_copy_fence = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (items[i].copy_fence_value > max_copy_fence) {
                max_copy_fence = items[i].copy_fence_value;
            }
        }

        std::lock_guard<std::mutex> lock(copy_mutex_);
        if (!copy_list_) {
            const auto acquired = acquire_copy_list();
            if (FAILED(acquired)) return acquired;
        }
        ctx_->wait_graphics_value(copy_fence_val_);
        reap_retired_locked();
        HRESULT hr = copy_alloc_->Reset();
        if (SUCCEEDED(hr)) hr = copy_list_->Reset(copy_alloc_.Get(), nullptr);
        if (FAILED(hr)) return hr;

        if (dst.state != D3D12_RESOURCE_STATE_COPY_DEST) {
            transition_res(copy_list_.Get(), dst.resource.Get(),
                dst.state, D3D12_RESOURCE_STATE_COPY_DEST);
            dst.state = D3D12_RESOURCE_STATE_COPY_DEST;
        }

        std::vector<D3D12_RESOURCE_BARRIER> pre_barriers;
        std::vector<D3D12_RESOURCE_BARRIER> post_barriers;
        pre_barriers.reserve(count);
        post_barriers.reserve(count + 1);

        auto contains_res = [](const std::vector<D3D12_RESOURCE_BARRIER>& vec, ID3D12Resource* r) {
            for (const auto& b : vec) {
                if (b.Transition.pResource == r) return true;
            }
            return false;
        };

        for (std::size_t i = 0; i < count; ++i) {
            if (!items[i].src || items[i].w == 0 || items[i].h == 0) continue;
            if (!contains_res(pre_barriers, items[i].src)) {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource = items[i].src;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                pre_barriers.push_back(b);

                b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                b.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                post_barriers.push_back(b);
            }
        }
        if (!pre_barriers.empty()) {
            copy_list_->ResourceBarrier(static_cast<UINT>(pre_barriers.size()), pre_barriers.data());
        }

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = dst.resource.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

        for (std::size_t i = 0; i < count; ++i) {
            const auto& item = items[i];
            if (!item.src || item.w == 0 || item.h == 0) continue;
            if (item.dst_x + item.w > dst.width || item.dst_y + item.h > dst.height) continue;
            D3D12_TEXTURE_COPY_LOCATION src_loc{};
            src_loc.pResource = item.src;
            src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_BOX box{item.src_x, item.src_y, 0, item.src_x + item.w, item.src_y + item.h, 1};
            copy_list_->CopyTextureRegion(&dst_loc, item.dst_x, item.dst_y, 0, &src_loc, &box);
        }

        D3D12_RESOURCE_BARRIER dst_done{};
        dst_done.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        dst_done.Transition.pResource = dst.resource.Get();
        dst_done.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        dst_done.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        dst_done.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        post_barriers.push_back(dst_done);
        copy_list_->ResourceBarrier(static_cast<UINT>(post_barriers.size()), post_barriers.data());
        dst.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        hr = copy_list_->Close();
        if (FAILED(hr)) return hr;
        if (asynchronous_) return enqueue_copy(dst.resource, {}, max_copy_fence, &slots);
        copy_fence_val_ = ctx_->graphics_wait_copy_and_execute_and_signal(
            max_copy_fence, copy_list_.Get());
        dst.last_fence = copy_fence_val_;
        retire_locked(dst.resource, copy_fence_val_);
        for (std::size_t i = 0; i < count; ++i) {
            if (items[i].src && items[i].w > 0 && items[i].h > 0) {
                retire_locked(ComPtr<ID3D12Resource>(items[i].src), copy_fence_val_);
            }
        }
        if (out_signal) *out_signal = copy_fence_val_;
        return S_OK;
    }

    HRESULT begin_frame(IDXGISwapChain3* swap_chain, std::uint32_t argb) noexcept {
        if (!ctx_ || !swap_chain || width_ == 0 || height_ == 0 || frame_open_) {
            return E_UNEXPECTED;
        }
        if (asynchronous_) {
            const auto status = delivery_status();
            if (FAILED(status)) return status;
        }
        hold_next_ = false;
        current_back_buffer_ = swap_chain->GetCurrentBackBufferIndex();
        if (!back_buffers_[current_back_buffer_]) return E_UNEXPECTED;

        if (frame_fences_[current_back_buffer_] != 0) {
            ctx_->wait_graphics_value(frame_fences_[current_back_buffer_]);
        }
        {
            std::lock_guard<std::mutex> lock(copy_mutex_);
            reap_retired_locked();
        }
        frame_refs_[current_back_buffer_].clear();
        in_frame_textures_[current_back_buffer_].clear();

        HRESULT hr = frame_alloc_[current_back_buffer_]->Reset();
        if (SUCCEEDED(hr)) hr = frame_list_->Reset(frame_alloc_[current_back_buffer_].Get(), nullptr);
        if (FAILED(hr)) return hr;
        frame_open_ = true;

        srv_cursor_ = current_back_buffer_ * SRV_PER_FRAME;
        scissor_active_ = false;
        scissor_rect_ = {0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        has_draws_ = false;

        transition_res(frame_list_.Get(), back_buffers_[current_back_buffer_].Get(),
            D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);

        bind_frame_target(false);

        const float a = static_cast<float>((argb >> 24) & 0xff) / 255.0f;
        const float r = static_cast<float>((argb >> 16) & 0xff) / 255.0f;
        const float g = static_cast<float>((argb >> 8) & 0xff) / 255.0f;
        const float b = static_cast<float>(argb & 0xff) / 255.0f;
        const float clear_rgba[4] = {r * a, g * a, b * a, a};
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv{
            rtv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<SIZE_T>(current_back_buffer_) * rtv_stride_};
        frame_list_->ClearRenderTargetView(rtv, clear_rgba, 0, nullptr);
        return S_OK;
    }

    void set_scissor(LONG left, LONG top, LONG right, LONG bottom) noexcept {
        if (!frame_open_) return;
        scissor_rect_.left = (std::clamp)(left, 0L, static_cast<LONG>(width_));
        scissor_rect_.top = (std::clamp)(top, 0L, static_cast<LONG>(height_));
        scissor_rect_.right = (std::clamp)(right, scissor_rect_.left, static_cast<LONG>(width_));
        scissor_rect_.bottom = (std::clamp)(bottom, scissor_rect_.top, static_cast<LONG>(height_));
        scissor_active_ = true;
        frame_list_->RSSetScissorRects(1, &scissor_rect_);
    }

    void reset_scissor() noexcept {
        if (!frame_open_) return;
        scissor_active_ = false;
        scissor_rect_ = {0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        frame_list_->RSSetScissorRects(1, &scissor_rect_);
    }

    HRESULT draw_solid_rect(const SpdfD2DTransform& t,
                            float dpi,
                            float left,
                            float top,
                            float right,
                            float bottom,
                            std::uint32_t argb) noexcept {
        if (!frame_open_) return E_UNEXPECTED;
        const float a = static_cast<float>((argb >> 24) & 0xff) / 255.0f;
        const float r = static_cast<float>((argb >> 16) & 0xff) / 255.0f;
        const float g = static_cast<float>((argb >> 8) & 0xff) / 255.0f;
        const float b = static_cast<float>(argb & 0xff) / 255.0f;

        float cb[20];
        fill_cb(cb, t, dpi, left, top, right, bottom, r, g, b, a, 1.0f, 0.0f, 1.0f, 0.0f);
        frame_list_->SetPipelineState(pso_solid_over_.Get());
        frame_list_->SetGraphicsRoot32BitConstants(0, 20, cb, 0);
        frame_list_->DrawInstanced(4, 1, 0, 0);
        has_draws_ = true;
        return S_OK;
    }

    HRESULT draw_stroke_rect(const SpdfD2DTransform& t,
                             float dpi,
                             float left,
                             float top,
                             float right,
                             float bottom,
                             std::uint32_t argb,
                             float width) noexcept {
        if (!frame_open_) return E_UNEXPECTED;
        const float hw = width * 0.5f;
        HRESULT hr = draw_solid_rect(t, dpi, left - hw, top - hw, right + hw, top + hw, argb);
        if (SUCCEEDED(hr)) {
            hr = draw_solid_rect(t, dpi, left - hw, bottom - hw, right + hw, bottom + hw, argb);
        }
        if (SUCCEEDED(hr) && bottom - hw > top + hw) {
            hr = draw_solid_rect(t, dpi, left - hw, top + hw, left + hw, bottom - hw, argb);
            if (SUCCEEDED(hr)) {
                hr = draw_solid_rect(t, dpi, right - hw, top + hw, right + hw, bottom - hw, argb);
            }
        }
        return hr;
    }

    HRESULT draw_texture(const std::shared_ptr<Dx12Texture>& tex,
                         const SpdfD2DTransform& t,
                         float dpi,
                         float left,
                         float top,
                         float right,
                         float bottom,
                         float opacity,
                         bool linear,
                         bool source_copy = false,
                         const float* uv = nullptr) noexcept {
        if (!frame_open_ || !tex || !tex->resource) return E_UNEXPECTED;
        HRESULT hr = ensure_srv_room(3);
        if (FAILED(hr)) return hr;

        if (tex->state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
            transition_res(frame_list_.Get(), tex->resource.Get(),
                tex->state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            tex->state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }

        const UINT srv_slot = srv_cursor_;
        srv_cursor_ += 3;
        create_2d_srv(srv_slot, tex->resource.Get(), tex->format);

        const auto gpu_handle = D3D12_GPU_DESCRIPTOR_HANDLE{
            srv_heap_->GetGPUDescriptorHandleForHeapStart().ptr +
            static_cast<UINT64>(srv_slot) * srv_stride_};
        try {
            frame_refs_[current_back_buffer_].push_back(tex->resource);
            in_frame_textures_[current_back_buffer_].push_back(tex);
        } catch (...) {
            return E_OUTOFMEMORY;
        }

        const float u0 = uv ? uv[0] : 0.0f;
        const float v0 = uv ? uv[1] : 0.0f;
        const float u1 = uv ? uv[2] : 1.0f;
        const float v1 = uv ? uv[3] : 1.0f;
        const float is_a8 = (tex->format == DXGI_FORMAT_A8_UNORM) ? 1.0f : 0.0f;

        ID3D12PipelineState* pso = source_copy
            ? pso_tex_copy_.Get()
            : (linear ? pso_tex_linear_over_.Get() : pso_tex_nearest_over_.Get());

        float cb[20];
        fill_cb(cb, t, dpi, left, top, right, bottom, u0, v0, u1, v1,
            (std::clamp)(opacity, 0.0f, 1.0f), is_a8, 1.0f, 0.0f);
        frame_list_->SetPipelineState(pso);
        frame_list_->SetGraphicsRoot32BitConstants(0, 20, cb, 0);
        frame_list_->SetGraphicsRootDescriptorTable(1, gpu_handle);
        frame_list_->DrawInstanced(4, 1, 0, 0);
        has_draws_ = true;
        return S_OK;
    }

    HRESULT apply_document_night(const SpdfD2DNightPage* pages,
                                 std::uint32_t count,
                                 const std::vector<std::shared_ptr<Dx12Texture>>& masks,
                                 float dpi) noexcept {
        if (!frame_open_ || !pages || count == 0 || masks.size() != count) return E_INVALIDARG;
        if (!night_lut_3d_ || !night_lut_3d_->resource || night_lut_edge_ < 2) return S_FALSE;
        const HRESULT hr_srv = ensure_srv_room((count + 1u) * 3u);
        if (FAILED(hr_srv)) return hr_srv;

        if (!night_source_copy_ || night_source_copy_->width != width_ ||
                night_source_copy_->height != height_) {
            night_source_copy_.reset();
            night_mask_rt_.reset();
            HRESULT hr = create_texture_2d(
                width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_NONE,
                D3D12_RESOURCE_STATE_COPY_DEST, night_source_copy_);
            if (FAILED(hr)) return S_FALSE;
            hr = create_texture_2d(
                width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                D3D12_RESOURCE_STATE_RENDER_TARGET, night_mask_rt_);
            if (FAILED(hr)) {
                night_source_copy_.reset();
                return S_FALSE;
            }
            const D3D12_CPU_DESCRIPTOR_HANDLE mask_rtv{
                rtv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
                static_cast<SIZE_T>(2) * rtv_stride_};
            ctx_->device->CreateRenderTargetView(night_mask_rt_->resource.Get(), nullptr, mask_rtv);
        }

        // 1. Snapshot backbuffer to night_source_copy_.
        auto* bb = back_buffers_[current_back_buffer_].Get();
        transition_res(frame_list_.Get(), bb,
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (night_source_copy_->state != D3D12_RESOURCE_STATE_COPY_DEST) {
            transition_res(frame_list_.Get(), night_source_copy_->resource.Get(),
                night_source_copy_->state, D3D12_RESOURCE_STATE_COPY_DEST);
        }
        frame_list_->CopyResource(night_source_copy_->resource.Get(), bb);
        transition_res(frame_list_.Get(), night_source_copy_->resource.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        night_source_copy_->state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        // 2. Render composite mask onto night_mask_rt_ (preserving caller's scissor after).
        const auto saved_scissor_active = scissor_active_;
        const auto saved_scissor = scissor_rect_;
        if (night_mask_rt_->state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
            transition_res(frame_list_.Get(), night_mask_rt_->resource.Get(),
                night_mask_rt_->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
            night_mask_rt_->state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        }
        const D3D12_CPU_DESCRIPTOR_HANDLE mask_rtv{
            rtv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<SIZE_T>(2) * rtv_stride_};
        frame_list_->OMSetRenderTargets(1, &mask_rtv, FALSE, nullptr);
        const D3D12_RECT full_scissor{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        frame_list_->RSSetScissorRects(1, &full_scissor);
        const float zero[4] = {0, 0, 0, 0};
        frame_list_->ClearRenderTargetView(mask_rtv, zero, 0, nullptr);

        for (std::uint32_t i = 0; i < count; ++i) {
            if (!masks[i] || !masks[i]->resource) continue;
            const auto& page = pages[i];
            const HRESULT hr = draw_texture(
                masks[i], page.transform, dpi, 0.0f, 0.0f, page.width, page.height,
                1.0f, true, false, nullptr);
            if (FAILED(hr)) break;
        }

        // 3. Apply night-mode 3D LUT pass onto backbuffer.
        transition_res(frame_list_.Get(), night_mask_rt_->resource.Get(),
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        night_mask_rt_->state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        transition_res(frame_list_.Get(), bb,
            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

        const D3D12_CPU_DESCRIPTOR_HANDLE bb_rtv{
            rtv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<SIZE_T>(current_back_buffer_) * rtv_stride_};
        frame_list_->OMSetRenderTargets(1, &bb_rtv, FALSE, nullptr);

        HRESULT hr = ensure_srv_room(3);
        if (FAILED(hr)) return hr;
        const UINT slot = srv_cursor_;
        srv_cursor_ += 3;
        create_2d_srv(slot, night_source_copy_->resource.Get(), DXGI_FORMAT_B8G8R8A8_UNORM);
        create_2d_srv(slot + 1, night_mask_rt_->resource.Get(), DXGI_FORMAT_B8G8R8A8_UNORM);
        create_3d_srv(slot + 2, night_lut_3d_->resource.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
        try {
            frame_refs_[current_back_buffer_].push_back(night_source_copy_->resource);
            frame_refs_[current_back_buffer_].push_back(night_mask_rt_->resource);
            frame_refs_[current_back_buffer_].push_back(night_lut_3d_->resource);
        } catch (...) {
            return E_OUTOFMEMORY;
        }

        const auto gpu_handle = D3D12_GPU_DESCRIPTOR_HANDLE{
            srv_heap_->GetGPUDescriptorHandleForHeapStart().ptr +
            static_cast<UINT64>(slot) * srv_stride_};
        const float edge_f = static_cast<float>(night_lut_edge_);
        const float lut_scale = (edge_f - 1.0f) / edge_f;
        const float lut_bias = 0.5f / edge_f;
        const SpdfD2DTransform id{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
        float cb[20];
        fill_cb(cb, id, 96.0f, 0.0f, 0.0f,
            static_cast<float>(width_), static_cast<float>(height_),
            0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, lut_scale, lut_bias);
        frame_list_->SetPipelineState(pso_night_.Get());
        frame_list_->SetGraphicsRoot32BitConstants(0, 20, cb, 0);
        frame_list_->SetGraphicsRootDescriptorTable(1, gpu_handle);
        frame_list_->DrawInstanced(4, 1, 0, 0);
        has_draws_ = true;

        if (saved_scissor_active) {
            scissor_active_ = true;
            scissor_rect_ = saved_scissor;
            frame_list_->RSSetScissorRects(1, &scissor_rect_);
        }
        return S_OK;
    }

    HRESULT read_pixels(void* pixels, std::size_t size) noexcept {
        if (!frame_open_ || !pixels || width_ == 0 || height_ == 0) return E_INVALIDARG;
        const std::size_t row_bytes = static_cast<std::size_t>(width_) * 4;
        if (size < row_bytes * height_) return E_INVALIDARG;

        const UINT64 aligned_pitch = (row_bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
            ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) - 1);
        const UINT64 needed = aligned_pitch * height_;
        if (!readback_buf_ || readback_bytes_ < needed) {
            readback_buf_.Reset();
            readback_bytes_ = 0;
            const HRESULT hr = create_buffer(needed, D3D12_HEAP_TYPE_READBACK,
                D3D12_RESOURCE_STATE_COPY_DEST, readback_buf_);
            if (FAILED(hr)) return hr;
            readback_bytes_ = needed;
        }

        auto* bb = back_buffers_[current_back_buffer_].Get();
        transition_res(frame_list_.Get(), bb,
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = readback_buf_.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint.Offset = 0;
        dst_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        dst_loc.PlacedFootprint.Footprint.Width = width_;
        dst_loc.PlacedFootprint.Footprint.Height = height_;
        dst_loc.PlacedFootprint.Footprint.Depth = 1;
        dst_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(aligned_pitch);

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = bb;
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

        frame_list_->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
        transition_res(frame_list_.Get(), bb,
            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

        HRESULT hr = frame_list_->Close();
        frame_open_ = false;
        if (FAILED(hr)) return hr;
        drain_copies();
        ctx_->execute_graphics(frame_list_.Get());
        ctx_->wait_graphics_idle();
        frame_refs_[current_back_buffer_].clear();

        void* mapped = nullptr;
        const D3D12_RANGE read_range{0, static_cast<SIZE_T>(needed)};
        hr = readback_buf_->Map(0, &read_range, &mapped);
        if (FAILED(hr)) return hr;
        const auto* src = static_cast<const std::uint8_t*>(mapped);
        auto* dst = static_cast<std::uint8_t*>(pixels);
        for (UINT32 y = 0; y < height_; ++y) {
            std::memcpy(dst + static_cast<std::size_t>(y) * row_bytes,
                        src + static_cast<std::size_t>(y) * aligned_pitch,
                        row_bytes);
        }
        const D3D12_RANGE no_write{0, 0};
        readback_buf_->Unmap(0, &no_write);

        // Re-open frame command list so callers can keep drawing or call end_frame cleanly.
        hr = frame_alloc_[current_back_buffer_]->Reset();
        if (SUCCEEDED(hr)) hr = frame_list_->Reset(frame_alloc_[current_back_buffer_].Get(), nullptr);
        if (FAILED(hr)) return hr;
        frame_open_ = true;
        srv_cursor_ = current_back_buffer_ * SRV_PER_FRAME;
        bind_frame_target(scissor_active_);
        return S_OK;
    }

    HRESULT end_frame(IDXGISwapChain3* swap_chain,
                      bool sharp_pending,
                      double* timings = nullptr) noexcept {
        using Clock = std::chrono::steady_clock;
        using Milliseconds = std::chrono::duration<double, std::milli>;
        if (!ctx_ || !frame_open_) return E_UNEXPECTED;

        const auto draw_started = timings ? Clock::now() : Clock::time_point{};
        transition_res(frame_list_.Get(), back_buffers_[current_back_buffer_].Get(),
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        HRESULT hr = frame_list_->Close();
        frame_open_ = false;
        if (FAILED(hr)) return hr;
        const bool allow_immediate = sharp_pending && !spdf_power::is_battery_saver_active();
        if (asynchronous_ && swap_chain) {
            {
                std::lock_guard<std::mutex> lock(delivery_mutex_);
                if (busy_) return E_PENDING;
                before_frame_ = copies_.size();
                present_chain_ = swap_chain;
                hold_present_ = hold_next_;
                immediate_ = allow_immediate;
                busy_ = true;
            }
            delivery_cv_.notify_one();
            if (timings) {
                timings[0] = Milliseconds(Clock::now() - draw_started).count();
                timings[1] = 0;
            }
            return S_OK;
        }
        ctx_->execute_graphics(frame_list_.Get());
        if (timings) timings[0] = Milliseconds(Clock::now() - draw_started).count();

        const auto present_started = timings ? Clock::now() : Clock::time_point{};
        if (swap_chain) {
            hr = swap_chain->Present(allow_immediate ? 0 : 1, 0);
        }
        const auto sig = ctx_->signal_graphics();
        frame_fences_[current_back_buffer_] = sig;
        for (const auto& tex : in_frame_textures_[current_back_buffer_]) {
            if (tex) tex->last_fence = sig;
        }
        in_frame_textures_[current_back_buffer_].clear();
        if (timings) timings[1] = Milliseconds(Clock::now() - present_started).count();
        return hr;
    }

    void abort_frame() noexcept {
        if (!frame_open_) return;
        transition_res(frame_list_.Get(), back_buffers_[current_back_buffer_].Get(),
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        frame_list_->Close();
        frame_open_ = false;
        drain_copies();
        frame_fences_[current_back_buffer_] = ctx_->execute_graphics_and_signal(frame_list_.Get());
    }

private:
    struct RetiredResource {
        ComPtr<ID3D12Resource> resource;
        std::uint64_t fence_value = 0;
    };

    static void transition_res(ID3D12GraphicsCommandList* list,
                               ID3D12Resource* res,
                               D3D12_RESOURCE_STATES from,
                               D3D12_RESOURCE_STATES to) noexcept {
        if (from == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = from;
        b.Transition.StateAfter = to;
        list->ResourceBarrier(1, &b);
    }

    HRESULT create_buffer(UINT64 bytes,
                          D3D12_HEAP_TYPE heap_type,
                          D3D12_RESOURCE_STATES state,
                          ComPtr<ID3D12Resource>& out) noexcept {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = heap_type;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = (std::max)(UINT64{256}, bytes);
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc = {1, 0};
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        return ctx_->device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&out));
    }

    HRESULT create_pipelines(ID3D12Device* dev) noexcept {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 3;
        range.BaseShaderRegister = 0;
        range.RegisterSpace = 0;
        range.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.RegisterSpace = 0;
        params[0].Constants.Num32BitValues = 20;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC samplers[2]{};
        samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        samplers[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[0].ShaderRegister = 0;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        samplers[1] = samplers[0];
        samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[1].ShaderRegister = 1;

        D3D12_ROOT_SIGNATURE_DESC rs_desc{};
        rs_desc.NumParameters = 2;
        rs_desc.pParameters = params;
        rs_desc.NumStaticSamplers = 2;
        rs_desc.pStaticSamplers = samplers;
        rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        ComPtr<ID3DBlob> blob, err;
        HRESULT hr = ctx_->serialize_root_signature(
            &rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
        if (FAILED(hr)) return hr;
        hr = dev->CreateRootSignature(
            0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_sig_));
        if (FAILED(hr)) return hr;

        auto make_pso = [&](const void* ps_code, SIZE_T ps_len, bool blend_over,
                            ComPtr<ID3D12PipelineState>& out) noexcept -> HRESULT {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
            p.pRootSignature = root_sig_.Get();
            p.VS = {leaflet_dx12_quad_vs, sizeof(leaflet_dx12_quad_vs)};
            p.PS = {ps_code, ps_len};
            p.SampleMask = UINT_MAX;
            p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            p.RasterizerState.DepthClipEnable = FALSE;
            auto& rt = p.BlendState.RenderTarget[0];
            rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            if (blend_over) {
                rt.BlendEnable = TRUE;
                rt.SrcBlend = D3D12_BLEND_ONE;
                rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
                rt.BlendOp = D3D12_BLEND_OP_ADD;
                rt.SrcBlendAlpha = D3D12_BLEND_ONE;
                rt.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
                rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            }
            p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            p.NumRenderTargets = 1;
            p.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
            p.SampleDesc = {1, 0};
            return dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&out));
        };

        hr = make_pso(leaflet_dx12_solid_ps, sizeof(leaflet_dx12_solid_ps), true, pso_solid_over_);
        if (SUCCEEDED(hr)) {
            hr = make_pso(leaflet_dx12_tex_nearest_ps, sizeof(leaflet_dx12_tex_nearest_ps),
                true, pso_tex_nearest_over_);
        }
        if (SUCCEEDED(hr)) {
            hr = make_pso(leaflet_dx12_tex_linear_ps, sizeof(leaflet_dx12_tex_linear_ps),
                true, pso_tex_linear_over_);
        }
        if (SUCCEEDED(hr)) {
            hr = make_pso(leaflet_dx12_tex_nearest_ps, sizeof(leaflet_dx12_tex_nearest_ps),
                false, pso_tex_copy_);
        }
        if (SUCCEEDED(hr)) {
            hr = make_pso(leaflet_dx12_night_ps, sizeof(leaflet_dx12_night_ps), false, pso_night_);
        }
        return hr;
    }

    void bind_frame_target(bool keep_scissor) noexcept {
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv{
            rtv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<SIZE_T>(current_back_buffer_) * rtv_stride_};
        frame_list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const D3D12_VIEWPORT vp{
            0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
        frame_list_->RSSetViewports(1, &vp);
        const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        frame_list_->RSSetScissorRects(1, keep_scissor ? &scissor_rect_ : &full);
        ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get()};
        frame_list_->SetDescriptorHeaps(1, heaps);
        frame_list_->SetGraphicsRootSignature(root_sig_.Get());
        frame_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    }

    HRESULT ensure_srv_room(UINT needed) noexcept {
        const UINT frame_base = current_back_buffer_ * SRV_PER_FRAME;
        if (srv_cursor_ + needed <= frame_base + SRV_PER_FRAME) return S_OK;
        HRESULT hr = frame_list_->Close();
        frame_open_ = false;
        if (FAILED(hr)) return hr;
        drain_copies();
        ctx_->execute_graphics(frame_list_.Get());
        ctx_->wait_graphics_idle();
        frame_refs_[current_back_buffer_].clear();
        in_frame_textures_[current_back_buffer_].clear();
        hr = frame_alloc_[current_back_buffer_]->Reset();
        if (SUCCEEDED(hr)) hr = frame_list_->Reset(frame_alloc_[current_back_buffer_].Get(), nullptr);
        if (FAILED(hr)) return hr;
        frame_open_ = true;
        srv_cursor_ = frame_base;
        bind_frame_target(scissor_active_);
        return S_OK;
    }

    void create_2d_srv(UINT index, ID3D12Resource* res, DXGI_FORMAT fmt) noexcept {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = fmt;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = 1;
        const D3D12_CPU_DESCRIPTOR_HANDLE dst{
            srv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<SIZE_T>(index) * srv_stride_};
        ctx_->device->CreateShaderResourceView(res, &d, dst);
    }

    void create_3d_srv(UINT index, ID3D12Resource* res, DXGI_FORMAT fmt) noexcept {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = fmt;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture3D.MipLevels = 1;
        const D3D12_CPU_DESCRIPTOR_HANDLE dst{
            srv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<SIZE_T>(index) * srv_stride_};
        ctx_->device->CreateShaderResourceView(res, &d, dst);
    }

    void fill_cb(float* cb,
                 const SpdfD2DTransform& t,
                 float dpi,
                 float l, float top, float r, float b,
                 float c0, float c1, float c2, float c3,
                 float e0, float e1, float e2, float e3) const noexcept {
        const float to_px = dpi / 96.0f;
        cb[0] = t.m11 * to_px;
        cb[1] = t.m21 * to_px;
        cb[2] = t.dx * to_px;
        cb[3] = 2.0f / static_cast<float>(width_);
        cb[4] = t.m12 * to_px;
        cb[5] = t.m22 * to_px;
        cb[6] = t.dy * to_px;
        cb[7] = 2.0f / static_cast<float>(height_);
        cb[8] = l;
        cb[9] = top;
        cb[10] = r;
        cb[11] = b;
        cb[12] = c0;
        cb[13] = c1;
        cb[14] = c2;
        cb[15] = c3;
        cb[16] = e0;
        cb[17] = e1;
        cb[18] = e2;
        cb[19] = e3;
    }

    void retire_locked(ComPtr<ID3D12Resource> res, std::uint64_t fence_val) noexcept {
        if (!res) return;
        try {
            retired_.push_back({std::move(res), fence_val});
        } catch (...) {
            ctx_->wait_graphics_value(fence_val);
        }
    }

    void reap_retired_locked() noexcept {
        if (!ctx_ || !ctx_->graphics_fence || retired_.empty()) return;
        const auto done = ctx_->graphics_fence->GetCompletedValue();
        retired_.erase(std::remove_if(retired_.begin(), retired_.end(),
            [done](const RetiredResource& r) {
                return done == UINT64_MAX || done >= r.fence_value;
            }), retired_.end());
    }

    struct CopyPacket {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Resource> dst, src;
        std::vector<std::shared_ptr<SharedTileSlot>> slots;
        std::uint64_t dependency = 0;
    };

    HRESULT acquire_copy_list() noexcept {
        {
            std::lock_guard<std::mutex> lock(delivery_mutex_);
            if (!spares_.empty()) {
                copy_alloc_ = std::move(spares_.back().allocator);
                copy_list_ = std::move(spares_.back().list);
                spares_.pop_back();
                return S_OK;
            }
        }
        HRESULT hr = ctx_->device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&copy_alloc_));
        if (FAILED(hr)) return hr;
        hr = ctx_->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            copy_alloc_.Get(), nullptr, IID_PPV_ARGS(&copy_list_));
        return FAILED(hr) ? hr : copy_list_->Close();
    }

    HRESULT enqueue_copy(ComPtr<ID3D12Resource> dst, ComPtr<ID3D12Resource> src,
                         std::uint64_t dependency,
                         const std::vector<std::shared_ptr<SharedTileSlot>>* slots) noexcept {
        try {
            CopyPacket packet;
            packet.dst = std::move(dst);
            packet.src = std::move(src);
            packet.dependency = dependency;
            if (slots) packet.slots = *slots;
            std::lock_guard<std::mutex> lock(delivery_mutex_);
            if (copies_.size() >= 128) return E_OUTOFMEMORY;
            packet.allocator = std::move(copy_alloc_);
            packet.list = std::move(copy_list_);
            copies_.push_back(std::move(packet));
            copy_fence_val_ = 0;
            delivery_cv_.notify_one();
            return S_OK;
        } catch (...) { return E_OUTOFMEMORY; }
    }

    void drain_copies() noexcept {
        if (!asynchronous_) return;
        std::unique_lock<std::mutex> lock(delivery_mutex_);
        delivery_cv_.wait(lock, [this] { return copies_.empty() && !copying_; });
    }

    std::deque<CopyPacket> copies_;
    std::vector<CopyPacket> spares_;
    std::size_t before_frame_ = 0;
    bool copying_ = false;

    // The closed list, descriptors and texture references remain pinned until
    // the fence retires. No Qt objects or Python callbacks cross this boundary.
    void present_loop() noexcept {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::unique_lock<std::mutex> lock(delivery_mutex_);
        for (;;) {
            delivery_cv_.wait(lock, [this] { return busy_ || quitting_ || !copies_.empty(); });
            // Preserve submission order across tile updates, uploads and Present.
            if (!copies_.empty() && (!busy_ || before_frame_)) {
                if (busy_) --before_frame_;
                auto packet = std::move(copies_.front());
                copies_.pop_front();
                copying_ = true;
                lock.unlock();
                const auto signal = ctx_->graphics_wait_copy_and_execute_and_signal(
                    packet.dependency, packet.list.Get());
                if (signal) ctx_->wait_graphics_value(signal);
                const auto retired = ctx_->graphics_fence ? ctx_->graphics_fence->GetCompletedValue() : 0;
                packet.src.Reset();
                packet.dst.Reset();
                packet.slots.clear();
                lock.lock();
                if (!signal || retired < signal || retired == UINT64_MAX) {
                    delivery_result_ = DXGI_ERROR_DEVICE_REMOVED;
                } else if (spares_.size() < 8) {
                    try { spares_.push_back(std::move(packet)); } catch (...) {}
                }
                copying_ = false;
                delivery_cv_.notify_all();
                continue;
            }
            if (!busy_) break;
            auto chain = std::move(present_chain_);
            const bool hold = hold_present_;
            const UINT interval = immediate_ ? 0u : 1u;
            lock.unlock();
            delivery_tid_.store(GetCurrentThreadId());
            ctx_->execute_graphics(frame_list_.Get());
            // Retire all recorded resource transitions even when the back buffer
            // contains only a placeholder. Keep the last displayed buffer intact.
            HRESULT result = hold ? S_FALSE : chain->Present(interval, 0);
            const auto value = ctx_->signal_graphics();
            chain.Reset();
            if (value) ctx_->wait_graphics_value(value);
            const auto done = ctx_->graphics_fence ? ctx_->graphics_fence->GetCompletedValue() : 0;
            if (!value || done == UINT64_MAX || done < value) result = DXGI_ERROR_DEVICE_REMOVED;
            lock.lock();
            if (SUCCEEDED(delivery_result_)) delivery_result_ = result;
            busy_ = false;
            SetEvent(ready_);
        }
        lock.unlock();
        if (SUCCEEDED(initialized)) CoUninitialize();
    }

    std::atomic<DWORD> delivery_tid_{0};
    HWND window_ = nullptr;
    HANDLE ready_ = nullptr;
    std::mutex delivery_mutex_;
    std::condition_variable delivery_cv_;
    std::thread presenter_;
    ComPtr<IDXGISwapChain3> present_chain_;
    bool hold_next_ = false, hold_present_ = false;
    bool asynchronous_ = false, busy_ = false, quitting_ = false, immediate_ = false;
    HRESULT delivery_result_ = S_OK;

    std::shared_ptr<SharedD3D12Context> ctx_;
    ComPtr<ID3D12RootSignature> root_sig_;
    ComPtr<ID3D12PipelineState> pso_solid_over_;
    ComPtr<ID3D12PipelineState> pso_tex_nearest_over_;
    ComPtr<ID3D12PipelineState> pso_tex_linear_over_;
    ComPtr<ID3D12PipelineState> pso_tex_copy_;
    ComPtr<ID3D12PipelineState> pso_night_;

    ComPtr<ID3D12DescriptorHeap> rtv_heap_;
    ComPtr<ID3D12DescriptorHeap> srv_heap_;
    UINT rtv_stride_ = 0;
    UINT srv_stride_ = 0;
    UINT srv_cursor_ = 0;

    ComPtr<ID3D12Resource> back_buffers_[SWAP_BUFFER_COUNT];
    ComPtr<ID3D12CommandAllocator> frame_alloc_[SWAP_BUFFER_COUNT];
    ComPtr<ID3D12GraphicsCommandList> frame_list_;
    std::uint64_t frame_fences_[SWAP_BUFFER_COUNT]{};
    std::vector<ComPtr<ID3D12Resource>> frame_refs_[SWAP_BUFFER_COUNT];
    std::vector<std::shared_ptr<Dx12Texture>> in_frame_textures_[SWAP_BUFFER_COUNT];
    UINT current_back_buffer_ = 0;
    UINT32 width_ = 0;
    UINT32 height_ = 0;
    bool frame_open_ = false;
    bool has_draws_ = false;
    bool scissor_active_ = false;
    D3D12_RECT scissor_rect_{};

    std::mutex copy_mutex_;
    ComPtr<ID3D12CommandAllocator> copy_alloc_;
    ComPtr<ID3D12GraphicsCommandList> copy_list_;
    std::uint64_t copy_fence_val_ = 0;
    std::vector<RetiredResource> retired_;
    std::vector<std::shared_ptr<Dx12Texture>> transient_pool_;

    std::shared_ptr<Dx12Texture> night_lut_3d_;
    UINT32 night_lut_edge_ = 0;
    std::shared_ptr<Dx12Texture> night_source_copy_;
    std::shared_ptr<Dx12Texture> night_mask_rt_;

    ComPtr<ID3D12Resource> readback_buf_;
    std::uint64_t readback_bytes_ = 0;
};

}  // namespace leaflet_d3d12
