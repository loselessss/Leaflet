#pragma once

#include "spdf_d2d.h"

#include <QString>
#include <cstddef>
#include <cstdint>

struct D2dApi {
    using AbiVersionFn = std::uint32_t(*)() noexcept;
    using CreateSurfaceFn = std::int32_t(*)(
        std::uintptr_t, std::uint32_t, std::uint32_t, float, SpdfD2DInfo*, void**) noexcept;
    using ResizeSurfaceFn = std::int32_t(*)(
        void*, std::uint32_t, std::uint32_t, float) noexcept;
    using DestroyFn = void(*)(void*) noexcept;
    using BeginFrameFn = std::int32_t(*)(void*, std::uint32_t) noexcept;
    using EndFrameFn = std::int32_t(*)(void*) noexcept;
    using SetTransformFn = std::int32_t(*)(
        void*, float, float, float, float, float, float) noexcept;
    using FillRectFn = std::int32_t(*)(
        void*, float, float, float, float, std::uint32_t) noexcept;
    using StrokeRectFn = std::int32_t(*)(
        void*, float, float, float, float, std::uint32_t, float) noexcept;
    using SetDocumentNightLutFn = std::int32_t(*)(
        void*, const unsigned char*, std::uint32_t, std::uint32_t) noexcept;
    using SetLuminosityLutFn = std::int32_t(*)(
        void*, const unsigned char*, std::uint32_t, std::uint32_t) noexcept;
    using ApplyDocumentNightFn = std::int32_t(*)(
        void*, const SpdfD2DNightPage*, std::uint32_t) noexcept;
    using DocumentNightMaskFn = std::int32_t(*)(
        const unsigned char*, std::uint32_t, std::uint32_t, std::uint32_t,
        unsigned char*, std::uint32_t*) noexcept;
    using CreateBitmapFn = std::int32_t(*)(
        void*, const void*, std::uint32_t, std::uint32_t, std::uint32_t, void**) noexcept;
    using DrawBitmapFn = std::int32_t(*)(
        void*, void*, float, float, float, float, float, std::uint32_t) noexcept;
    using ImportRustSceneFn = std::int32_t(*)(
        void*, const void*, std::size_t, float, float, void**) noexcept;
    using UnpackImageFn = std::uint32_t(*)(
        const std::uint8_t*, std::size_t, std::uint8_t*, std::size_t) noexcept;
    using ImportPackedRustSceneFn = std::int32_t(*)(
        void*, const void*, std::size_t, float, float, void**, UnpackImageFn) noexcept;
    using DrawSceneFn = std::int32_t(*)(
        void*, void*, const SpdfD2DTransform*) noexcept;
    using DrawSceneMotionFn = std::int32_t(*)(
        void*, void*, const SpdfD2DTransform*, std::uint32_t) noexcept;
    using RetainOverviewFn = std::int32_t(*)(void*, void*) noexcept;
    using SharpEventFn = void*(*)(void*) noexcept;
    using SharpStatusFn = std::int32_t(*)(void*) noexcept;
    using FlagsFn = std::uint32_t(*)(void*) noexcept;

    AbiVersionFn abi_version = nullptr;
    CreateSurfaceFn create_surface = nullptr;
    ResizeSurfaceFn resize_surface = nullptr;
    DestroyFn destroy_surface = nullptr;
    decltype(&spdf_d2d_video_memory) video_memory = nullptr;
    BeginFrameFn begin_frame = nullptr;
    EndFrameFn end_frame = nullptr;
    SetTransformFn set_transform = nullptr;
    FillRectFn fill_rect = nullptr;
    StrokeRectFn stroke_rect = nullptr;
    SetDocumentNightLutFn set_document_night_lut = nullptr;
    SetLuminosityLutFn set_luminosity_lut = nullptr;
    ApplyDocumentNightFn apply_document_night = nullptr;
    DocumentNightMaskFn document_night_mask = nullptr;
    CreateBitmapFn create_bitmap = nullptr;
    DrawBitmapFn draw_bitmap = nullptr;
    DestroyFn destroy_bitmap = nullptr;
    ImportRustSceneFn import_rust_scene = nullptr;
    ImportPackedRustSceneFn import_packed_rust_scene = nullptr;
    DestroyFn destroy_scene = nullptr;
    DrawSceneFn draw_scene = nullptr;
    DrawSceneMotionFn draw_scene_motion = nullptr;
    DrawSceneFn draw_scene_preview = nullptr;
    RetainOverviewFn retain_scene_overview = nullptr;
    DrawSceneFn request_sharp = nullptr;
    DrawSceneFn draw_sharp = nullptr;
    DrawSceneFn draw_sharp_partial = nullptr;
    SharpEventFn sharp_event = nullptr;
    SharpStatusFn sharp_status = nullptr;
    DestroyFn cancel_sharp = nullptr;
    FlagsFn take_drawn_tile_backends = nullptr;
    FlagsFn gpu_backend_resources = nullptr;

    void* moduleHandle = nullptr;
    QString dllPath;
    QString loadError;

    bool isLoaded() const { return moduleHandle != nullptr && loadError.isEmpty(); }
};

// Locate native/bin directory via LEAFLET_NATIVE_BIN, exe dir, or parent dirs.
QString resolveNativeBinDir();

// Lazily loads spdf_d2d_renderer.dll once for the process.
const D2dApi& loadD2dApi();

// Decompresses a single raw LZ4 block into dst (exact size match required).
bool lz4DecompressBlock(
    const std::uint8_t* src,
    std::size_t srcLen,
    std::uint8_t* dst,
    std::size_t dstLen
) noexcept;

// Callback passed to spdf_d2d_import_packed_rust_scene for LZ4-compressed pixel payloads.
std::uint32_t leafletUnpackImage(
    const std::uint8_t* input,
    std::size_t inputLen,
    std::uint8_t* output,
    std::size_t outputLen
) noexcept;
