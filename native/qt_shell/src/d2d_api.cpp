#include "d2d_api.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <cstring>
#include <windows.h>

namespace {

template <typename T>
bool resolveProc(HMODULE mod, const char* name, T& out) {
    out = reinterpret_cast<T>(GetProcAddress(mod, name));
    return out != nullptr;
}

template <typename T>
void resolveOptional(HMODULE mod, const char* name, T& out) {
    out = reinterpret_cast<T>(GetProcAddress(mod, name));
}

QString findFileUpwards(const QString& startDir, const QString& relativePath) {
    QDir dir(startDir);
    for (int depth = 0; depth < 6; ++depth) {
        const QString candidate = dir.filePath(relativePath);
        if (QFileInfo::exists(candidate)) {
            return QFileInfo(candidate).absoluteFilePath();
        }
        if (!dir.cdUp()) {
            break;
        }
    }
    return {};
}

} // namespace

QString resolveNativeBinDir() {
    const QString env = qEnvironmentVariable("LEAFLET_NATIVE_BIN");
    if (!env.isEmpty() && QFileInfo::exists(QDir(env).filePath("spdf_d2d_renderer.dll"))) {
        return QDir(env).absolutePath();
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString direct = findFileUpwards(appDir, "spdf_d2d_renderer.dll");
    if (!direct.isEmpty()) {
        return QFileInfo(direct).absolutePath();
    }
    const QString nested = findFileUpwards(appDir, "native/bin/spdf_d2d_renderer.dll");
    if (!nested.isEmpty()) {
        return QFileInfo(nested).absolutePath();
    }
    return appDir;
}

const D2dApi& loadD2dApi() {
    static D2dApi api;
    static bool initialized = false;
    if (initialized) {
        return api;
    }
    initialized = true;

    const QString nativeDir = resolveNativeBinDir();
    const QString dll = QDir(nativeDir).filePath("spdf_d2d_renderer.dll");
    if (!QFileInfo::exists(dll)) {
        api.loadError = QStringLiteral("spdf_d2d_renderer.dll not found under %1").arg(nativeDir);
        return api;
    }

    const std::wstring wNativeDir = nativeDir.toStdWString();
    SetDllDirectoryW(wNativeDir.c_str());
    const std::wstring wDll = dll.toStdWString();
    HMODULE mod = LoadLibraryW(wDll.c_str());
    if (!mod) {
        api.loadError = QStringLiteral("Failed to load %1 (Win32 error %2)")
                            .arg(dll)
                            .arg(GetLastError());
        return api;
    }

    api.moduleHandle = mod;
    api.dllPath = dll;

    bool ok = true;
    ok &= resolveProc(mod, "spdf_d2d_abi_version", api.abi_version);
    ok &= resolveProc(mod, "spdf_d2d_create_surface", api.create_surface);
    ok &= resolveProc(mod, "spdf_d2d_resize_surface", api.resize_surface);
    ok &= resolveProc(mod, "spdf_d2d_destroy_surface", api.destroy_surface);
    resolveProc(mod, "spdf_d2d_video_memory", api.video_memory);
    ok &= resolveProc(mod, "spdf_d2d_begin_frame", api.begin_frame);
    ok &= resolveProc(mod, "spdf_d2d_end_frame", api.end_frame);
    ok &= resolveProc(mod, "spdf_d2d_set_transform", api.set_transform);
    ok &= resolveProc(mod, "spdf_d2d_fill_rect", api.fill_rect);
    ok &= resolveProc(mod, "spdf_d2d_create_bitmap", api.create_bitmap);
    ok &= resolveProc(mod, "spdf_d2d_draw_bitmap", api.draw_bitmap);
    ok &= resolveProc(mod, "spdf_d2d_destroy_bitmap", api.destroy_bitmap);
    ok &= resolveProc(mod, "spdf_d2d_import_rust_scene", api.import_rust_scene);
    ok &= resolveProc(mod, "spdf_d2d_destroy_scene", api.destroy_scene);
    ok &= resolveProc(mod, "spdf_d2d_draw_scene", api.draw_scene);
    ok &= resolveProc(mod, "spdf_d2d_request_sharp", api.request_sharp);
    ok &= resolveProc(mod, "spdf_d2d_draw_sharp", api.draw_sharp);
    ok &= resolveProc(mod, "spdf_d2d_draw_sharp_partial", api.draw_sharp_partial);
    ok &= resolveProc(mod, "spdf_d2d_sharp_status", api.sharp_status);
    ok &= resolveProc(mod, "spdf_d2d_cancel_sharp", api.cancel_sharp);

    resolveOptional(mod, "spdf_d2d_import_packed_rust_scene", api.import_packed_rust_scene);
    resolveOptional(mod, "spdf_d2d_draw_scene_motion", api.draw_scene_motion);
    resolveOptional(mod, "spdf_d2d_draw_scene_preview", api.draw_scene_preview);
    resolveOptional(mod, "spdf_d2d_retain_scene_overview", api.retain_scene_overview);
    resolveOptional(mod, "spdf_d2d_stroke_rect", api.stroke_rect);
    resolveOptional(mod, "spdf_d2d_set_document_night_lut", api.set_document_night_lut);
    resolveOptional(mod, "spdf_d2d_set_luminosity_lut", api.set_luminosity_lut);
    resolveOptional(mod, "spdf_d2d_apply_document_night", api.apply_document_night);
    resolveOptional(mod, "spdf_document_night_mask", api.document_night_mask);
    resolveOptional(mod, "spdf_d2d_sharp_event", api.sharp_event);
    resolveOptional(mod, "spdf_d2d_take_drawn_tile_backends", api.take_drawn_tile_backends);
    resolveOptional(mod, "spdf_gpu_backend_resources", api.gpu_backend_resources);

    if (!ok) {
        api.loadError = QStringLiteral("Missing required exports in %1").arg(dll);
        FreeLibrary(mod);
        api.moduleHandle = nullptr;
        return api;
    }

    const std::uint32_t abi = api.abi_version();
    if (abi != SPDF_D2D_ABI_VERSION) {
        api.loadError = QStringLiteral("ABI mismatch in %1: expected %2, got %3")
                            .arg(dll)
                            .arg(SPDF_D2D_ABI_VERSION)
                            .arg(abi);
        FreeLibrary(mod);
        api.moduleHandle = nullptr;
        return api;
    }

    return api;
}

bool lz4DecompressBlock(
    const std::uint8_t* src,
    std::size_t srcLen,
    std::uint8_t* dst,
    std::size_t dstLen
) noexcept {
    if (!src || !dst || srcLen == 0) {
        return dstLen == 0 && srcLen == 0;
    }
    std::size_t ip = 0;
    std::size_t op = 0;
    while (ip < srcLen) {
        const std::uint8_t token = src[ip++];
        std::size_t litLen = static_cast<std::size_t>(token >> 4);
        if (litLen == 15) {
            for (;;) {
                if (ip >= srcLen) return false;
                const std::uint8_t extra = src[ip++];
                if (litLen > dstLen - op) return false;
                litLen += static_cast<std::size_t>(extra);
                if (extra != 255) break;
            }
        }
        if (litLen > srcLen - ip || litLen > dstLen - op) {
            return false;
        }
        if (litLen > 0) {
            std::memcpy(dst + op, src + ip, litLen);
            ip += litLen;
            op += litLen;
        }
        if (ip == srcLen) {
            break;
        }
        if (ip + 2 > srcLen) {
            return false;
        }
        const std::size_t offset =
            static_cast<std::size_t>(src[ip]) | (static_cast<std::size_t>(src[ip + 1]) << 8);
        ip += 2;
        if (offset == 0 || offset > op) {
            return false;
        }
        std::size_t matchLen = static_cast<std::size_t>(token & 0x0F) + 4;
        if ((token & 0x0F) == 15) {
            for (;;) {
                if (ip >= srcLen) return false;
                const std::uint8_t extra = src[ip++];
                if (matchLen > dstLen - op) return false;
                matchLen += static_cast<std::size_t>(extra);
                if (extra != 255) break;
            }
        }
        if (matchLen > dstLen - op) {
            return false;
        }
        const std::uint8_t* match = dst + op - offset;
        if (offset >= matchLen) {
            std::memcpy(dst + op, match, matchLen);
            op += matchLen;
        } else {
            for (std::size_t i = 0; i < matchLen; ++i) {
                dst[op++] = match[i];
            }
        }
    }
    return ip == srcLen && op == dstLen;
}

std::uint32_t leafletUnpackImage(
    const std::uint8_t* input,
    std::size_t inputLen,
    std::uint8_t* output,
    std::size_t outputLen
) noexcept {
    constexpr std::size_t kMaxPackedOutput = 128u * 1024u * 1024u;
    if (!input || !output || inputLen == 0 || inputLen >= outputLen || outputLen > kMaxPackedOutput) {
        return 0;
    }
    return lz4DecompressBlock(input, inputLen, output, outputLen) ? 1u : 0u;
}
